/* -*- Mode: C++; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2020-2026 Triad National Security, LLC
 *                         All rights reserved.
 *
 * Copyright (c) 2020-2021 Lawrence Livermore National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file qvi-mpi.cc
 */

#include "qvi-mpi.h"
#include "qvi-bbuff.h"
#include "qvi-utils.h"

#ifdef QVI_HAVE_SHM_BARRIER
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/random.h>
#endif

/**
 * Performs a low-noise, high latency node-level barrier across the given
 * communicator.
 */
static int
sleepy_node_barrier(
    MPI_Comm node_comm
) {
    MPI_Request request;
    int rc = MPI_Ibarrier(node_comm, &request);
    if (qvi_unlikely(rc != MPI_SUCCESS)) return QV_ERR_MPI;

    int done = 0;
    do {
        rc = MPI_Test(&request, &done, MPI_STATUS_IGNORE);
        if (qvi_unlikely(rc != MPI_SUCCESS)) return QV_ERR_MPI;
        std::this_thread::sleep_for(std::chrono::microseconds(1000));
    } while (!done);

    return QV_SUCCESS;
}

#ifdef QVI_HAVE_SHM_BARRIER
/**
 * Sleeps while *word equals expected, for at most timeout_ms.
 *
 * @param[out] timed_out Set to true if the sleep ended because of the timeout.
 *
 * @retval QV_SUCCESS The caller must check the word again. This includes a
 * word that changed before the sleep and an end of the sleep by a signal.
 * @retval QV_ERR_SYS The system call failed in another way (for example, a
 * security policy blocks it).
 */
static int
futex_wait_timeout(
    uint32_t *word,
    uint32_t expected,
    int timeout_ms,
    bool *timed_out
) {
    *timed_out = false;
    struct timespec ts;
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = static_cast<long>(timeout_ms % 1000) * 1000000L;
    // Not FUTEX_PRIVATE_FLAG: the word is shared by different processes.
    const long rc = syscall(
        SYS_futex, word, FUTEX_WAIT, expected, &ts, nullptr, 0
    );
    if (rc == 0) return QV_SUCCESS;
    switch (errno) {
        case ETIMEDOUT:
            *timed_out = true;
            return QV_SUCCESS;
        case EAGAIN:
        case EINTR:
            return QV_SUCCESS;
        default:
            return QV_ERR_SYS;
    }
}

/**
 * Wakes all sleepers on the given word.
 */
static int
futex_wake_all(
    uint32_t *word
) {
    const long rc = syscall(
        SYS_futex, word, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0
    );
    return (rc == -1) ? QV_ERR_SYS : QV_SUCCESS;
}

/**
 * Node-level barrier that uses shared memory and futexes.
 *
 * Waiting ranks sleep in the kernel. They use no CPU and cause no timer
 * wakeups, except one low-rate wakeup that drives MPI progress. The last rank
 * to arrive wakes all of the others.
 *
 * The first barrier on a communicator sets up the shared memory. That step is
 * collective, and all members call it together. If it is not possible (the
 * members are not on one node, they do not share /dev/shm, or the futex system
 * call does not work), the communicator uses sleepy_node_barrier instead.
 *
 * Notes:
 *   - Like an MPI collective, one thread per process may use a communicator at
 *     a time.
 *   - A member that dies while the others wait is not detected. The MPI
 *     launcher is expected to end the job in that case.
 *   - After an error from a barrier, do not use the communicator for barriers.
 *   - Each communicator keeps one page of shared memory until the library
 *     ends. If rank zero dies during set-up, a small /dev/shm/qvi-barrier-*
 *     file can remain.
 *   - All members use one arrival counter and one wake word. This suits the
 *     tens of members that share a node in typical jobs. It was not measured
 *     with hundreds of members or many NUMA domains.
 */
