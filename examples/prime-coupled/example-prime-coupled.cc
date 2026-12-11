/* -*- Mode: C++; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c)      2026 Triad National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file example-prime-coupled.cc
 *
 * Coupled prime example (MPI + OpenMP + Quo Vadis).
 *
 * PURPOSE
 *
 * The program is a small model of a coupled HPC code. Its two phases need
 * different run-time geometries (ranks x threads, binding, leader placement).
 * It shows what each way of running such a code costs. It does not compute
 * anything useful.
 *
 * THE TWO PHASES
 *
 * Phase 1 (screen). Miller-Rabin test of every odd candidate in [3, n]. Each
 * candidate is independent. The work is compute bound. There is no shared data
 * and no communication. The best geometry is one single-threaded MPI rank per
 * core, each rank bound to its own core. Any geometry with fewer ranks leaves
 * cores idle here, because the screen is serial inside a rank.
 *
 * Phase 2 (evaluate). The survivors (the primes) go through heavy_eval(), a
 * series with about work2 * sqrt(p) terms. Each survivor is independent too.
 * But the survivors are known only after Phase 1 ends, and their cost is
 * uneven: primes are denser at low values, and the cost of one prime grows
 * with p. The best geometry is a few leaders (here one per resource, for
 * example one per NUMA node). Each leader holds all survivors of its group in
 * one list and spreads the list over all cores of the group with OpenMP
 * dynamic scheduling.
 *
 * In this model Phase 2 needs the shared list only for load balance. The
 * kernel is compute bound and has no locality. A flat MPI run with a balanced
 * share is as fast. In real codes the Phase 2 geometry can also help in other
 * ways: the threads of a leader share its caches, a leader holds one copy of
 * the data for its group, and fewer ranks take part in collectives. This model
 * has none of these.
 *
 * THE REMAP
 *
 * Between the phases the survivors move from all ranks to the leader of each
 * group. The leader widens its binding from one core to every core of the
 * group. The other ranks wait. In the qv mode the wait sleeps in the kernel
 * (qv_barrier). In the agglom mode it polls with a back-off
 * (wait_ibarrier). In both cases the idle ranks must not take cycles from the
 * leader's threads.
 *
 * MODES (--mode)
 *
 *   mpi-only  Flat MPI. The launcher starts one rank per core. Each rank
 *             screens its share and evaluates its own survivors serially.
 *             There is no remap. Fixed geometry for both phases.
 *   hybrid    Fixed MPI + OpenMP. The launcher starts H ranks of T threads.
 *             Each rank screens its share serially (the threads are idle in
 *             Phase 1) and evaluates its own survivors with T threads. There
 *             is no remap. Fixed geometry for both phases.
 *   agglom    Plain-MPI control for qv. The launcher starts one unbound rank
 *             per core. After Phase 1 the program gathers the survivors on
 *             --leaders-per-node leaders by hand. Only the leaders evaluate,
 *             each with OpenMP threads. Nothing is pinned.
 *   qv        Quo Vadis. The launcher starts one unbound rank per core. Each
 *             rank takes its own core from Quo Vadis right after MPI_Init
 *             (bind_own_core). After Phase 1, qv_split_at() groups the ranks
 *             by --granularity resource, one leader gathers the survivors,
 *             and the leader rebinds to every core of its resource. The number
 *             of leaders comes from the topology at run time.
 *   qv-cached Like qv, but the split scope and its communicator are made once,
 *             before the repetitions. The remap is the gather only. It
 *             separates the one-time setup from the steady-state cost. The
 *             thread split in Phase 2 runs in every repetition.
 *   qv-cached-all
 *             Like qv-cached, with the thread scopes of the leader made once
 *             too. What is left in every repetition is the gather, the
 *             rebinds, and the barrier. The cost of the mechanism in an
 *             iterative code that caches its scopes.
 *
 * LAYOUT (--layout)
 *
 *   strided   Block-cyclic. Blocks of CYCLIC_BLOCK odd candidates go to the
 *             ranks in turn. Every rank sees low and high values, so the
 *             survivors have about the same count and cost on every rank.
 *   blocked   Each rank gets one contiguous range. The ranks with high values
 *             get fewer, but more costly, primes. The mpi-only and hybrid
 *             modes keep their survivors where Phase 1 left them, so Phase 2
 *             is unbalanced. The agglom and qv modes gather all survivors in
 *             one list and use dynamic scheduling, so they do not care.
 *
 * CHANGING WORK (--schedule, --adapt)
 *
 * Without a schedule every repetition does the same work, so the best
 * geometry never changes. --schedule gives each repetition its own n, work1,
 * work2, and layout. The steps repeat in turn. A balanced step (strided) or a
 * step with a heavy Phase 1 likes flat MPI. An unbalanced step (blocked) with
 * a heavy Phase 2 likes a gather. The row then holds the sums over the
 * repetitions, which is the time of the whole job. The result is the sum of
 * the sums, so the result gate applies to it.
 *
 * An agglom or qv run that always gathers pays for the remap in the steps that
 * do not need it. --adapt is a run-time policy of both modes: after Phase 1
 * the ranks compare the cost of their survivors (should_remap()) and gather
 * only if the largest cost is more than --adapt-threshold times the mean. The
 * policy is the same code in both modes, so the comparison shows the cost of
 * the mechanism (hand-coded groups against Quo Vadis) and not of the policy.
 *
 * --loops K runs Phase 2 as K consecutive OpenMP loops, each with a barrier.
 * A real code can have many loops per step. The barrier of the OpenMP runtime
 * is slow if the runtime counts too few CPUs (see bind_own_core()). A large K
 * makes that visible in the application.
 *
 * MEMORY-BOUND PHASE 2 (--p2 memory)
 *
 * The default Phase 2 kernel is compute bound, so where the tasks run does
 * not change its speed. --p2 memory replaces it with a kernel that loads
 * random words from a table (mem_eval()). If the table is larger than the
 * caches, the speed depends on the memory system: how many cores share the
 * bandwidth, and how many copies of the table the node holds. Every rank
 * allocates and touches its own copy before the timed repetitions, as a flat
 * MPI code does with a table that it replicates. The copies on a node must fit
 * in --mem-budget-mb. The kernel adds integers, so the result is exact and
 * independent of the order of the additions. The result gate needs no
 * tolerance for it.
 *
 * RESULT GATE
 *
 * Two checks guard the answer. First, every mode prints the same sum over all
 * primes. The sum differs between modes only in the order of the floating-point
 * additions. run-sweep.sh compares the results with a relative tolerance.
 * Second, the program compares the number of primes with the known value (see
 * the "check" line under OUTPUT). It exits with a non-zero status if they
 * differ.
 *
 * OUTPUT
 *
 * One row: "mode phase1 remap phase2 total result", in seconds. Each time is
 * the maximum over the ranks for one repetition. The program prints the
 * minimum over the repetitions of each column on its own. So phase1 + remap +
 * phase2 can be larger than total. Total is the minimum of the per-repetition
 * sums. The remap column is not the same thing in every mode (see run_qv() and
 * run_agglom()). Every mode ends the timed interval with a barrier after the
 * final Allreduce.
 *
 * Lines that start with '#' follow the row. The "best-rep" line has all times
 * of the repetition with the smallest total, so the numbers belong together.
 * --per-rep prints one such line for every repetition. The keys are:
 *
 *   phase1 remap phase2  The three phases. Their sum is total.
 *   split    Time of the split calls (qv_split_at, or the two MPI splits of
 *            agglom). Zero in qv-cached.
 *   dup      Time of qv_mpi_comm_dup.
 *   gather   Time of the gather on the leader.
 *   rebind   Time of the leader's qv_bind_push and qv_bind_pop.
 *   thsplit  Time of the thread split and free on the leader.
 *   thbind   Time of the bind and unbind of thread 0 of the leader.
 *   eval     Time of the loop of the leader (the parallel region).
 *   wait     Time that a rank that is not a leader waits in Phase 2.
 *
 * Each sub-time is the largest over the ranks. The sub-times of the remap need
 * not add up to remap, because remap also holds the wait for the slowest rank.
 * --probe measures the idle-rank barriers on their own (see probe_barriers()).
 * With --idle-wait spin the idle ranks wait in MPI_Barrier, which spins. Use
 * it to see what idle ranks cost the leader's threads (compare eval).
 *
 * The "work", "rate", and "check" lines show what the program computed. "work"
 * has the totals over all ranks: the candidates and Miller-Rabin tests of
 * Phase 1, the primes found, and the terms (or loads) of Phase 2. "rate"
 * divides the work by the phase times of the row. "check" compares the number
 * of primes with the known value (a table for powers of ten, else a serial
 * sieve for n up to 2^28). It prints PASS or FAIL, or "skipped" for a larger n.
 *
 * USAGE (MPICH, 6 cores, one NUMA node; "quo-vadisd --no-daemonize --port
 * $QV_PORT" must run for the qv mode and QV_PORT must be set)
 *
 *   mpiexec -bind-to core -n 6 example-prime-coupled --mode mpi-only
 *   OMP_PROC_BIND=spread OMP_PLACES=cores \
 *     mpiexec -bind-to none -n 1 example-prime-coupled --mode hybrid \
 *       --threads 6
 *   OMP_PROC_BIND=spread OMP_PLACES=cores \
 *     mpiexec -bind-to user:0+1+2,3+4+5 -n 2 example-prime-coupled \
 *       --mode hybrid --threads 3
 *   mpiexec -bind-to none -n 6 example-prime-coupled --mode agglom \
 *     --leaders-per-node 1
 *   mpiexec -bind-to none -n 6 example-prime-coupled --mode qv \
 *     --granularity numa --show-binding
 *   mpiexec -bind-to none -n 6 example-prime-coupled --mode qv-cached \
 *     --per-rep --probe
 *
 * Do not launch the qv mode with -bind-to core for real runs. See
 * bind_own_core(). run-sweep.sh runs that launch as a control (qv-core).
 *
 * HPC ANALOGUES
 *
 * Each entry names a pattern of real HPC codes and tells what this program
 * does.
 *
 *   mpi-only  MPI everywhere. Real codes can pay for many ranks in memory per
 *             rank (halos, replicated tables) and in collective cost. Here the
 *             ranks share nothing, so flat MPI pays almost nothing.
 *   hybrid    One MPI rank per NUMA node or socket with OpenMP threads inside.
 *             Here Phase 1 is serial inside each rank, so the threads idle for
 *             the whole phase.
 *   agglom    Coarse-grid agglomeration in multigrid, for example PETSc
 *             PCTELESCOPE or the reduction of active ranks on coarse levels in
 *             hypre. The program hand-codes it. It finds the node with
 *             MPI_COMM_TYPE_SHARED and takes a leader count from the command
 *             line, so it knows nothing about NUMA domains or caches. It pins
 *             nothing. Real agglomeration can keep the launcher binding. A
 *             group is a run of consecutive ranks of the node, so the groups
 *             match the NUMA domains only if the launcher places the ranks in
 *             order and the leader count equals the number of domains. If the
 *             rank count of the node is not a multiple of the leader count,
 *             there are fewer groups than leaders.
 *   qv        The same agglomeration as agglom, but Quo Vadis finds the
 *             topology and changes the binding at run time. The number of
 *             leaders is the number of --granularity resources (NUMA domains
 *             by default), so it follows the machine and not the command line.
 *             Quo Vadis adds two costs that hand-coded agglomeration does not
 *             have. It needs a daemon (quo-vadisd), and the qv mode makes Quo
 *             Vadis calls in every repetition (split, communicator duplicate,
 *             rebind, thread split). qv-cached makes the split scope once, and
 *             qv-cached-all also makes the thread scopes once.
 *   in situ analysis
 *             Phase 1 is the simulation. Phase 2 is analysis on a few staged
 *             cores. Real in situ codes can overlap the analysis with the next
 *             simulation step. Here the phases run one after the other on the
 *             same cores.
 *   multi-physics coupling
 *             Phase 1 is one physics module (many small tasks). Phase 2 is a
 *             second module that wants fewer, wider tasks. Real coupling can
 *             exchange structured fields. Here the exchange is a gather of a
 *             list.
 */

