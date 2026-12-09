/* -*- Mode: C; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2020-2026 Triad National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file test-mpi-barrier.c
 *
 * Checks that qv_barrier does not let any rank leave before the last rank
 * enters. It runs on the job scope and on a subscope. Rounds with late ranks
 * catch a barrier that returns too early. Many back-to-back rounds catch a
 * barrier that mixes up one round with the next. All ranks must run on one
 * node because the check compares CLOCK_MONOTONIC values of different ranks.
 *
 * It also checks that ranks that wait in the first barrier of a new subscope
 * use little CPU time while one rank is late. The first barrier does the set-up,
 * and a set-up that polls in a blocking MPI call keeps the waiting ranks busy.
 *
 * With the option --fallback, the last rank cannot open a file during the first
 * barrier of the subscope. The shared-memory barrier cannot be set up then, so
 * all members of the subscope must use the MPI-only barrier and still leave
 * together. This test checks the result, not the mode that was used.
 */

#include "quo-vadis-mpi.h"
#include "common-test-utils.h"

#include <stdint.h>
#include <sys/resource.h>
#include <time.h>

static uint64_t
now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void
sleep_us(
    uint64_t us
) {
    struct timespec ts = {
        .tv_sec = (time_t)(us / 1000000ULL),
        .tv_nsec = (long)((us % 1000000ULL) * 1000ULL)
    };
    while (nanosleep(&ts, &ts) != 0) { }
}

/**
 * Sets the limit on open files to zero, so that the next open fails. Files
 * that are open stay usable. Saves the old limit.
 */
static void
limit_open_files(
    struct rlimit *saved
) {
    ctu_assert(getrlimit(RLIMIT_NOFILE, saved) == 0, "getrlimit failed");
    struct rlimit zero = *saved;
    zero.rlim_cur = 0;
    ctu_assert(setrlimit(RLIMIT_NOFILE, &zero) == 0, "setrlimit failed");
}

/**
 * Runs the first barrier of a scope. In fallback mode the last rank cannot
 * open files while it runs, so it cannot attach to the shared memory.
 */
static void
first_barrier(
    qv_scope_t *scope,
    int rank,
    int size,
    bool fallback
) {
    struct rlimit saved;
    const bool limited = fallback && (rank == size - 1);
    if (limited) limit_open_files(&saved);
    ctu_check(qv_barrier(scope));
    if (limited) {
        ctu_assert(setrlimit(RLIMIT_NOFILE, &saved) == 0, "reset failed");
    }
}

/** Returns the CPU time that the process has used, in nanoseconds. */
static uint64_t
cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/**
 * Runs the first barrier of a new scope while rank zero is late. The other
 * ranks must sleep while they wait. They may use at most a fifth of the wait as
 * CPU time. A rank that polls uses all of it.
 */
static void
check_first_barrier_cpu(
    qv_scope_t *base,
    int rank,
    int size
) {
    static const uint64_t late_us = 300000;
    qv_scope_t *sub = NULL;
    // One group that has every rank.
    ctu_check(qv_split(base, 1, 0, &sub));
    const uint64_t wall0 = now_ns();
    const uint64_t cpu0 = cpu_ns();
    if (rank == 0) sleep_us(late_us);
    ctu_check(qv_barrier(sub));
    const uint64_t wall = now_ns() - wall0;
    const uint64_t cpu = cpu_ns() - cpu0;
    if (rank != 0) {
        ctu_assert(
            wall >= late_us * 1000ULL,
            "rank %d left the first barrier before rank 0 entered", rank
        );
        ctu_assert(
            cpu * 5 <= wall,
            "rank %d of %d used %lu ms of CPU time in %lu ms of waiting",
            rank, size, (unsigned long)(cpu / 1000000ULL),
            (unsigned long)(wall / 1000000ULL)
        );
    }
    ctu_check(qv_free(sub));
}

/**
 * Runs rounds of barriers on the scope. The communicator has the same members.
 */