struct qvi_mpi_comm::barrier_state {
    /**
     * The words that all members share. Each word has its own cache line to
     * avoid false sharing between the arrival counter and the sleepers. Other
     * processes use the words at the same time, so access them only with
     * std::atomic_ref.
     */
    struct region_t {
        /** Number of members that arrived in the current round. */
        alignas(QVI_L1_CACHE_LINESIZE) uint32_t arrived;
        /** Round number. Members sleep on this word. */
        alignas(QVI_L1_CACHE_LINESIZE) uint32_t generation;
    };
    static_assert(
        std::atomic_ref<uint32_t>::is_always_lock_free,
        "Shared atomics must be lock free."
    );
    static_assert(
        alignof(region_t) >= std::atomic_ref<uint32_t>::required_alignment,
        "The shared words must be aligned for atomic access."
    );
    /**
     * Time that a waiter sleeps before it calls into MPI so that pending MPI
     * operations make progress. Peers may wait for them before they reach the
     * barrier. The MPI-only barrier polled at this rate, so a rank never waits
     * longer than before.
     */
    static constexpr int s_progress_ms = 50;
    /** Longest region name that members share. */
    static constexpr size_t s_name_max = 64;
    /** What the communicator uses for its barrier. */
    enum class mode_t {
        /** Not decided yet. The next barrier does the set-up. */
        uninit,
        /** Shared memory. */
        shm,
        /** The MPI-only barrier. */
        mpi
    };
    /** Current mode. */
    mode_t m_mode = mode_t::uninit;
    /** Shared region. Valid in shm mode. */
    region_t *m_region = nullptr;
    /** Number of barriers that this process completed. */
    uint32_t m_generation = 0;
    /** Constructor. */
    barrier_state(void) = default;
    /** Not copyable: the mapping has one owner. */
    barrier_state(const barrier_state &) = delete;
    /** Destructor. */
    ~barrier_state(void)
    {
        m_unmap();
    }
    /** Releases the local mapping. */
    void
    m_unmap(void)
    {
        if (m_region) {
            (void)munmap(m_region, sizeof(region_t));
            m_region = nullptr;
        }
    }
    /**
     * Opens the region, checks it, and maps it. The creator makes it and
     * removes it again if it fails. The others check that it is a regular
     * file with the owner, the size, and the access that they expect.
     */
    int
    m_map(
        const char *name,
        bool create
    ) {
        int flags = O_RDWR | O_CLOEXEC;
        if (create) flags |= O_CREAT | O_EXCL;
        const int fd = shm_open(name, flags, S_IRUSR | S_IWUSR);
        if (qvi_unlikely(fd == -1)) return QV_ERR_SYS;

        int rc = QV_SUCCESS;
        do {
            if (create) {
                if (qvi_unlikely(ftruncate(fd, sizeof(region_t)) != 0)) {
                    rc = QV_ERR_SYS;
                    break;
                }
            }
            else {
                struct stat st;
                if (qvi_unlikely(fstat(fd, &st) != 0)) {
                    rc = QV_ERR_SYS;
                    break;
                }
                if (qvi_unlikely(
                    !S_ISREG(st.st_mode) ||
                    (st.st_mode & (S_IRWXG | S_IRWXO)) != 0 ||
                    st.st_uid != geteuid() ||
                    static_cast<size_t>(st.st_size) != sizeof(region_t)
                )) {
                    rc = QV_ERR_INTERNAL;
                    break;
                }
            }
            void *const addr = mmap(
                nullptr, sizeof(region_t), PROT_READ | PROT_WRITE,
                MAP_SHARED, fd, 0
            );
            if (qvi_unlikely(addr == MAP_FAILED)) {
                rc = QV_ERR_OOR;
                break;
            }
            m_region = static_cast<region_t *>(addr);
            // Start the object lifetime. The other members attach only after
            // they receive the name, which is after this point.
            if (create) new (m_region) region_t{};
        } while (false);
        (void)close(fd);
        if (qvi_unlikely(rc != QV_SUCCESS && create)) {
            (void)shm_unlink(name);
        }
        return rc;
    }
    /**
     * Collective over comm. Sets the mode to shm if all members can share the
     * region. Otherwise it sets the mode to mpi, which is not an error.
     *
     * No call between the two collectives below may throw. An exception on one
     * member would leave the others waiting in a collective forever. Use only
     * fixed buffers and C functions there.
     */
    int
    m_init(
        MPI_Comm comm,
        int rank
    ) {
        // Set it first. If this function fails, the mode is still defined.
        m_mode = mode_t::mpi;
        // Member zero creates the region and shares its name. Use a name that
        // other users cannot guess. O_EXCL makes it unique.
        char namebuf[s_name_max] = {0};
        int ok = 1;
        if (rank == 0) {
            uint64_t salt = 0;
            ok = (getrandom(&salt, sizeof(salt), 0) ==
                  static_cast<ssize_t>(sizeof(salt)));
            if (ok) {
                const int n = snprintf(
                    namebuf, s_name_max, "/qvi-barrier-%d-%016" PRIx64,
                    static_cast<int>(getpid()), salt
                );
                ok = (n > 0 && static_cast<size_t>(n) < s_name_max);
            }
            if (ok) ok = (m_map(namebuf, true) == QV_SUCCESS);
            // An empty name tells the others that the creator failed.
            if (!ok) namebuf[0] = '\0';
        }
        int mpirc = MPI_Bcast(
            namebuf, static_cast<int>(s_name_max), MPI_CHAR, 0, comm
        );
        if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
            // Do not leave the name behind in the file system.
            if (rank == 0 && namebuf[0] != '\0') (void)shm_unlink(namebuf);
            m_unmap();
            return QV_ERR_MPI;
        }
        // A member that is not on the creator's node, or does not share its
        // /dev/shm, cannot open the region and makes all members use the
        // MPI-only barrier.
        if (namebuf[0] == '\0') {
            ok = 0;
        }
        else if (rank != 0) {
            ok = (m_map(namebuf, false) == QV_SUCCESS);
        }
        // Check that the futex call works here. No member waits yet, so this
        // wake has no effect other than the check.
        if (ok) ok = (futex_wake_all(&m_region->generation) == QV_SUCCESS);
        // After this call all members are attached, so the name is not needed.
        int all_ok = 0;
        mpirc = MPI_Allreduce(&ok, &all_ok, 1, MPI_INT, MPI_MIN, comm);
        if (rank == 0 && namebuf[0] != '\0') (void)shm_unlink(namebuf);
        if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
            // The members may now disagree on the mode. The MPI library is in
            // an error state, so there is no way to repair that here.
            m_unmap();
            return QV_ERR_MPI;
        }
        if (!all_ok) {
            m_unmap();
            return QV_SUCCESS;
        }
        m_mode = mode_t::shm;
        return QV_SUCCESS;
    }
    /** Blocks until all size members of comm called this function. */
    int
    m_wait(
        MPI_Comm comm,
        int size
    ) {
        const uint32_t gen = m_generation;
        std::atomic_ref<uint32_t> arrived(m_region->arrived);
        std::atomic_ref<uint32_t> generation(m_region->generation);
        const uint32_t before = arrived.fetch_add(1, std::memory_order_acq_rel);
        if (before + 1 == static_cast<uint32_t>(size)) {
            // Last to arrive. Reset the counter before the round number
            // changes: the others can arrive for the next round only after
            // they see the new round number.
            arrived.store(0, std::memory_order_relaxed);
            generation.store(gen + 1, std::memory_order_release);
            m_generation = gen + 1;
            return futex_wake_all(&m_region->generation);
        }
        while (generation.load(std::memory_order_acquire) == gen) {
            bool timed_out = false;
            const int rc = futex_wait_timeout(
                &m_region->generation, gen, s_progress_ms, &timed_out
            );
            if (qvi_unlikely(rc != QV_SUCCESS)) return rc;
            if (!timed_out) continue;
            // Nothing happened for a while. Call into MPI so that pending
            // operations of this process make progress.
            int flag = 0;
            const int mpirc = MPI_Iprobe(
                MPI_ANY_SOURCE, MPI_ANY_TAG, comm, &flag, MPI_STATUS_IGNORE
            );
            if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;
        }
        m_generation = gen + 1;
        return QV_SUCCESS;
    }
};
#else
/**
 * The system cannot build the shared-memory barrier (see
 * cmake/QVCheckShmBarrier.cmake), so every communicator uses the MPI-only
 * barrier.
 */