#include "quo-vadis-mpi.h"
#include "quo-vadis-thread.h"

#include <omp.h>
#include <sched.h>
#include <unistd.h>

#include <time.h>

#include <algorithm>
#include <cinttypes>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

/** Prints the location and a message, then aborts all ranks. */
#define panic(...)                                                             \
do {                                                                           \
    fprintf(stderr, "\n%s@%d: ", __func__, __LINE__);                          \
    fprintf(stderr, __VA_ARGS__);                                              \
    fprintf(stderr, "\n");                                                     \
    fflush(stderr);                                                            \
    MPI_Abort(MPI_COMM_WORLD, 1);                                              \
} while (0)

/** Calls a Quo Vadis function and panics on any return code but success. */
#define qvchk(call)                                                            \
do {                                                                           \
    const int qvrc = (call);                                                   \
    if (qvrc != QV_SUCCESS) {                                                  \
        panic("%s failed (rc=%s)", #call, qv_err_string(qvrc));                \
    }                                                                          \
} while (0)

/** Calls an MPI function and panics on any return code but success. */
#define mpichk(call)                                                           \
do {                                                                           \
    const int mpirc = (call);                                                  \
    if (mpirc != MPI_SUCCESS) {                                                \
        char mpistr[MPI_MAX_ERROR_STRING];                                     \
        int mpilen = 0;                                                        \
        MPI_Error_string(mpirc, mpistr, &mpilen);                              \
        panic("%s failed (rc=%s)", #call, mpistr);                             \
    }                                                                          \
} while (0)

// The largest n for which the product of two residues below n fits in
// uint64_t. powmod() and mr_round() rely on this (2^32 is about 4.29e9).
static constexpr uint64_t MAX_N = 4000000000ULL;

/**
 * The timing slots of one repetition. The first three are the phases. The
 * others break the phases down. A slot that a mode does not use stays zero.
 */
enum timing_t {
    T_PHASE1,
    T_REMAP,
    T_PHASE2,
    T_SPLIT,
    T_DUP,
    T_GATHER,
    T_REBIND,
    T_THSPLIT,
    T_THBIND,
    T_EVAL,
    T_WAIT,
    T_REMAPPED,
    T_COUNT
};

/** The key of each timing slot in the '#' lines. */
static const std::map<timing_t, std::string> timing_names = {
    {T_PHASE1, "phase1"},
    {T_REMAP, "remap"},
    {T_PHASE2, "phase2"},
    {T_SPLIT, "split"},
    {T_DUP, "dup"},
    {T_GATHER, "gather"},
    {T_REBIND, "rebind"},
    {T_THSPLIT, "thsplit"},
    {T_THBIND, "thbind"},
    {T_EVAL, "eval"},
    {T_WAIT, "wait"},
    {T_REMAPPED, "remapped"}
};

/** Returns the name of key in names, or an empty string if it has none. */
template <typename T>
static const char *
name_of(
    const std::map<T, std::string> &names,
    T key
) {
    const auto got = names.find(key);
    if (got == names.end()) return "";
    return got->second.c_str();
}

/** Sets *key to the key whose name is s. Returns false if no key has it. */
template <typename T>
static bool
key_of(
    const std::map<T, std::string> &names,
    const char *s,
    T *key
) {
    for (const auto &[k, name] : names) {
        if (name == s) {
            *key = k;
            return true;
        }
    }
    return false;
}

/** The result of one repetition on one rank. Times are in seconds. */
struct run_result {
    double sum;
    double t[T_COUNT];
    // The work of this rank. Phase 1 candidates tested, primes found in
    // Phase 1, and Phase 2 terms (or loads) that this rank evaluated.
    uint64_t ncand;
    uint64_t nprimes;
    uint64_t nterms;
};

/** The work of one repetition, summed over all ranks. */
struct work_t {
    uint64_t ncand;
    // Full Miller-Rabin tests: the candidates times work1.
    uint64_t nmr;
    uint64_t nprimes;
    uint64_t nterms;
};

/** The configuration selected with --mode. */
enum config_t {
    CONFIG_MPI_ONLY,
    CONFIG_HYBRID,
    CONFIG_AGGLOM,
    CONFIG_QV,
    CONFIG_QV_CACHED,
    CONFIG_QV_CACHED_ALL
};

/** The --mode name of each configuration. */
static const std::map<config_t, std::string> config_names = {
    {CONFIG_MPI_ONLY, "mpi-only"},
    {CONFIG_HYBRID, "hybrid"},
    {CONFIG_AGGLOM, "agglom"},
    {CONFIG_QV, "qv"},
    {CONFIG_QV_CACHED, "qv-cached"},
    {CONFIG_QV_CACHED_ALL, "qv-cached-all"}
};

/** Returns true if the configuration needs the daemon and a Quo Vadis scope. */
static bool
config_uses_qv(
    config_t config
) {
    return config == CONFIG_QV ||
           config == CONFIG_QV_CACHED ||
           config == CONFIG_QV_CACHED_ALL;
}

/** How Phase 1 assigns candidates to ranks. See the file comment. */
enum layout_t {
    LAYOUT_STRIDED,
    LAYOUT_BLOCKED
};

/** The --granularity name of each resource that the qv modes split at. */
static const std::map<qv_hw_type_t, std::string> resource_names = {
    {QV_HW_MACHINE, "machine"},
    {QV_HW_PACKAGE, "socket"},
    {QV_HW_NUMANODE, "numa"}
};

/** The --layout name of each layout. */
static const std::map<layout_t, std::string> layout_names = {
    {LAYOUT_STRIDED, "strided"},
    {LAYOUT_BLOCKED, "blocked"}
};

/**
 * One step of a --schedule. A zero n, work1, or work2, or a negative layout,
 * means that the step uses the global option.
 */
struct step_t {
    uint64_t n;
    long work1;
    long work2;
    int layout;
};

/** The command-line options. */
struct options {
    uint64_t n = 1000000;
    long work1 = 1;
    long work2 = 4;
    int reps = 3;
    config_t config = CONFIG_QV;
    int threads = 0;
    int leaders_per_node = 1;
    qv_hw_type_t resource = QV_HW_NUMANODE;
    bool show_binding = false;
    layout_t layout = LAYOUT_STRIDED;
    bool per_rep = false;
    bool probe = false;
    bool idle_spin = false;
    std::vector<step_t> schedule;
    std::string schedule_text;
    bool adapt = false;
    double adapt_threshold = 1.10;
    int loops = 1;
    bool p2_memory = false;
    uint64_t table_mb = 256;
    uint64_t mem_budget_mb = 6144;
    const uint64_t *table = NULL;
    uint64_t table_mask = 0;
};

/** Returns a^e mod m. Needs m <= MAX_N so that no product overflows. */
static inline uint64_t
powmod(
    uint64_t a,
    uint64_t e,
    uint64_t m
) {
    uint64_t r = 1 % m;
    a %= m;
    while (e) {
        if (e & 1u) r = r * a % m;
        a = a * a % m;
        e >>= 1;
    }
    return r;
}

/**
 * One Miller-Rabin round with witness a, for n - 1 = d * 2^s with d odd.
 * Returns true if n passes (n may be prime).
 */
static inline bool
mr_round(
    uint64_t a,
    uint64_t d,
    uint64_t n,
    int s
) {
    uint64_t x = powmod(a, d, n);
    if (x == 1 || x == n - 1) return true;
    for (int i = 1; i < s; ++i) {
        x = x * x % n;
        if (x == n - 1) return true;
    }
    return false;
}

/**
 * Returns true if n is prime. The first 12 prime bases make the test exact for
 * every 64-bit n. The loop over w repeats the whole test work1 times. This
 * scales the Phase 1 cost and does not change the answer. The loops do not
 * exit early, so the cost of a candidate does not depend on its value.
 */
static bool
is_prime(
    uint64_t n,
    long work1
) {
    static const uint64_t bases[] = {
        2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37
    };
    static const int nbases =
        static_cast<int>(sizeof(bases) / sizeof(bases[0]));

    if (n < 2) return false;
    if (n < 4) return true;
    if ((n & 1u) == 0) return false;

    uint64_t d = n - 1;
    int s = 0;
    while ((d & 1u) == 0) {
        d >>= 1;
        ++s;
    }

    long npass = 0;
    for (long w = 0; w < work1; ++w) {
        bool pass = true;
        for (int i = 0; i < nbases; ++i) {
            const uint64_t a = bases[i];
            // A base that equals n (n is prime) is not a witness.
            if (a % n == 0) continue;
            if (!mr_round(a, d, n, s)) pass = false;
        }
        if (pass) ++npass;
    }
    return npass == work1;
}

// The block size of the strided layout, in odd candidates. A block is long
// enough to keep each rank's loop contiguous. It is short enough that every
// rank still gets many blocks, so the ranks share the low and the high part of
// the range. For small n the last blocks can fall on a few ranks only.
static constexpr uint64_t CYCLIC_BLOCK = 4096;

/**
 * Phase 1 with the strided layout. Returns the primes found by this rank, in
 * increasing order. Rank 0 also owns the prime 2, because the loop tests odd
 * numbers only.
 */
static std::vector<uint64_t>
screen_strided(
    int rank,
    int size,
    uint64_t n,
    long work1,
    uint64_t *ncand
) {
    std::vector<uint64_t> primes;
    if (rank == 0 && n >= 2) primes.push_back(2);
    const uint64_t stride = CYCLIC_BLOCK * static_cast<uint64_t>(size);
    for (uint64_t base = CYCLIC_BLOCK * static_cast<uint64_t>(rank); ;
         base += stride) {
        if (3 + 2 * base > n) break;
        for (uint64_t k = base; k < base + CYCLIC_BLOCK; ++k) {
            const uint64_t c = 3 + 2 * k;
            if (c > n) break;
            ++*ncand;
            if (is_prime(c, work1)) primes.push_back(c);
        }
    }
    return primes;
}

/**
 * Phase 1 with the blocked layout. The rank gets one contiguous range of the
 * odd candidates. The first (nodd % size) ranks get one more candidate. The
 * ranks that get high values find fewer primes, and these primes cost more in
 * Phase 2. That imbalance is the reason for this layout.
 */
static std::vector<uint64_t>
screen_blocked(
    int rank,
    int size,
    uint64_t n,
    long work1,
    uint64_t *ncand
) {
    std::vector<uint64_t> primes;
    if (rank == 0 && n >= 2) primes.push_back(2);
    if (n < 3) return primes;
    const uint64_t nodd = (n - 3) / 2 + 1;
    const uint64_t sz = static_cast<uint64_t>(size);
    const uint64_t r = static_cast<uint64_t>(rank);
    const uint64_t lo = nodd / sz * r + (r < nodd % sz ? r : nodd % sz);
    const uint64_t len = nodd / sz + (r < nodd % sz ? 1 : 0);
    for (uint64_t k = lo; k < lo + len; ++k) {
        const uint64_t c = 3 + 2 * k;
        ++*ncand;
        if (is_prime(c, work1)) primes.push_back(c);
    }
    return primes;
}

/**
 * Runs Phase 1 for this rank with the layout from the options. Adds the number
 * of candidates that the rank tests to *ncand.
 */
static std::vector<uint64_t>
screen(
    int rank,
    int size,
    const options &opts,
    uint64_t *ncand
) {
    return opts.layout == LAYOUT_BLOCKED ?
        screen_blocked(rank, size, opts.n, opts.work1, ncand) :
        screen_strided(rank, size, opts.n, opts.work1, ncand);
}

/** Returns the number of series terms of heavy_eval() for the prime p. */
static inline uint64_t
heavy_terms(
    uint64_t p,
    long work2
) {
    return static_cast<uint64_t>(work2) *
        (static_cast<uint64_t>(std::sqrt(static_cast<double>(p))) + 1);
}

/**
 * The Phase 2 kernel for one prime p. The series has work2 * (sqrt(p) + 1)
 * terms, so the cost depends on the data and is not known before Phase 1
 * ends. The additions for one prime always run in the same order. Only the
 * order of the sum over the primes changes between modes.
 */
static double
heavy_eval(
    uint64_t p,
    long work2
) {
    const uint64_t m = heavy_terms(p, work2);
    double acc = 0.0;
    for (uint64_t k = 1; k <= m; ++k) {
        acc += 1.0 / (static_cast<double>(k)
                   * static_cast<double>(k)
                   + static_cast<double>(p));
    }
    return acc;
}

// The memory kernel adds the low MEM_VALUE_BITS bits of each prime's sum. A
// sum of such values stays below 2^53 for any n up to MAX_N. A double then
// holds it exactly, in any order of the additions.
static constexpr int MEM_VALUE_BITS = 20;

// The memory kernel makes work2 * (sqrt(p) / MEM_DIV + 1) loads per prime.
static constexpr uint64_t MEM_DIV = 8;

/** Returns the number of table loads of mem_eval() for the prime p. */
static inline uint64_t
mem_terms(
    uint64_t p,
    long work2
) {
    return static_cast<uint64_t>(work2) * (
        static_cast<uint64_t>(std::sqrt(static_cast<double>(p))) / MEM_DIV + 1
    );
}

/** The splitmix64 finalizer. It spreads the bits of x. */
static inline uint64_t
mix64(
    uint64_t x
) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/**
 * The memory-bound Phase 2 kernel for one prime p. It loads words from random
 * places of a table that is larger than the caches. The addresses do not
 * depend on the loaded data, so the loads overlap, and the speed depends on
 * the memory system and not on the arithmetic. The values are integers, so
 * the sum over the primes is exact and does not depend on the order. The
 * table size is a power of two, and mask is its size minus one.
 */
static inline double
mem_eval(
    uint64_t p,
    long work2,
    const uint64_t *table,
    uint64_t mask
) {
    const uint64_t m = mem_terms(p, work2);
    uint64_t acc = 0, x = p;
    for (uint64_t k = 0; k < m; ++k) {
        x = mix64(x + static_cast<uint64_t>(k));
        acc += table[x & mask];
    }
    return static_cast<double>(acc & ((1ULL << MEM_VALUE_BITS) - 1));
}

/**
 * The Phase 2 kernel and its data. If table is NULL, the kernel is the
 * compute-bound heavy_eval(). Else it is mem_eval().
 */
struct kernel_t {
    long work2;
    const uint64_t *table;
    uint64_t mask;

    double
    eval(
        uint64_t p
    ) const {
        return table ? mem_eval(p, work2, table, mask) :
                       heavy_eval(p, work2);
    }

    /** Returns the terms (or loads) that eval() runs for the prime p. */
    uint64_t
    terms(
        uint64_t p
    ) const {
        return table ? mem_terms(p, work2) : heavy_terms(p, work2);
    }
};

/** Returns the Phase 2 kernel that the options select. */
static kernel_t
kernel_of(
    const options &opts
) {
    return { opts.work2, opts.table, opts.table_mask };
}

/** Returns n clamped to the range [2, MAX_N]. */
static uint64_t
clamp_n(
    uint64_t n
) {
    return std::min(std::max(n, static_cast<uint64_t>(2)), MAX_N);
}

/**
 * Returns the options of repetition r. Without a schedule these are the global
 * options. With a schedule, repetition r uses step r modulo the number of
 * steps. The values are the same in every mode and on every rank, so the
 * result of a step does not depend on the mode.
 */
static options
step_options(
    const options &opts,
    int r
) {
    options o = opts;
    if (opts.schedule.empty()) return o;
    const step_t &s = opts.schedule[static_cast<size_t>(r) %
                                    opts.schedule.size()];
    if (s.n) o.n = s.n;
    if (s.work1) o.work1 = s.work1;
    if (s.work2) o.work2 = s.work2;
    if (s.layout >= 0) o.layout = static_cast<layout_t>(s.layout);
    o.n = clamp_n(o.n);
    return o;
}

/**
 * The run-time policy of --adapt. It returns true if the ranks should gather
 * their survivors. The cost of the survivors of a rank is the sum of sqrt(p),
 * which follows the cost of Phase 2 up to the factor work2. The ranks gather
 * if the largest cost is more than threshold times the mean. Gathering moves
 * the load to one dynamic loop, so it pays for an unbalanced rank set. A
 * balanced set gains nothing and still pays for the remap. Rank 0 decides and
 * broadcasts the answer, so all ranks agree even if the reductions round
 * differently. Call it on all ranks of comm.
 */
static bool
should_remap(
    MPI_Comm comm,
    const std::vector<uint64_t> &primes,
    double threshold
) {
    int rank, size;
    mpichk(MPI_Comm_rank(comm, &rank));
    mpichk(MPI_Comm_size(comm, &size));
    double cost = 0.0;
    for (uint64_t p : primes) cost += std::sqrt(static_cast<double>(p));
    double mx = 0.0, sm = 0.0;
    mpichk(MPI_Reduce(&cost, &mx, 1, MPI_DOUBLE, MPI_MAX, 0, comm));
    mpichk(MPI_Reduce(&cost, &sm, 1, MPI_DOUBLE, MPI_SUM, 0, comm));
    int yes = 0;
    if (rank == 0) {
        const double mean = sm / size;
        yes = (mean > 0.0 && mx > threshold * mean) ? 1 : 0;
    }
    mpichk(MPI_Bcast(&yes, 1, MPI_INT, 0, comm));
    return yes != 0;
}

/**
 * Phase 2 on one thread (the mpi-only mode). Sets *t_eval to the time of the
 * loop.
 */
static double
eval_serial(
    const std::vector<uint64_t> &primes,
    const kernel_t &kernel,
    double *t_eval
) {
    const double t0 = MPI_Wtime();
    double sum = 0.0;
    for (uint64_t p : primes) sum += kernel.eval(p);
    *t_eval = MPI_Wtime() - t0;
    return sum;
}

/**
 * The work-sharing loops of Phase 2. Call it from every thread of a parallel
 * region. The primes go through "loops" consecutive loops. Each loop ends with
 * a barrier, so a large number of loops makes the cost of the barriers
 * visible. The cost per prime varies, so the loops use dynamic scheduling. A
 * chunk of 64 primes keeps the scheduling cost small. Returns the sum of the
 * primes that the calling thread evaluated.
 */
static double
eval_loops(
    const std::vector<uint64_t> &primes,
    const kernel_t &kernel,
    int loops
) {
    const long n = static_cast<long>(primes.size());
    double sum = 0.0;
    for (int c = 0; c < loops; ++c) {
        const long lo = n * c / loops, hi = n * (c + 1) / loops;
        #pragma omp for schedule(dynamic, 64)
        for (long i = lo; i < hi; ++i) {
            sum += kernel.eval(primes[i]);
        }
    }
    return sum;
}

/**
 * Phase 2 with OpenMP (the hybrid and agglom modes). If threads is zero, the
 * OpenMP default applies. The threads run eval_loops() in one parallel region.
 * Sets *t_eval to the time of the parallel region.
 */
static double
eval_omp(
    const std::vector<uint64_t> &primes,
    const kernel_t &kernel,
    int threads,
    int loops,
    double *t_eval
) {
    if (threads > 0) omp_set_num_threads(threads);
    double sum = 0.0;
    const double t0 = MPI_Wtime();
    #pragma omp parallel reduction(+:sum)
    sum += eval_loops(primes, kernel, loops);
    *t_eval = MPI_Wtime() - t0;
    return sum;
}

/**
 * The split scope and its communicator, which the qv modes remap onto. The
 * leader can keep its thread scopes too (one per core of the scope), so that
 * the repetitions make them only once. cache_threads selects that.
 */
struct remap_group {
    qv_scope_t *scope = NULL;
    MPI_Comm comm = MPI_COMM_NULL;
    qv_scope_t **th_scopes = NULL;
    int nth = 0;
    bool cache_threads = false;
};

/** Makes one thread scope per core of the scope of the group. */
static void
remap_group_threads_create(
    remap_group *g
) {
    int ncores = 1;
    qvchk(qv_hw_count(g->scope, QV_HW_CORE, &ncores));
    if (ncores < 1) ncores = 1;
    // One thread scope per core. A NULL color array lets the library choose.
    qvchk(qv_thread_split_at(
        g->scope, QV_HW_CORE, NULL, ncores,
        &g->th_scopes
    ));
    g->nth = ncores;
}

/** Frees the thread scopes of the group, if there are any. */
static void
remap_group_threads_free(
    remap_group *g
) {
    if (!g->th_scopes) return;
    qvchk(qv_thread_free(g->th_scopes, g->nth));
    g->th_scopes = NULL;
    g->nth = 0;
}

/**
 * Splits the base scope at the --granularity resource and duplicates the
 * group of the new scope as an MPI communicator. Both calls are collective.
 * Sets *t_split and *t_dup to the times of the two calls.
 */
static void
remap_group_create(
    qv_scope_t *base,
    const options &opts,
    remap_group *g,
    double *t_split,
    double *t_dup
) {
    double a0 = MPI_Wtime();
    qvchk(qv_split_at(base, opts.resource, QV_SPLIT_AUTO, &g->scope));
    *t_split = MPI_Wtime() - a0;
    a0 = MPI_Wtime();
    qvchk(qv_mpi_comm_dup(g->scope, &g->comm));
    *t_dup = MPI_Wtime() - a0;
}

/** Frees the thread scopes, the communicator, and the scope of a group. */
static void
remap_group_destroy(
    remap_group *g
) {
    remap_group_threads_free(g);
    mpichk(MPI_Comm_free(&g->comm));
    qvchk(qv_free(g->scope));
    g->scope = NULL;
}

/**
 * Phase 2 for a Quo Vadis leader. The leader widens its binding to all cores
 * of its scope, makes one thread scope per core (unless the group keeps them),
 * and binds each OpenMP thread to its own core. The threads run eval_loops(),
 * as in eval_omp(). The binding returns to the Phase 1 state before the
 * function returns. The array t gets the times of the leader's rebind (push
 * and pop), the thread split (and free), the bind and unbind of thread 0, and
 * the parallel region. The region time includes the thread bindings.
 */
static double
eval_qv(
    remap_group *g,
    const std::vector<uint64_t> &primes,
    const kernel_t &kernel,
    int loops,
    bool show_binding,
    double *t
) {
    qv_scope_t *scope = g->scope;
    char *before = NULL;
    if (show_binding) {
        qvchk(qv_bind_string(scope, QV_BIND_STRING_LOGICAL, &before));
    }
    // Widen from the leader's own core to every core of the scope.
    double t0 = MPI_Wtime();
    qvchk(qv_bind_push(scope));
    t[T_REBIND] = MPI_Wtime() - t0;
    if (show_binding) {
        char *after = NULL;
        qvchk(qv_bind_string(scope, QV_BIND_STRING_LOGICAL, &after));
        printf(
            "# qv rebind: phase1 cores [%s] -> phase2 cores [%s]\n",
            before, after
        );
        fflush(stdout);
        free(before);
        free(after);
    }

    t0 = MPI_Wtime();
    if (!g->th_scopes) remap_group_threads_create(g);
    t[T_THSPLIT] = MPI_Wtime() - t0;
    qv_scope_t **th_scopes = g->th_scopes;
    const int ncores = g->nth;

    double sum = 0.0;
    omp_set_num_threads(ncores);
    t0 = MPI_Wtime();
    #pragma omp parallel reduction(+:sum)
    {
        const int tid = omp_get_thread_num();
        // MPI is funneled, so the threads use the OpenMP clock.
        const double b0 = omp_get_wtime();
        // Each thread pins itself to its own core. The leader's mask holds
        // all cores, so threads that do not pin could share one core.
        qvchk(qv_bind_push(th_scopes[tid]));
        const double b1 = omp_get_wtime();
        sum += eval_loops(primes, kernel, loops);
        const double b2 = omp_get_wtime();
        qvchk(qv_bind_pop(th_scopes[tid]));
        const double b3 = omp_get_wtime();
        if (tid == 0) t[T_THBIND] = (b1 - b0) + (b3 - b2);
    }
    t[T_EVAL] = MPI_Wtime() - t0;

    t0 = MPI_Wtime();
    if (!g->cache_threads) remap_group_threads_free(g);
    t[T_THSPLIT] += MPI_Wtime() - t0;

    t0 = MPI_Wtime();
    qvchk(qv_bind_pop(scope));
    t[T_REBIND] += MPI_Wtime() - t0;
    return sum;
}

/**
 * Gathers the lists of all ranks of comm on rank 0, in rank order. Other ranks
 * get an empty list. The counts and displacements are MPI ints, so the
 * function panics if a count or the total does not fit.
 */
static std::vector<uint64_t>
gather_primes(
    MPI_Comm comm,
    int rank,
    int size,
    const std::vector<uint64_t> &local
) {
    if (local.size() > static_cast<size_t>(INT_MAX)) {
        panic("too many primes on one rank for an MPI int count");
    }
    const int n = static_cast<int>(local.size());
    std::vector<int> counts(rank == 0 ? static_cast<size_t>(size) : 0);
    mpichk(MPI_Gather(
        &n, 1, MPI_INT,
        rank == 0 ? counts.data() : NULL,
        1, MPI_INT, 0, comm
    ));

    std::vector<int> displs;
    std::vector<uint64_t> out;
    if (rank == 0) {
        displs.resize(size);
        int total = 0;
        for (int i = 0; i < size; ++i) {
            displs[i] = total;
            if (counts[i] > INT_MAX - total) {
                panic("gathered prime count exceeds an MPI int displacement");
            }
            total += counts[i];
        }
        out.resize(static_cast<size_t>(total));
    }
    mpichk(MPI_Gatherv(
        local.data(), n, MPI_UINT64_T,
        rank == 0 ? out.data() : NULL,
        rank == 0 ? counts.data() : NULL,
        rank == 0 ? displs.data() : NULL,
        MPI_UINT64_T, 0, comm
    ));
    return out;
}

/** Returns the number of online cores. It ignores affinity masks. */
static long
online_cores(void)
{
    return sysconf(_SC_NPROCESSORS_ONLN);
}

/**
 * Returns the number of cores in the caller's affinity mask. It falls back to
 * online_cores(). An unbound launch gives all cores. A bound launch gives
 * fewer.
 */
static long
allowed_cores(void)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        const int n = CPU_COUNT(&set);
        if (n > 0) return n;
    }
    return online_cores();
}