static void
check_rounds(
    qv_scope_t *scope,
    MPI_Comm comm,
    int nrounds,
    bool late_ranks,
    const char *what
) {
    int rank = 0, size = 0;
    ctu_mpi_check(MPI_Comm_rank(comm, &rank));
    ctu_mpi_check(MPI_Comm_size(comm, &size));

    for (int round = 0; round < nrounds; ++round) {
        // A different rank is late in each round. It is late by up to 1.5 ms.
        if (late_ranks) {
            sleep_us((uint64_t)(((round * 31 + rank * 17) % 4) * 500));
        }
        uint64_t enter = now_ns();
        ctu_check(qv_barrier(scope));
        uint64_t leave = now_ns();

        uint64_t last_enter = 0, first_leave = 0;
        ctu_mpi_check(
            MPI_Allreduce(&enter, &last_enter, 1, MPI_UINT64_T, MPI_MAX, comm)
        );
        ctu_mpi_check(
            MPI_Allreduce(&leave, &first_leave, 1, MPI_UINT64_T, MPI_MIN, comm)
        );
        ctu_assert(
            first_leave >= last_enter,
            "%s: round %d: a rank left %lu ns before the last rank entered",
            what, round, (unsigned long)(last_enter - first_leave)
        );
    }
}

int
main(
    int argc,
    char **argv
) {
    ctu_mpi_check(MPI_Init(&argc, &argv));

    int wrank = 0;
    int wsize = 0;
    ctu_mpi_check(MPI_Comm_rank(MPI_COMM_WORLD, &wrank));
    ctu_mpi_check(MPI_Comm_size(MPI_COMM_WORLD, &wsize));
    const bool fallback = (argc > 1 && strcmp(argv[1], "--fallback") == 0);
    // The MPI-only barrier is slow, so use fewer rounds with it.
    const int nlate = fallback ? 5 : 200;
    const int nfast = fallback ? 5 : 5000;

    qv_scope_t *base = NULL;
    ctu_check(
        qv_mpi_scope(MPI_COMM_WORLD, QV_SCOPE_JOB, QV_SCOPE_FLAG_NONE, &base)
    );
    MPI_Comm base_comm = MPI_COMM_NULL;
    ctu_check(qv_mpi_comm_dup(base, &base_comm));

    // The first barrier runs the one-time setup.
    // The runtime already set up the barrier of the job scope during start-up.
    ctu_check(qv_barrier(base));
    check_rounds(base, base_comm, nlate, true, "job scope, late ranks");
    check_rounds(base, base_comm, nfast, false, "job scope, back to back");

    // A subscope has other members, so it has its own barrier.
    qv_scope_t *sub = NULL;
    // Normally the ranks form two groups. In fallback mode all ranks share one
    // group, so the last rank is a member even if there are only two ranks.
    const int color = fallback ? 0 : (wrank % 2);
    ctu_check(qv_split(base, 2, color, &sub));
    MPI_Comm sub_comm = MPI_COMM_NULL;
    ctu_check(qv_mpi_comm_dup(sub, &sub_comm));
    first_barrier(sub, wrank, wsize, fallback);
    check_rounds(sub, sub_comm, nlate, true, "subscope, late ranks");
    check_rounds(sub, sub_comm, nfast, false, "subscope, back to back");

    // Waiting in the first barrier of a new scope must not use the CPU.
    if (!fallback && wsize > 1) check_first_barrier_cpu(base, wrank, wsize);

    // Interleave the two to check that the barriers do not share state.
    for (int i = 0; i < (fallback ? 3 : 500); ++i) {
        ctu_check(qv_barrier(sub));
        ctu_check(qv_barrier(base));
    }

    ctu_mpi_check(MPI_Comm_free(&sub_comm));
    ctu_mpi_check(MPI_Comm_free(&base_comm));
    ctu_check(qv_free(sub));
    ctu_check(qv_free(base));
    ctu_mpi_check(MPI_Finalize());
    return EXIT_SUCCESS;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