struct qvi_mpi_comm::barrier_state {
    enum class mode_t { uninit, shm, mpi };
    mode_t m_mode = mode_t::uninit;
    int
    m_init(
        MPI_Comm,
        int
    ) {
        m_mode = mode_t::mpi;
        return QV_SUCCESS;
    }
    int
    m_wait(
        MPI_Comm,
        int
    ) {
        return QV_ERR_NOT_SUPPORTED;
    }
};
#endif

std::shared_ptr<qvi_mpi_comm::barrier_state>
qvi_mpi_comm::s_barrier_state_new(void)
{
    return std::make_shared<barrier_state>();
}

int
qvi_mpi_comm::barrier(void) const
{
    // Nothing to wait for.
    if (m_size == 1) return QV_SUCCESS;
    barrier_state *const bs = m_barrier.get();
    if (qvi_likely(bs)) {
        // The first call sets up the shared memory. All members of the
        // communicator call barrier() together, so this is collective.
        if (qvi_unlikely(bs->m_mode == barrier_state::mode_t::uninit)) {
            // The set-up uses blocking MPI collectives, and a blocking MPI call
            // polls at full speed. A member that arrives early would then use
            // its CPU for as long as the last member is away, which can be the
            // whole of a long compute phase. Let all members arrive in the
            // sleepy barrier first. The collectives then finish at once.
            int rc = sleepy_node_barrier(m_mpi_comm);
            if (qvi_unlikely(rc != QV_SUCCESS)) return rc;
            rc = bs->m_init(m_mpi_comm, m_rank);
            if (qvi_unlikely(rc != QV_SUCCESS)) return rc;
        }
        if (qvi_likely(bs->m_mode == barrier_state::mode_t::shm)) {
            return bs->m_wait(m_mpi_comm, m_size);
        }
    }
    return sleepy_node_barrier(m_mpi_comm);
}