/**
 * Returns a communicator of the ranks of comm that share the caller's node.
 * Call it on all ranks of comm. The caller frees the communicator.
 */
static MPI_Comm
node_comm(
    MPI_Comm comm
) {
    MPI_Comm ncomm;
    mpichk(MPI_Comm_split_type(
        comm, MPI_COMM_TYPE_SHARED, 0, MPI_INFO_NULL, &ncomm
    ));
    return ncomm;
}

/** Waits for all ranks of comm, then returns the wall-clock time. */
static double
synced_wtime(
    MPI_Comm comm
) {
    mpichk(MPI_Barrier(comm));
    return MPI_Wtime();
}

/**
 * Binds the caller to its own core and returns the scope that holds the
 * binding. It returns NULL, and binds nothing, if there are more ranks than
 * cores.
 *
 * This must run right after MPI_Init, on an unbound launch. A rank that the
 * launcher binds to one core, and that widens its binding later, runs OpenMP
 * regions more slowly than a rank that starts unbound and binds itself. On a
 * 6-core aarch64 VM with GCC 14 libgomp, a tiny parallel region cost 60 to 90
 * microseconds after a one-core launch, against 1.6 microseconds after an
 * unbound launch. With 3000 barriers in each step, the leader loop took
 * 0.135 s after a core-bound launch and 0.046 s after an unbound launch.
 *
 * The cause appears to be in libgomp. It counts the CPUs of the process mask
 * once, when it loads (gomp_available_cpus). If it later runs more threads than
 * that, it treats the node as oversubscribed. A waiting thread then spins for
 * 100 iterations and sleeps in a futex, so each barrier costs a wake-up. No
 * environment variable changes the count. With OMP_WAIT_POLICY=active the
 * limit is 1000 spins, which is still short. GOMP_SPINCOUNT can lower the
 * limit but not raise it.
 *
 * The check compares the number of ranks of the node with the cores of the
 * node, also on several nodes. A scope from qv_mpi_scope() has one group for
 * each node, so qv_group_size() counts the ranks of the caller's node. Each
 * node binds its own ranks and skips the binding if it has more ranks than
 * cores.
 */
static qv_scope_t *
bind_own_core(
    qv_scope_t *base
) {
    int nsize = 1, node_cores = 1;
    qvchk(qv_group_size(base, &nsize));
    qvchk(qv_hw_count(base, QV_HW_CORE, &node_cores));
    if (nsize > node_cores) return NULL;
    qv_scope_t *own = NULL;
    qvchk(qv_split_at(base, QV_HW_CORE, QV_SPLIT_AUTO, &own));
    qvchk(qv_bind_push(own));
    return own;
}

/**
 * Returns the number of Phase 2 terms (or loads) that the kernel runs for the
 * primes in the list. It does not run the kernel. The call is outside the
 * timed intervals.
 */
static uint64_t
count_terms(
    const std::vector<uint64_t> &primes,
    const kernel_t &kernel
) {
    uint64_t n = 0;
    for (uint64_t p : primes) n += kernel.terms(p);
    return n;
}

/**
 * Fills the work and the phase times of a repetition. The ranks screened
 * primes in Phase 1. A rank evaluated the list *evaluated in Phase 2, or
 * nothing if evaluated is NULL. t0 to t3 are the bounds of the three phases.
 */
static void
finish_result(
    run_result *res,
    const std::vector<uint64_t> &primes,
    const std::vector<uint64_t> *evaluated,
    const kernel_t &kernel,
    double t0,
    double t1,
    double t2,
    double t3
) {
    res->nprimes = primes.size();
    if (evaluated) res->nterms = count_terms(*evaluated, kernel);
    res->t[T_PHASE1] = t1 - t0;
    res->t[T_REMAP] = t2 - t1;
    res->t[T_PHASE2] = t3 - t2;
}