qvi_mpi::qvi_mpi(
    MPI_Comm comm
) {
    // If MPI isn't initialized, then we can't continue.
    int inited = 0;
    const int mpirc = MPI_Initialized(&inited);
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
        throw qvi_runtime_error(QV_ERR_MPI);
    }
    if (qvi_unlikely(!inited)) {
        const cstr_t ers = "MPI is not initialized. Cannot continue.";
        qvi_log_error(ers);
        throw qvi_runtime_error(QV_ERR_MPI);
    }

    int rc = m_create_intrinsic_comms(comm);
    if (qvi_unlikely(rc != QV_SUCCESS)) {
        throw qvi_runtime_error(rc);
    }

    rc = m_create_intrinsic_groups();
    if (qvi_unlikely(rc != QV_SUCCESS)) {
        throw qvi_runtime_error(rc);
    }

    rc = m_create_admin_comms();
    if (qvi_unlikely(rc != QV_SUCCESS)) {
        throw qvi_runtime_error(rc);
    }

    rc = m_start_daemons();
    if (qvi_unlikely(rc != QV_SUCCESS)) {
        throw qvi_runtime_error(rc);
    }
}

qvi_mpi::~qvi_mpi(void)
{
    for (auto &i : m_group_tab) {
        qvi_mpi_comm::free(i.second.qvcomm);
    }
}

std::vector<pid_t>
qvi_mpi_group::pids(void) const
{
    static_assert(
        sizeof(int) == sizeof(pid_t),
        "int and pid_t must have the same size."
    );

    const pid_t mypid = getpid();
    std::vector<pid_t> allpids(qvcomm.m_size);

    const int mpirc = MPI_Allgather(
        &mypid, 1, MPI_INT, allpids.data(),
        1, MPI_INT, qvcomm.m_mpi_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
        throw qvi_runtime_error(QV_ERR_MPI);
    }
    return allpids;
}

int
qvi_mpi_group::barrier(void) const
{
    return qvcomm.barrier();
}