/**
 * One repetition of the mpi-only mode (serial is true) or the hybrid mode
 * (serial is false). The hybrid mode evaluates with OpenMP threads in Phase 2.
 * The remap time is two back-to-back barriers, so it is about zero. The
 * closing barrier makes the Phase 2 time include the slowest rank. Every mode
 * closes the same way.
 */
static run_result
run_fixed(
    MPI_Comm comm,
    const options &opts,
    bool serial
) {
    int rank, size;
    mpichk(MPI_Comm_rank(comm, &rank));
    mpichk(MPI_Comm_size(comm, &size));
    run_result res = { 0.0, { }, 0, 0, 0 };

    const double t0 = synced_wtime(comm);
    const std::vector<uint64_t> primes = screen(rank, size, opts, &res.ncand);
    const double t1 = synced_wtime(comm);
    const double t2 = synced_wtime(comm);
    const double local = serial ?
        eval_serial(primes, kernel_of(opts), &res.t[T_EVAL]) :
        eval_omp(
            primes, kernel_of(opts), opts.threads, opts.loops, &res.t[T_EVAL]
        );
    mpichk(MPI_Allreduce(&local, &res.sum, 1, MPI_DOUBLE, MPI_SUM, comm));
    const double t3 = synced_wtime(comm);

    finish_result(&res, primes, &primes, kernel_of(opts), t0, t1, t2, t3);
    return res;
}

/**
 * Waits for all ranks of comm without taking a core. A plain MPI_Barrier
 * spins, and an idle rank that spins would take cycles from the leader's
 * threads, because the agglom mode pins nothing. The rank tests a
 * non-blocking barrier and sleeps between the tests. The sleep doubles from 2
 * to 50 microseconds. It starts short so a fast barrier is not late. It stops
 * at 50 microseconds so the barrier is not late by much when the leader
 * finishes.
 */
static void
wait_ibarrier(
    MPI_Comm comm
) {
    MPI_Request req;
    mpichk(MPI_Ibarrier(comm, &req));
    long ns = 2000;
    int done = 0;
    while (!done) {
        mpichk(MPI_Test(&req, &done, MPI_STATUS_IGNORE));
        if (done) break;
        struct timespec ts = { 0, ns };
        nanosleep(&ts, NULL);
        if (ns < 50000) ns *= 2;
    }
}

/**
 * One repetition of the agglom mode. The remap is a node split, a split into
 * groups of consecutive ranks, and a gather on each group leader. Both splits
 * run on every repetition. The leader count comes from the command line. The
 * leaders evaluate with threads that nothing pins. The other ranks wait in
 * wait_ibarrier() (or in MPI_Barrier() with --idle-wait spin), inside the
 * Phase 2 interval. The array slots T_SPLIT and T_GATHER time the two parts of
 * the remap. T_WAIT is the wait time of a rank that is not a leader. With
 * --adapt the ranks first test should_remap(). If it says no, every rank
 * evaluates its own survivors on one thread and none of the above happens.
 */
static run_result
run_agglom(
    MPI_Comm comm,
    const options &opts
) {
    int rank, size;
    mpichk(MPI_Comm_rank(comm, &rank));
    mpichk(MPI_Comm_size(comm, &size));
    run_result res = { 0.0, { }, 0, 0, 0 };

    // Default: share the allowed cores between the leaders.
    int threads = opts.threads > 0 ? opts.threads :
        static_cast<int>(allowed_cores() / opts.leaders_per_node);
    if (threads < 1) threads = 1;

    const double t0 = synced_wtime(comm);
    const std::vector<uint64_t> primes = screen(rank, size, opts, &res.ncand);
    const double t1 = synced_wtime(comm);

    const bool remap = !opts.adapt ||
        should_remap(comm, primes, opts.adapt_threshold);
    MPI_Comm ncomm = MPI_COMM_NULL, gcomm = MPI_COMM_NULL;
    int grank = 0;
    std::vector<uint64_t> gathered;
    if (remap) {
        double a0 = MPI_Wtime();
        ncomm = node_comm(comm);
        int nrank, nsize;
        mpichk(MPI_Comm_rank(ncomm, &nrank));
        mpichk(MPI_Comm_size(ncomm, &nsize));
        if (opts.leaders_per_node > nsize) {
            panic(
                "--leaders-per-node %d exceeds the %d ranks of a node",
                opts.leaders_per_node, nsize
            );
        }
        // Consecutive node ranks form a group. This knows nothing about NUMA
        // domains. It is the by-hand part that qv replaces.
        const int gsize = (nsize + opts.leaders_per_node - 1) /
                          opts.leaders_per_node;
        mpichk(MPI_Comm_split(ncomm, nrank / gsize, nrank, &gcomm));
        int gnsize;
        mpichk(MPI_Comm_rank(gcomm, &grank));
        mpichk(MPI_Comm_size(gcomm, &gnsize));
        res.t[T_SPLIT] = MPI_Wtime() - a0;

        a0 = MPI_Wtime();
        gathered = gather_primes(gcomm, grank, gnsize, primes);
        res.t[T_GATHER] = MPI_Wtime() - a0;
    }
    const double t2 = synced_wtime(comm);

    double local = 0.0;
    if (!remap) {
        local = eval_omp(
            primes, kernel_of(opts), 1, opts.loops, &res.t[T_EVAL]
        );
    }
    else {
        if (grank == 0) {
            local = eval_omp(
                gathered, kernel_of(opts), threads, opts.loops,
                &res.t[T_EVAL]
            );
        }
        const double w0 = MPI_Wtime();
        if (opts.idle_spin) mpichk(MPI_Barrier(gcomm));
        else wait_ibarrier(gcomm);
        if (grank != 0) res.t[T_WAIT] = MPI_Wtime() - w0;
    }
    mpichk(MPI_Allreduce(&local, &res.sum, 1, MPI_DOUBLE, MPI_SUM, comm));
    const double t3 = synced_wtime(comm);

    if (remap) {
        mpichk(MPI_Comm_free(&gcomm));
        mpichk(MPI_Comm_free(&ncomm));
    }
    // Count the terms of the list that this rank evaluated, if any.
    const std::vector<uint64_t> *evaluated =
        !remap ? &primes : (grank == 0 ? &gathered : NULL);
    finish_result(&res, primes, evaluated, kernel_of(opts), t0, t1, t2, t3);
    res.t[T_REMAPPED] = remap ? 1.0 : 0.0;
    return res;
}

/**
 * One repetition of the qv, qv-cached, and qv-cached-all modes. The remap
 * gathers the survivors on rank 0 of a group of the --granularity resource.
 * The qv mode creates the group in every repetition (qv_split_at and
 * qv_mpi_comm_dup) and frees it at the end. The qv-cached modes get a group
 * that main() made once, so their remap is the gather only. The qv-cached-all
 * mode also keeps the thread scopes of the leader. The remap time does not
 * include the rebind, which eval_qv() does inside the Phase 2 interval. The
 * other ranks wait in qv_barrier() (or in MPI_Barrier() with --idle-wait
 * spin), inside the Phase 2 interval too. T_WAIT is the wait time of a rank
 * that is not a leader. The first qv_barrier() on a new group sets up shared
 * memory. The qv mode pays for that in every repetition. With --adapt the
 * ranks first test should_remap(). If it says no, every rank evaluates its
 * own survivors on its own core, and the program calls no Quo Vadis function
 * in the repetition.
 */
static run_result
run_qv(
    qv_scope_t *base,
    MPI_Comm comm,
    const options &opts,
    remap_group *cached
) {
    int rank, size;
    mpichk(MPI_Comm_rank(comm, &rank));
    mpichk(MPI_Comm_size(comm, &size));
    run_result res = { 0.0, { }, 0, 0, 0 };

    const double t0 = synced_wtime(comm);
    const std::vector<uint64_t> primes = screen(rank, size, opts, &res.ncand);
    const double t1 = synced_wtime(comm);

    const bool remap = !opts.adapt ||
        should_remap(comm, primes, opts.adapt_threshold);
    remap_group fresh;
    remap_group *g = cached ? cached : &fresh;
    int rrank = 0;
    std::vector<uint64_t> gathered;
    if (remap) {
        if (!cached) {
            remap_group_create(base, opts, g, &res.t[T_SPLIT], &res.t[T_DUP]);
        }
        int rsize;
        mpichk(MPI_Comm_rank(g->comm, &rrank));
        mpichk(MPI_Comm_size(g->comm, &rsize));
        const double a0 = MPI_Wtime();
        gathered = gather_primes(g->comm, rrank, rsize, primes);
        res.t[T_GATHER] = MPI_Wtime() - a0;
    }
    const double t2 = synced_wtime(comm);

    double local = 0.0;
    if (!remap) {
        local = eval_serial(primes, kernel_of(opts), &res.t[T_EVAL]);
    }
    else {
        if (rrank == 0) {
            local = eval_qv(
                g, gathered, kernel_of(opts), opts.loops, opts.show_binding,
                res.t
            );
        }
        const double w0 = MPI_Wtime();
        if (opts.idle_spin) mpichk(MPI_Barrier(g->comm));
        // A node-level barrier that sleeps. The waiting ranks use no CPU.
        else qvchk(qv_barrier(g->scope));
        if (rrank != 0) res.t[T_WAIT] = MPI_Wtime() - w0;
    }
    mpichk(MPI_Allreduce(&local, &res.sum, 1, MPI_DOUBLE, MPI_SUM, comm));
    const double t3 = synced_wtime(comm);

    if (remap && !cached) remap_group_destroy(g);
    // Count the terms of the list that this rank evaluated, if any.
    const std::vector<uint64_t> *evaluated =
        !remap ? &primes : (rrank == 0 ? &gathered : NULL);
    finish_result(&res, primes, evaluated, kernel_of(opts), t0, t1, t2, t3);
    res.t[T_REMAPPED] = remap ? 1.0 : 0.0;
    return res;
}

/**
 * Measures the cost of the barriers that the idle ranks use. Each call
 * measures the mean of iters barriers in a tight loop, so the ranks arrive
 * together. It prints the largest mean over the ranks, in microseconds. The
 * first qv_barrier() on a new group is timed alone because it sets up shared
 * memory. Call it on all ranks. Pass NULL for base to skip the qv barriers.
 */
static void
probe_barriers(
    qv_scope_t *base,
    MPI_Comm comm,
    const options &opts
) {
    const int iters = 1000;
    double us[4] = { 0.0, 0.0, 0.0, 0.0 };

    synced_wtime(comm);
    double a0 = MPI_Wtime();
    for (int i = 0; i < iters; ++i) mpichk(MPI_Barrier(comm));
    us[0] = 1.0e6 * (MPI_Wtime() - a0) / iters;

    synced_wtime(comm);
    a0 = MPI_Wtime();
    for (int i = 0; i < iters; ++i) wait_ibarrier(comm);
    us[1] = 1.0e6 * (MPI_Wtime() - a0) / iters;

    if (base) {
        remap_group g;
        double ignored;
        remap_group_create(base, opts, &g, &ignored, &ignored);
        synced_wtime(comm);
        a0 = MPI_Wtime();
        qvchk(qv_barrier(g.scope));
        us[2] = 1.0e6 * (MPI_Wtime() - a0);
        synced_wtime(comm);
        a0 = MPI_Wtime();
        for (int i = 0; i < iters; ++i) qvchk(qv_barrier(g.scope));
        us[3] = 1.0e6 * (MPI_Wtime() - a0) / iters;
        remap_group_destroy(&g);
    }

    double mx[4];
    mpichk(MPI_Reduce(us, mx, 4, MPI_DOUBLE, MPI_MAX, 0, comm));
    int wrank;
    mpichk(MPI_Comm_rank(comm, &wrank));
    if (wrank == 0) {
        printf(
            "# probe (us per call, %d calls): MPI_Barrier=%.2f "
            "wait_ibarrier=%.2f qv_barrier_first=%.2f qv_barrier=%.2f\n",
            iters, mx[0], mx[1], mx[2], mx[3]
        );
    }
}

/**
 * Prints one '#' line with every timing of a repetition, as key=value pairs.
 * The sweep script ignores these lines, except for the "rep" lines. All values
 * come from one repetition. The line also holds the parameters of the step
 * (n, work1, work2, layout). The first three times are the phases. The
 * sub-times are the largest over the ranks, and they need not add up to the
 * phase times: the remap also holds the wait for the slowest rank, and Phase 2
 * also holds the wait of the idle ranks. The value of "remapped" is 1 if the
 * repetition gathered the survivors and 0 if not.
 */
static void
print_breakdown(
    const char *tag,
    int rep,
    const options &ro,
    const double *t
) {
    printf(
        "# %s %d %s n=%" PRIu64 " work1=%ld work2=%ld layout=%s",
        tag, rep, name_of(config_names, ro.config), ro.n, ro.work1, ro.work2,
        name_of(layout_names, ro.layout)
    );
    // A map visits its keys in order, so the slots print in enum order.
    for (const auto &[slot, name] : timing_names) {
        printf(
            slot == T_REMAPPED ? " %s=%.0f" : " %s=%.6f",
            name.c_str(), t[slot]
        );
    }
    printf(" total=%.6f\n", t[T_PHASE1] + t[T_REMAP] + t[T_PHASE2]);
}

/** Returns the number of nodes of comm. Call it on all ranks of comm. */
static int
count_nodes(
    MPI_Comm comm
) {
    MPI_Comm ncomm = node_comm(comm);
    int nrank;
    mpichk(MPI_Comm_rank(ncomm, &nrank));
    mpichk(MPI_Comm_free(&ncomm));
    // Rank 0 of each node counts the node.
    const int mine = nrank == 0 ? 1 : 0;
    int nodes = 0;
    mpichk(MPI_Allreduce(&mine, &nodes, 1, MPI_INT, MPI_SUM, comm));
    return nodes;
}

/**
 * Prints the work that the run did, and the rates. With a schedule, w holds
 * the totals over all repetitions. Without one, it holds one repetition. The
 * rates divide the work by the phase times of the result row. A rate "per core"
 * divides by the cores of all nodes. It assumes that all these cores work in
 * the phase, which is true for Phase 1 and for Phase 2 only if the leaders
 * widen to all cores. Else the per core rate of Phase 2 is a lower bound.
 */
static void
print_work(
    const work_t &w,
    bool total,
    bool memory,
    double t_phase1,
    double t_phase2,
    long cores
) {
    const char *unit = memory ? "loads" : "terms";
    printf(
        "# work (%s): candidates=%" PRIu64 " mr_tests=%" PRIu64
        " primes=%" PRIu64 " p2_%s=%" PRIu64 "\n",
        total ? "total" : "per repetition", w.ncand, w.nmr, w.nprimes,
        unit, w.nterms
    );
    // The rates are in millions per second.
    const double r1 = t_phase1 > 0.0 ? 1.0e-6 * w.nmr / t_phase1 : 0.0;
    const double r2 = t_phase2 > 0.0 ? 1.0e-6 * w.nterms / t_phase2 : 0.0;
    const double nc = cores > 0 ? static_cast<double>(cores) : 1.0;
    printf(
        "# rate: phase1 = %.2f Mtests/s (%.3f per core), "
        "phase2 = %.2f M%s/s (%.3f per core)\n",
        r1, r1 / nc, r2, unit, r2 / nc
    );
}

// The largest n that the serial sieve checks. The sieve keeps one bit for each
// odd number, so this limit uses about 17 MB on rank 0 and takes about 1 s.
static constexpr uint64_t SIEVE_MAX_N = 1ULL << 28;

/**
 * Returns true and sets *pi if n is a power of ten from 10 to 10^9. The values
 * are the known counts of the primes up to n.
 */
static bool
known_pi(
    uint64_t n,
    uint64_t *pi
) {
    static const uint64_t table[] = {
        4, 25, 168, 1229, 9592, 78498, 664579, 5761455, 50847534
    };
    uint64_t power = 10;
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (n == power) {
            *pi = table[i];
            return true;
        }
        power *= 10;
    }
    return false;
}

/**
 * Returns the number of primes up to n with a serial sieve of Eratosthenes
 * over the odd numbers. It needs 2 <= n <= SIEVE_MAX_N.
 */
static uint64_t
sieve_pi(
    uint64_t n
) {
    if (n < 3) return 1;
    // Bit i stands for the odd number 2 * i + 3.
    const uint64_t nodd = (n - 3) / 2 + 1;
    std::vector<bool> composite(static_cast<size_t>(nodd), false);
    for (uint64_t i = 0; ; ++i) {
        const uint64_t p = 2 * i + 3;
        if (p * p > n) break;
        if (composite[static_cast<size_t>(i)]) continue;
        for (uint64_t j = (p * p - 3) / 2; j < nodd; j += p) {
            composite[static_cast<size_t>(j)] = true;
        }
    }
    uint64_t count = 1;
    for (uint64_t i = 0; i < nodd; ++i) {
        if (!composite[static_cast<size_t>(i)]) ++count;
    }
    return count;
}

/**
 * Compares the number of primes of each repetition with the known number. The
 * pairs hold n and the primes found. Uses a table for powers of ten and a
 * serial sieve for other n up to SIEVE_MAX_N. Prints one '#' line for each
 * distinct n and returns false if any count is wrong. A larger n is skipped.
 */
static bool
print_checks(
    const std::vector<std::pair<uint64_t, uint64_t>> &found
) {
    bool ok = true;
    // The expected count of each n and where it comes from. A NULL source
    // means that n is above the sieve limit.
    std::map<uint64_t, std::pair<uint64_t, const char *>> expected;
    std::set<uint64_t> printed;
    for (const std::pair<uint64_t, uint64_t> &f : found) {
        const uint64_t n = f.first;
        if (!expected.count(n)) {
            uint64_t pi = 0;
            const char *how = NULL;
            if (known_pi(n, &pi)) how = "table";
            else if (n <= SIEVE_MAX_N) {
                pi = sieve_pi(n);
                how = "sieve";
            }
            expected[n] = std::make_pair(pi, how);
        }
        const std::pair<uint64_t, const char *> &e = expected[n];
        const bool first = printed.insert(n).second;
        if (!e.second) {
            if (first) {
                printf(
                    "# check: n=%" PRIu64 " primes=%" PRIu64
                    " skipped (n is above the sieve limit %" PRIu64 ")\n",
                    n, f.second, SIEVE_MAX_N
                );
            }
            continue;
        }
        const bool pass = f.second == e.first;
        if (!pass) ok = false;
        // Print a repetition that fails, and the first one that passes.
        if (!pass || first) {
            printf(
                "# check: n=%" PRIu64 " primes=%" PRIu64
                " expected=%" PRIu64 " (%s) %s\n",
                n, f.second, e.first, e.second, pass ? "PASS" : "FAIL"
            );
        }
    }
    return ok;
}