int
qvi_mpi_group::gather_bbuffs(
    const qvi_bbuff &txbuff,
    int root,
    std::vector<qvi_bbuff> &rxbuffs
) const {
    const int send_count = static_cast<int>(txbuff.size());
    const int group_id = qvcomm.m_rank;
    const int group_size = qvcomm.m_size;

    int rc = QV_SUCCESS, mpirc = MPI_SUCCESS;
    std::vector<int> rxcounts, displs;
    std::vector<byte_t> allbytes;

    if (group_id == root) {
        rxcounts.resize(group_size);
    }
    // Figure out now much data are sent by each participant.
    mpirc = MPI_Gather(
        &send_count, 1, MPI_INT,
        rxcounts.data(), 1, MPI_INT,
        root, qvcomm.m_mpi_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;
    // Root sets up relevant Gatherv data structures.
    if (group_id == root) {
        displs.resize(group_size);

        int total_bytes = 0;
        for (int i = 0; i < group_size; ++i) {
            displs[i] = total_bytes;
            total_bytes += rxcounts[i];
        }
        allbytes.resize(total_bytes);
    }

    mpirc = MPI_Gatherv(
        txbuff.cdata(), send_count, MPI_UINT8_T,
        allbytes.data(), rxcounts.data(), displs.data(),
        MPI_UINT8_T, root, qvcomm.m_mpi_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;
    // Root creates new buffers from data gathered from each participant.
    if (group_id == root) {
        rxbuffs.resize(group_size);
        byte_t *bytepos = allbytes.data();
        for (int i = 0; i < group_size; ++i) {
            rc = rxbuffs[i].append(bytepos, rxcounts[i]);
            if (rc != QV_SUCCESS) return rc;
            bytepos += rxcounts[i];
        }
    }
    return QV_SUCCESS;
}

int
qvi_mpi_group::scatter_bbuffs(
    const std::vector<qvi_bbuff> &txbuffs,
    int root,
    qvi_bbuff &rxbuff
) const {
    const int group_size = qvcomm.m_size;
    const int group_id = qvcomm.m_rank;

    int mpirc = MPI_SUCCESS, rxcount = 0;
    int total_bytes = 0;
    std::vector<int> txcounts, displs;
    std::vector<byte_t> mybytes, txbytes;
    // Root sets up relevant Scatterv data structures.
    if (group_id == root) {
        txcounts.resize(group_size);
        displs.resize(group_size);

        for (int i = 0; i < group_size; ++i) {
            txcounts[i] = static_cast<int>(txbuffs[i].size());
            displs[i] = total_bytes;
            total_bytes += txcounts[i];
        }
        // A flattened buffer containing all the relevant information.
        txbytes.resize(total_bytes);
        // Copy buffer data into flattened buffer.
        byte_t *bytepos = txbytes.data();
        for (int i = 0; i < group_size; ++i) {
            memmove(bytepos, txbuffs[i].cdata(), txcounts[i]);
            bytepos += txcounts[i];
        }
    }
    // Scatter buffer sizes.
    mpirc = MPI_Scatter(
        txcounts.data(), 1, MPI_INT,
        &rxcount, 1, MPI_INT,
        root, qvcomm.m_mpi_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;
    // Everyone allocates a buffer for their data.
    mybytes.resize(rxcount);

    mpirc = MPI_Scatterv(
        txbytes.data(), txcounts.data(), displs.data(), MPI_UINT8_T,
        mybytes.data(), rxcount, MPI_UINT8_T, root, qvcomm.m_mpi_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;

    return rxbuff.append(mybytes.data(), rxcount);
}

int
qvi_mpi_group::comm_dup(
    MPI_Comm *comm
) const {
    const int rc = MPI_Comm_dup(qvcomm.m_mpi_comm, comm);
    if (qvi_unlikely(rc != MPI_SUCCESS)) return QV_ERR_MPI;
    return QV_SUCCESS;
}

/**
 * Creates 'node' communicators from an arbitrary MPI communicator.
 */
static int
mpi_comm_to_new_node_comm(
    MPI_Comm comm,
    MPI_Comm *node_comm
) {
    const int rc = MPI_Comm_split_type(
        comm, MPI_COMM_TYPE_SHARED,
        0, MPI_INFO_NULL, node_comm
    );
    if (qvi_unlikely(rc != MPI_SUCCESS)) {
        qvi_log_error("MPI_Comm_split_type(MPI_COMM_TYPE_SHARED) failed");
        *node_comm = MPI_COMM_NULL;
        return QV_ERR_MPI;
    }
    return QV_SUCCESS;
}

/**
 * Initializes a QV group from an MPI communicator.
 */
static int
group_init_from_mpi_comm(
    MPI_Comm comm,
    qvi_mpi_group &group
) {
    group.qvcomm = qvi_mpi_comm(comm, false);
    return QV_SUCCESS;
}

/**
 * Creates intrinsic communicators.
 */
int
qvi_mpi::m_create_intrinsic_comms(
    MPI_Comm comm
) {
    // Create node communicator.
    MPI_Comm node_comm = MPI_COMM_NULL;
    const int rc = mpi_comm_to_new_node_comm(comm, &node_comm);
    if (qvi_unlikely(rc != QV_SUCCESS)) return rc;
    // MPI_COMM_SELF duplicate.
    m_self_comm = qvi_mpi_comm(MPI_COMM_SELF, true);
    // Node communicator, no duplicate necessary here: created above.
    m_node_comm = qvi_mpi_comm(node_comm, false);
    // 'World' (aka initializing communicator) duplicate.
    m_world_comm = qvi_mpi_comm(comm, true);
    return QV_SUCCESS;
}

int
qvi_mpi::m_create_intrinsic_groups(void)
{
    int rc = add_group(qvi_mpi_group(m_self_comm), QVI_MPI_GROUP_SELF);
    if (qvi_unlikely(rc != QV_SUCCESS)) return rc;

    rc = add_group(qvi_mpi_group(m_node_comm), QVI_MPI_GROUP_NODE);
    if (qvi_unlikely(rc != QV_SUCCESS)) return rc;

    return add_group(qvi_mpi_group(m_world_comm), QVI_MPI_GROUP_WORLD);
}

int
qvi_mpi::m_create_admin_comms(void)
{
    assert(m_node_comm.m_mpi_comm != MPI_COMM_NULL);
    // Create a communicator that has node rank zero members in it. We will call
    // those processes 'node representatives.'
    const int color = (m_node_comm.m_rank == 0) ? 0 : MPI_UNDEFINED;
    MPI_Comm node_rep_comm;
    int mpirc = MPI_Comm_split(
        m_node_comm.m_mpi_comm, color,
        m_world_comm.m_rank, &node_rep_comm
    );
    if (qvi_unlikely(mpirc != MPI_SUCCESS)) return QV_ERR_MPI;
    // Part of the node representatives communicator.
    if (node_rep_comm != MPI_COMM_NULL) {
        m_node_rep_comm = qvi_mpi_comm(node_rep_comm, false);
        // Add the comm to the group.
        return add_group(m_node_rep_comm);
    }
    return QV_SUCCESS;
}

int
qvi_mpi::get_portno_from_env(
    const qvi_mpi_comm &comm,
    int &portno
) {
    assert(comm.m_mpi_comm != MPI_COMM_NULL);

    int rc = QV_SUCCESS;
    do {
        MPI_Comm rep_comm = comm.m_mpi_comm;
        // Is QV_PORT set on this node, in my environment?
        const bool envset = qvi_envset(QVI_ENV_PORT);
        // See if any processes have QV_PORT set.
        bool anyset = 0;
        // See if QV_PORT is set on any of the nodes, while counting them.
        int mpirc = MPI_Allreduce(
            &envset, &anyset, 1, MPI_CXX_BOOL, MPI_LOR, rep_comm
        );
        if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
            rc = QV_ERR_MPI;
            break;
        }
        if (anyset) {
            // If this fails, envport is set to QVI_COMM_PORT_UNSET.
            int envport = qvi_port_from_env();

            std::vector<int> portnos(comm.m_size);
            mpirc = MPI_Allgather(
                &envport, 1, MPI_INT,
                portnos.data(),
                1, MPI_INT, rep_comm
            );
            if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
                rc = QV_ERR_MPI;
                break;
            }
            // Pick one from the group.
            for (const auto pn : portnos) {
                if (pn == QVI_PORT_UNSET) continue;
                portno = pn;
            }
        }
    } while (false);
    if (qvi_unlikely(rc != QV_SUCCESS)) {
        portno = QVI_PORT_UNSET;
    }
    return rc;
}

int
qvi_mpi::m_start_daemons(void)
{
    int rc = QV_SUCCESS, ret = QV_SUCCESS;
    do {
        // Default port.
        int portno = QVI_PORT_UNSET;
        // Not a node representative, so wait in barrier below.
        if (m_node_rep_comm.m_mpi_comm == MPI_COMM_NULL) break;
        // The rest do all the work.
        rc = get_portno_from_env(m_node_rep_comm, portno);
        if (qvi_unlikely(rc != QV_SUCCESS)) break;
        // Try to use the requested port.
        if (portno != QVI_PORT_UNSET) {
            // If there is an active session using the given port, use it.
            rc = qvi_session_discover(16, portno);
            if (rc == QV_SUCCESS) break;
            // Else start up the daemon using the requested port.
            rc = qvi_start_quo_vadisd(portno);
            // Done!
            break;
        }
        // No port requested, so try to discover one.
        rc = qvi_session_discover(16, portno);
        // Found one, so use it.
        if (rc == QV_SUCCESS) break;
        // Else, start up the daemon using our default port number.
        rc = qvi_start_quo_vadisd(57550);
    } while (false);
    // See if any errors happened above, but all barrier to avoid hangs.
    if (qvi_unlikely(rc != QV_SUCCESS)) ret = rc;
    rc = m_node_comm.barrier();
    if (qvi_unlikely(rc != QV_SUCCESS)) ret = rc;
    return ret;
}

int
qvi_mpi::add_group(
    const qvi_mpi_group &group,
    qvi_group_id_t given_id
) {
    qvi_group_id_t gid = given_id;
    // Marker used to differentiate between intrinsic and automatic IDs.
    if (given_id == QVI_MPI_GROUP_NULL) {
        const int rc = qvi_group::next_id(&gid);
        if (qvi_unlikely(rc != QV_SUCCESS)) return rc;
    }
    m_group_tab.insert({gid, group});
    return QV_SUCCESS;
}

int
qvi_mpi::group_from_group_id(
    qvi_group_id_t id,
    qvi_mpi_group &group
) {
    auto got = m_group_tab.find(id);
    if (qvi_unlikely(got == m_group_tab.end())) {
        group = {};
        return QV_ERR_NOT_FOUND;
    }
    group = got->second;
    return QV_SUCCESS;
}

int
qvi_mpi::group_from_split(
    const qvi_mpi_group &parent,
    int color,
    int key,
    qvi_mpi_group &child
) {
    int rc = QV_SUCCESS;
    MPI_Comm split_comm = MPI_COMM_NULL;

    // A member that opted out of the split (QV_SPLIT_UNDEFINED) must not be
    // placed into any child communicator. MPI_Comm_split() only accepts a
    // non-negative color or the special MPI_UNDEFINED sentinel; the QV-level
    // QV_SPLIT_UNDEFINED value (-1) is neither, so translate it here.
    const int mpi_color = (color == QV_SPLIT_UNDEFINED)
                        ? MPI_UNDEFINED
                        : color;

    do {
        const int mpirc = MPI_Comm_split(
            parent.qvcomm.m_mpi_comm, mpi_color, key, &split_comm
        );
        if (qvi_unlikely(mpirc != MPI_SUCCESS)) {
            rc = QV_ERR_MPI;
            break;
        }
        // A member that opted out receives MPI_COMM_NULL from the split. It has
        // no child group; the scope layer discards it (returning a NULL scope
        // to the caller), so just hand back an empty group here.
        if (split_comm == MPI_COMM_NULL) {
            child = {};
            break;
        }
        rc = group_from_mpi_comm(split_comm, child);
    } while (false);

    if (qvi_unlikely(rc != QV_SUCCESS)) {
        child = {};
    }

    if (split_comm != MPI_COMM_NULL) {
        MPI_Comm_free(&split_comm);
    }
    return rc;
}

int
qvi_mpi::group_from_mpi_comm(
    MPI_Comm comm,
    qvi_mpi_group &group
) {
    int rc = QV_SUCCESS;
    MPI_Comm node_comm = MPI_COMM_NULL;

    do {
        rc = mpi_comm_to_new_node_comm(comm, &node_comm);
        if (qvi_unlikely(rc != QV_SUCCESS)) break;

        rc = group_init_from_mpi_comm(node_comm, group);
        if (qvi_unlikely(rc != QV_SUCCESS)) break;

        rc = add_group(group);
    } while (false);

    if (rc != QV_SUCCESS) {
        group = {};
        if (node_comm != MPI_COMM_NULL) {
            MPI_Comm_free(&node_comm);
        }
    }
    return rc;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