/** Prints the options. */
static void
usage(
    const char *prog
) {
    printf(
        "Usage: %s [options]\n"
        "  --n N             Upper bound of the integer range "
        "(default 1000000)\n"
        "  --work1 W         Phase 1 cost: Miller-Rabin passes per candidate\n"
        "                    (default 1)\n"
        "  --work2 W         Phase 2 cost multiplier (default 4)\n"
        "  --reps R          Timed repetitions (default 3)\n"
        "  --mode M          Configuration to run: mpi-only, hybrid, agglom,\n"
        "                    qv, qv-cached, qv-cached-all (default qv)\n"
        "  --threads T       OpenMP threads per rank for the hybrid mode\n"
        "                    (default: the OpenMP runtime default)\n"
        "  --leaders-per-node L  agglom mode: leaders per node (default 1)\n"
        "  --granularity G   qv MT-MP resource: machine, socket, numa\n"
        "                    (default numa)\n"
        "  --layout L        Candidate layout: strided (block-cyclic) or\n"
        "                    blocked (default strided)\n"
        "  --show-binding    Print each leader's binding before and after the\n"
        "                    Phase 2 rebind (qv modes)\n"
        "  --per-rep         Print the timings of every repetition\n"
        "  --probe           Measure the cost of the barriers that idle ranks\n"
        "                    use\n"
        "  --idle-wait W     How idle ranks wait in Phase 2 (agglom, qv\n"
        "                    modes): sleep (default) or spin\n"
        "  --schedule S      Change the work from one repetition to the next.\n"
        "                    S is a comma-separated list of steps. A step is\n"
        "                    n:work1:work2:layout, where an empty field uses\n"
        "                    the global option and layout is s or b. For\n"
        "                    example 2000000:3:1:s,2000000:1:16:b. The row\n"
        "                    then holds the sums over the repetitions.\n"
        "  --loops K         Run Phase 2 as K consecutive OpenMP loops, each\n"
        "                    with a barrier at the end (default 1)\n"
        "  --p2 K            Phase 2 kernel: compute (default) or memory.\n"
        "                    The memory kernel loads random words of a table\n"
        "                    and sums integers, so the result is exact.\n"
        "  --table-mb M      Table size of the memory kernel in MB, rounded\n"
        "                    down to a power of two (default 256). Every rank\n"
        "                    holds its own copy.\n"
        "  --mem-budget-mb B Stop if the copies on one node exceed B MB\n"
        "                    (default 6144)\n"
        "  --adapt           agglom and qv modes: gather only if the cost of\n"
        "                    the survivors is unbalanced\n"
        "  --adapt-threshold X  Largest cost over the mean cost that --adapt\n"
        "                    accepts without a gather (default 1.10)\n",
        prog
    );
}

/**
 * Prints the options and aborts all ranks with a failure status.
 */
static void
usage_exit(
    const char *prog
) {
    usage(prog);
    fflush(stdout);
    MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);
}

/** Splits s at every sep. A string without sep gives one piece. */
static std::vector<std::string>
split_string(
    const std::string &s,
    char sep
) {
    std::vector<std::string> pieces;
    size_t pos = 0;
    for (;;) {
        const size_t end = s.find(sep, pos);
        if (end == std::string::npos) {
            pieces.push_back(s.substr(pos));
            break;
        }
        pieces.push_back(s.substr(pos, end - pos));
        pos = end + 1;
    }
    return pieces;
}

/**
 * Reads a --schedule argument into steps. It exits on a malformed step.
 */
static void
parse_schedule(
    const char *prog,
    const char *arg,
    std::vector<step_t> *steps
) {
    for (const std::string &entry : split_string(arg, ',')) {
        const std::vector<std::string> f = split_string(entry, ':');
        if (f.size() > 4) {
            usage_exit(prog);
        }
        step_t st = { 0, 0, 0, -1 };
        if (f.size() > 0 && !f[0].empty()) {
            st.n = strtoull(f[0].c_str(), NULL, 10);
        }
        if (f.size() > 1 && !f[1].empty()) {
            st.work1 = strtol(f[1].c_str(), NULL, 10);
        }
        if (f.size() > 2 && !f[2].empty()) {
            st.work2 = strtol(f[2].c_str(), NULL, 10);
        }
        if (f.size() > 3 && !f[3].empty()) {
            if (f[3] == "s") st.layout = LAYOUT_STRIDED;
            else if (f[3] == "b") st.layout = LAYOUT_BLOCKED;
            else {
                usage_exit(prog);
            }
        }
        steps->push_back(st);
    }
}

/** Reads the command line into opts. It exits on an unknown option. */
static void
parse_args(
    int argc,
    char **argv,
    options *opts
) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--n") && i + 1 < argc) {
            opts->n = strtoull(argv[++i], NULL, 10);
        }
        else if (!strcmp(argv[i], "--work1") && i + 1 < argc) {
            opts->work1 = strtol(argv[++i], NULL, 10);
        }
        else if (!strcmp(argv[i], "--work2") && i + 1 < argc) {
            opts->work2 = strtol(argv[++i], NULL, 10);
        }
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) {
            opts->reps = static_cast<int>(strtol(argv[++i], NULL, 10));
        }
        else if (!strcmp(argv[i], "--mode") && i + 1 < argc) {
            if (!key_of(config_names, argv[++i], &opts->config)) {
                usage_exit(argv[0]);
            }
        }
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) {
            opts->threads = static_cast<int>(strtol(argv[++i], NULL, 10));
        }
        else if (!strcmp(argv[i], "--leaders-per-node") && i + 1 < argc) {
            opts->leaders_per_node =
                static_cast<int>(strtol(argv[++i], NULL, 10));
            if (opts->leaders_per_node < 1) opts->leaders_per_node = 1;
        }
        else if (!strcmp(argv[i], "--granularity") && i + 1 < argc) {
            if (!key_of(resource_names, argv[++i], &opts->resource)) {
                usage_exit(argv[0]);
            }
        }
        else if (!strcmp(argv[i], "--layout") && i + 1 < argc) {
            if (!key_of(layout_names, argv[++i], &opts->layout)) {
                usage_exit(argv[0]);
            }
        }
        else if (!strcmp(argv[i], "--show-binding")) {
            opts->show_binding = true;
        }
        else if (!strcmp(argv[i], "--per-rep")) {
            opts->per_rep = true;
        }
        else if (!strcmp(argv[i], "--probe")) {
            opts->probe = true;
        }
        else if (!strcmp(argv[i], "--schedule") && i + 1 < argc) {
            opts->schedule_text = argv[++i];
            opts->schedule.clear();
            parse_schedule(
                argv[0], opts->schedule_text.c_str(),
                &opts->schedule
            );
        }
        else if (!strcmp(argv[i], "--loops") && i + 1 < argc) {
            opts->loops = static_cast<int>(strtol(argv[++i], NULL, 10));
        }
        else if (!strcmp(argv[i], "--p2") && i + 1 < argc) {
            const char *k = argv[++i];
            if (!strcmp(k, "compute")) opts->p2_memory = false;
            else if (!strcmp(k, "memory")) opts->p2_memory = true;
            else {
                usage_exit(argv[0]);
            }
        }
        else if (!strcmp(argv[i], "--table-mb") && i + 1 < argc) {
            opts->table_mb = strtoull(argv[++i], NULL, 10);
        }
        else if (!strcmp(argv[i], "--mem-budget-mb") && i + 1 < argc) {
            opts->mem_budget_mb = strtoull(argv[++i], NULL, 10);
        }
        else if (!strcmp(argv[i], "--adapt")) {
            opts->adapt = true;
        }
        else if (!strcmp(argv[i], "--adapt-threshold") && i + 1 < argc) {
            opts->adapt_threshold = strtod(argv[++i], NULL);
            if (!(opts->adapt_threshold >= 1.0)) {
                usage_exit(argv[0]);
            }
        }
        else if (!strcmp(argv[i], "--idle-wait") && i + 1 < argc) {
            const char *w = argv[++i];
            if (!strcmp(w, "sleep")) opts->idle_spin = false;
            else if (!strcmp(w, "spin")) opts->idle_spin = true;
            else {
                usage_exit(argv[0]);
            }
        }
        else {
            usage_exit(argv[0]);
        }
    }
    opts->n = clamp_n(opts->n);
    if (opts->work1 < 1) opts->work1 = 1;
    if (opts->work2 < 1) opts->work2 = 1;
    if (opts->reps < 1) opts->reps = 1;
    if (opts->table_mb < 1) opts->table_mb = 1;
    if (opts->loops < 1) opts->loops = 1;
    if (opts->adapt && opts->config != CONFIG_AGGLOM &&
        !config_uses_qv(opts->config)) {
        usage_exit(argv[0]);
    }
}

/** Runs the selected mode for --reps repetitions and prints the result row. */
int
main(
    int argc,
    char **argv
) {
    MPI_Comm comm = MPI_COMM_WORLD;

    int provided;
    mpichk(MPI_Init_thread(&argc, &argv, MPI_THREAD_FUNNELED, &provided));
    if (provided < MPI_THREAD_FUNNELED) {
        panic("MPI does not provide MPI_THREAD_FUNNELED");
    }

    options opts;
    parse_args(argc, argv, &opts);

    // Connect and bind before anything else. See bind_own_core() for the
    // reason. parse_args() makes no MPI or OpenMP calls, so it can run first.
    qv_scope_t *base = NULL, *own = NULL;
    if (config_uses_qv(opts.config)) {
        qvchk(qv_mpi_scope(comm, QV_SCOPE_USER, QV_SCOPE_FLAG_NONE, &base));
        own = bind_own_core(base);
    }

    int wrank, wsize;
    mpichk(MPI_Comm_rank(comm, &wrank));
    mpichk(MPI_Comm_size(comm, &wsize));

    if (wrank == 0) {
        printf("# Coupled prime example (MPI+OpenMP)\n");
        printf(
            "#   configuration : %s\n",
            name_of(config_names, opts.config)
        );
        printf("#   MPI ranks     : %d\n", wsize);
        printf("#   cores / node  : %ld\n", online_cores());
        if (opts.config == CONFIG_AGGLOM) {
            printf("#   leaders / node: %d\n", opts.leaders_per_node);
        }
        if (opts.config == CONFIG_HYBRID) {
            printf(
                "#   OMP threads   : %d\n",
                opts.threads > 0 ? opts.threads : omp_get_max_threads()
            );
        }
        if (config_uses_qv(opts.config)) {
            const char *rname = name_of(resource_names, opts.resource);
            printf("#   granularity   : %s\n", rname);
            int nworkers = 1;
            qvchk(qv_hw_count(base, opts.resource, &nworkers));
            if (nworkers < 1) nworkers = 1;
            printf(
                "#   qv workers    : %d (= %s count, runtime)\n",
                nworkers, rname
            );
        }
        printf(
            "#   layout        : %s\n",
            name_of(layout_names, opts.layout)
        );
        printf("#   N             : %" PRIu64 "\n", opts.n);
        printf("#   work1         : %ld\n", opts.work1);
        printf("#   work2         : %ld\n", opts.work2);
        printf("#   reps          : %d\n", opts.reps);
        if (!opts.schedule.empty()) {
            printf(
                "#   schedule      : %s (%zu steps)\n",
                opts.schedule_text.c_str(), opts.schedule.size()
            );
        }
        printf(
            "#   phase 2       : %s\n",
            opts.p2_memory ? "memory" : "compute"
        );
        if (opts.adapt) {
            printf(
                "#   adapt         : gather if cost max/mean > %.3f\n",
                opts.adapt_threshold
            );
        }
        if (opts.config == CONFIG_AGGLOM || config_uses_qv(opts.config)) {
            // The name of the call that the idle ranks wait in.
            const char *idle_call = opts.idle_spin ? "MPI_Barrier" :
                (opts.config == CONFIG_AGGLOM ? "wait_ibarrier" :
                                                "qv_barrier");
            printf(
                "#   idle wait     : %s (%s)\n",
                opts.idle_spin ? "spin" : "sleep", idle_call
            );
        }
        printf("\n");
    }

    // The table of the memory kernel. Every rank holds its own copy and
    // touches all of it before the timed repetitions, so the first repetition
    // does not pay for the page faults. The copies on one node must fit in the
    // budget, which protects the machine.
    std::vector<uint64_t> table;
    if (opts.p2_memory) {
        MPI_Comm ncomm = node_comm(comm);
        int nsize;
        mpichk(MPI_Comm_size(ncomm, &nsize));
        mpichk(MPI_Comm_free(&ncomm));
        uint64_t words = 1;
        while (words * 2 <= opts.table_mb * (1ULL << 20) / sizeof(uint64_t)) {
            words *= 2;
        }
        const uint64_t mb = words * sizeof(uint64_t) >> 20;
        if (mb * static_cast<uint64_t>(nsize) > opts.mem_budget_mb) {
            panic(
                "%d copies of a %" PRIu64 " MB table exceed the budget of "
                "%" PRIu64 " MB (--mem-budget-mb)",
                nsize, mb, opts.mem_budget_mb
            );
        }
        table.resize(static_cast<size_t>(words));
        for (uint64_t i = 0; i < words; ++i) table[i] = mix64(i);
        opts.table = table.data();
        opts.table_mask = words - 1;
        if (wrank == 0) {
            printf(
                "#   table         : %" PRIu64 " MB per rank, %d ranks "
                "on the node\n",
                mb, nsize
            );
        }
    }

    // The qv-cached mode splits once, before the timed repetitions. Time the
    // one-time cost on its own, with the first qv_barrier() that sets up the
    // shared memory of the group.
    remap_group cache;
    if (opts.config == CONFIG_QV_CACHED ||
        opts.config == CONFIG_QV_CACHED_ALL) {
        double setup[4] = { 0.0, 0.0, 0.0, 0.0 };
        synced_wtime(comm);
        remap_group_create(base, opts, &cache, &setup[0], &setup[1]);
        const double b0 = MPI_Wtime();
        qvchk(qv_barrier(cache.scope));
        setup[2] = MPI_Wtime() - b0;
        // The leader makes its thread scopes now, outside the timed
        // repetitions. The other ranks have none.
        cache.cache_threads = opts.config == CONFIG_QV_CACHED_ALL;
        int crank;
        mpichk(MPI_Comm_rank(cache.comm, &crank));
        if (cache.cache_threads && crank == 0) {
            const double c0 = MPI_Wtime();
            remap_group_threads_create(&cache);
            setup[3] = MPI_Wtime() - c0;
        }
        double mx[4];
        mpichk(MPI_Reduce(setup, mx, 4, MPI_DOUBLE, MPI_MAX, 0, comm));
        if (wrank == 0) {
            printf(
                "# setup (once): split=%.6f dup=%.6f barrier_first=%.6f "
                "thsplit=%.6f\n",
                mx[0], mx[1], mx[2], mx[3]
            );
        }
    }

    // The minimum over the repetitions of each column on its own. The columns
    // need not come from one repetition. Total does.
    double best_p1 = 1.0e30, best_remap = 1.0e30;
    double best_p2 = 1.0e30, best_total = 1.0e30;
    double sum = 0.0;
    // With a schedule the repetitions differ. The row then holds the sums
    // over the repetitions, which is the time of the whole job.
    const bool dynamic = !opts.schedule.empty();
    double acc_p1 = 0.0, acc_remap = 0.0, acc_p2 = 0.0;
    // The breakdown of the repetition with the smallest total.
    double best_t[T_COUNT] = { };
    int best_rep = 0;
    // The work of the last repetition and of all repetitions (rank 0), and
    // the n and the primes found of each repetition, for the check.
    work_t work_last = { 0, 0, 0, 0 };
    work_t work_total = { 0, 0, 0, 0 };
    std::vector<std::pair<uint64_t, uint64_t>> found;

    for (int r = 0; r < opts.reps; ++r) {
        run_result res = { 0.0, { }, 0, 0, 0 };
        const options ro = step_options(opts, r);
        switch (opts.config) {
            case CONFIG_MPI_ONLY:
                res = run_fixed(comm, ro, true); break;
            case CONFIG_HYBRID:
                res = run_fixed(comm, ro, false); break;
            case CONFIG_AGGLOM:
                res = run_agglom(comm, ro); break;
            case CONFIG_QV:
                res = run_qv(base, comm, ro, NULL); break;
            case CONFIG_QV_CACHED:
            case CONFIG_QV_CACHED_ALL:
                res = run_qv(base, comm, ro, &cache); break;
            default:
                panic("unknown configuration");
        }

        // The slowest rank sets each time.
        double mx[T_COUNT];
        mpichk(MPI_Reduce(res.t, mx, T_COUNT, MPI_DOUBLE, MPI_MAX, 0, comm));
        // The work of all ranks adds up.
        const uint64_t mine[3] = { res.ncand, res.nprimes, res.nterms };
        uint64_t all[3] = { 0, 0, 0 };
        mpichk(MPI_Reduce(mine, all, 3, MPI_UINT64_T, MPI_SUM, 0, comm));
        if (wrank == 0) {
            work_last = { all[0], all[0] * static_cast<uint64_t>(ro.work1),
                          all[1], all[2] };
            work_total.ncand += work_last.ncand;
            work_total.nmr += work_last.nmr;
            work_total.nprimes += work_last.nprimes;
            work_total.nterms += work_last.nterms;
            found.push_back(std::make_pair(ro.n, all[1]));
            const double tot = mx[T_PHASE1] + mx[T_REMAP] + mx[T_PHASE2];
            best_p1 = std::min(best_p1, mx[T_PHASE1]);
            best_remap = std::min(best_remap, mx[T_REMAP]);
            best_p2 = std::min(best_p2, mx[T_PHASE2]);
            if (tot < best_total) {
                best_total = tot;
                best_rep = r;
                memcpy(best_t, mx, sizeof(best_t));
            }
            acc_p1 += mx[T_PHASE1];
            acc_remap += mx[T_REMAP];
            acc_p2 += mx[T_PHASE2];
            if (opts.per_rep) print_breakdown("rep", r, ro, mx);
        }
        if (dynamic) sum += res.sum;
        else sum = res.sum;
    }

    if (dynamic) {
        best_p1 = acc_p1;
        best_remap = acc_remap;
        best_p2 = acc_p2;
        best_total = acc_p1 + acc_remap + acc_p2;
    }

    const long cores = online_cores() * count_nodes(comm);
    int ok = 1;
    if (wrank == 0) {
        printf(
            "# %-10s %10s %10s %10s %10s   %s\n",
            "mode", "phase1(s)", "remap(s)", "phase2(s)",
            "total(s)", "result"
        );
        printf(
            "  %-10s %10.4f %10.4f %10.4f %10.4f   %.10e\n",
            name_of(config_names, opts.config), best_p1, best_remap,
            best_p2, best_total, sum
        );
        const double total = best_total > 0.0 ? best_total : 1.0;
        printf(
            "\n# phase balance: phase1 = %.1f%%, phase2 = %.1f%%"
            " of total\n",
            100.0 * best_p1 / total, 100.0 * best_p2 / total
        );
        print_work(
            dynamic ? work_total : work_last, dynamic, opts.p2_memory,
            best_p1, best_p2, cores
        );
        ok = print_checks(found) ? 1 : 0;
        if (!dynamic) {
            print_breakdown(
                "best-rep", best_rep, step_options(opts, best_rep), best_t
            );
        }
    }

    // All ranks return the status of the check of rank 0.
    mpichk(MPI_Bcast(&ok, 1, MPI_INT, 0, comm));

    if (opts.probe) probe_barriers(base, comm, opts);

    // Restore the launch binding, then free the scopes.
    if (cache.scope) remap_group_destroy(&cache);
    if (own) {
        qvchk(qv_bind_pop(own));
        qvchk(qv_free(own));
    }
    if (base) qvchk(qv_free(base));
    mpichk(MPI_Finalize());
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
