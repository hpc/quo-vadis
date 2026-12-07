/* -*- Mode: C; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2020-2026 Triad National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file qvb-barrier.c
 *
 * Benchmark for qv_barrier on an MPI scope. It measures four things:
 *
 *   1. latency:      time per qv_barrier when all ranks arrive together.
 *   2. wake latency: time from the last rank's arrival until the last rank
 *                    leaves, when rank 0 arrives 1, 5 or 50 ms late.
 *   3. waiter noise: CPU time and context switches a waiting rank uses while
 *                    it waits 50 ms for rank 0.
 *   4. interference: slowdown of a fixed amount of compute on rank 0 when all
 *                    other ranks wait in qv_barrier on the same CPU.
 *
 * Every number is the median over QVB_ITERS trials (default 10) with the min
 * and max also shown. Only rank 0 prints. Run it from a Release build.
 * All ranks must run on the same node.
 *
 * Environment variables:
 *   QVB_ITERS          Number of trials (default 10).
 *   QVB_BARRIER_TESTS  Comma-separated list of the tests to run. The names are
 *                      latency, wake, setup, noise, and interference. The
 *                      default is all of them.
 *   QVB_BARRIER_WAKE_MS  Comma-separated delays in ms for the wake test
 *                      (default 1,5,50).
 */

#include "qvb.h"
#include "quo-vadis-mpi.h"

#include "mpi.h"

#include <errno.h>
#include <sched.h>
#include <sys/resource.h>

/** Target duration of one latency trial. */
#define QVB_BARRIER_LAT_TRIAL_NS (200ULL * 1000ULL * 1000ULL)
/** Bounds on the number of back-to-back qv_barrier calls in a latency trial. */
#define QVB_BARRIER_LAT_CALLS_MIN 5
#define QVB_BARRIER_LAT_CALLS_MAX 20000
/** Target duration of the fixed compute in the interference test. */
#define QVB_BARRIER_WORK_NS (100ULL * 1000ULL * 1000ULL)

typedef struct {
    double min;
    double med;
    double max;
} stats_t;

static int
cmp_double(
    const void *a,
    const void *b
) {
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return (x > y) - (x < y);
}

static stats_t
stats_of(
    double *v,
    long n
) {
    qsort(v, (size_t)n, sizeof(double), cmp_double);
    stats_t s = { .min = v[0], .med = v[n / 2], .max = v[n - 1] };
    return s;
}

static void
print_row(
    const char *name,
    stats_t s,
    const char *unit
) {
    printf(
        "%-44s %12.2f %12.2f %12.2f  %s\n",
        name, s.min, s.med, s.max, unit
    );
}

static void
sleep_ns(
    uint64_t ns
) {
    struct timespec ts = {
        .tv_sec = (time_t)(ns / 1000000000ULL),
        .tv_nsec = (long)(ns % 1000000000ULL)
    };
    // A signal ends the sleep early, so sleep again for the rest of the time.
    while (nanosleep(&ts, &ts) != 0) {
        ctu_assert(errno == EINTR, "nanosleep failed: %s", strerror(errno));
    }
}

static uint64_t
thread_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t
spin_work(
    uint64_t n
) {
    volatile uint64_t x = 0;
    for (uint64_t i = 0; i < n; ++i) {
        x = x + (i ^ (x >> 3));
    }
    return x;
}

/** All ranks arrive together. Reports the slowest rank's mean per call. */
static void
test_latency(
    qv_scope_t *scope,
    int rank,
    long trials
) {
    double *v = (double *)calloc((size_t)trials, sizeof(double));
    ctu_assert(v, "calloc failed");
    // The first calls may set up internal state, so keep them out of the
    // timing. Use them to choose how many calls fill one trial. Every rank
    // must use the same count, so share the slowest rank's estimate.
    ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
    const uint64_t f0 = qvb_now_ns();
    ctu_check(qv_barrier(scope));
    double first = (double)(qvb_now_ns() - f0) / 1000.0;
    double first_max = 0.0;
    ctu_mpi_check(
        MPI_Allreduce(
            &first, &first_max, 1, MPI_DOUBLE, MPI_MAX, MPI_COMM_WORLD
        )
    );
    const uint64_t p0 = qvb_now_ns();
    for (int i = 0; i < QVB_BARRIER_LAT_CALLS_MIN; ++i) {
        ctu_check(qv_barrier(scope));
    }
    uint64_t per = (qvb_now_ns() - p0) / QVB_BARRIER_LAT_CALLS_MIN + 1;
    uint64_t perall = 0;
    ctu_mpi_check(
        MPI_Allreduce(&per, &perall, 1, MPI_UINT64_T, MPI_MAX, MPI_COMM_WORLD)
    );
    uint64_t calls = QVB_BARRIER_LAT_TRIAL_NS / perall;
    if (calls < QVB_BARRIER_LAT_CALLS_MIN) calls = QVB_BARRIER_LAT_CALLS_MIN;
    if (calls > QVB_BARRIER_LAT_CALLS_MAX) calls = QVB_BARRIER_LAT_CALLS_MAX;
    for (long t = 0; t < trials; ++t) {
        ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
        const uint64_t t0 = qvb_now_ns();
        for (uint64_t i = 0; i < calls; ++i) {
            ctu_check(qv_barrier(scope));
        }
        const uint64_t t1 = qvb_now_ns();
        double mine = (double)(t1 - t0) / (double)calls / 1000.0;
        double worst = 0.0;
        ctu_mpi_check(
            MPI_Allreduce(&mine, &worst, 1, MPI_DOUBLE, MPI_MAX, MPI_COMM_WORLD)
        );
        v[t] = worst;
    }
    if (rank == 0) {
        const stats_t fs = { first_max, first_max, first_max };
        print_row("first call on a scope (includes setup)", fs, "us");
        print_row(
            "latency, all ranks arrive together",
            stats_of(v, trials), "us/call"
        );
    }
    free(v);
}

/** Rank 0 arrives late. Reports last arrival to last exit. */
static void
test_wake(
    qv_scope_t *scope,
    int rank,
    long trials,
    uint64_t delay_ms
) {
    double *v = (double *)calloc((size_t)trials, sizeof(double));
    ctu_assert(v, "calloc failed");
    for (long t = 0; t < trials; ++t) {
        ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
        if (rank == 0) sleep_ns(delay_ms * 1000000ULL);
        const uint64_t tin = (rank == 0) ? qvb_now_ns() : 0;
        ctu_check(qv_barrier(scope));
        const uint64_t tout = qvb_now_ns();
        // CLOCK_MONOTONIC is shared by all processes on one node.
        uint64_t t0 = 0, tlast = 0;
        ctu_mpi_check(
            MPI_Allreduce(&tin, &t0, 1, MPI_UINT64_T, MPI_MAX, MPI_COMM_WORLD)
        );
        ctu_mpi_check(
            MPI_Allreduce(
                &tout, &tlast, 1, MPI_UINT64_T, MPI_MAX, MPI_COMM_WORLD
            )
        );
        v[t] = (tlast > t0) ? (double)(tlast - t0) / 1000.0 : 0.0;
    }
    if (rank == 0) {
        char name[64];
        snprintf(name, sizeof(name), "wake latency, rank 0 late by %lu ms",
                 (unsigned long)delay_ms);
        print_row(name, stats_of(v, trials), "us");
    }
    free(v);
}

/** What a waiting rank costs the node while it waits 50 ms. */
static void
test_waiter_noise(
    qv_scope_t *scope,
    int rank,
    int size,
    long trials
) {
    double *cpu = (double *)calloc((size_t)trials, sizeof(double));
    double *vcs = (double *)calloc((size_t)trials, sizeof(double));
    double *ics = (double *)calloc((size_t)trials, sizeof(double));
    ctu_assert(cpu && vcs && ics, "calloc failed");
    const double nwait = (double)(size - 1);
    for (long t = 0; t < trials; ++t) {
        ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
        struct rusage r0, r1;
        double c0 = 0.0, c1 = 0.0;
        if (rank != 0) {
            getrusage(RUSAGE_THREAD, &r0);
            c0 = (double)thread_cpu_ns();
        }
        else {
            sleep_ns(50ULL * 1000000ULL);
        }
        ctu_check(qv_barrier(scope));
        double mine[3] = {0.0, 0.0, 0.0};
        if (rank != 0) {
            c1 = (double)thread_cpu_ns();
            getrusage(RUSAGE_THREAD, &r1);
            mine[0] = (c1 - c0) / 1000.0;
            mine[1] = (double)(r1.ru_nvcsw - r0.ru_nvcsw);
            mine[2] = (double)(r1.ru_nivcsw - r0.ru_nivcsw);
        }
        double sum[3] = {0.0, 0.0, 0.0};
        ctu_mpi_check(
            MPI_Allreduce(mine, sum, 3, MPI_DOUBLE, MPI_SUM, MPI_COMM_WORLD)
        );
        cpu[t] = sum[0] / nwait;
        vcs[t] = sum[1] / nwait;
        ics[t] = sum[2] / nwait;
    }
    if (rank == 0) {
        print_row(
            "waiter CPU time during 50 ms wait",
            stats_of(cpu, trials), "us/rank"
        );
        print_row(
            "waiter voluntary ctx switches (50 ms)",
            stats_of(vcs, trials), "count/rank"
        );
        print_row(
            "waiter involuntary ctx switches (50 ms)",
            stats_of(ics, trials), "count/rank"
        );
    }
    free(cpu);
    free(vcs);
    free(ics);
}

/** Cost of a fresh subscope: the split, then its first and second barrier. */
static void
test_setup(
    qv_scope_t *scope,
    int rank,
    long trials
) {
    double *sp = (double *)calloc((size_t)trials, sizeof(double));
    double *b1 = (double *)calloc((size_t)trials, sizeof(double));
    double *b2 = (double *)calloc((size_t)trials, sizeof(double));
    ctu_assert(sp && b1 && b2, "calloc failed");
    for (long t = 0; t < trials; ++t) {
        double mine[3], worst[3];
        ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
        uint64_t t0 = qvb_now_ns();
        qv_scope_t *sub = NULL;
        ctu_check(qv_split(scope, 2, rank % 2, &sub));
        uint64_t t1 = qvb_now_ns();
        ctu_check(qv_barrier(sub));
        uint64_t t2 = qvb_now_ns();
        ctu_check(qv_barrier(sub));
        uint64_t t3 = qvb_now_ns();
        mine[0] = (double)(t1 - t0) / 1000.0;
        mine[1] = (double)(t2 - t1) / 1000.0;
        mine[2] = (double)(t3 - t2) / 1000.0;
        ctu_mpi_check(
            MPI_Allreduce(mine, worst, 3, MPI_DOUBLE, MPI_MAX, MPI_COMM_WORLD)
        );
        sp[t] = worst[0];
        b1[t] = worst[1];
        b2[t] = worst[2];
        ctu_check(qv_free(sub));
    }
    if (rank == 0) {
        print_row("fresh subscope: qv_split", stats_of(sp, trials), "us");
        print_row(
            "fresh subscope: first qv_barrier", stats_of(b1, trials), "us"
        );
        print_row(
            "fresh subscope: second qv_barrier", stats_of(b2, trials), "us"
        );
    }
    free(sp);
    free(b1);
    free(b2);
}

/**
 * Rank 0 does fixed compute while the other ranks either wait in qv_barrier
 * (waiters) or sleep (base). All ranks share one CPU, so any CPU time a waiter
 * uses is taken from rank 0.
 */
static void
test_interference(
    qv_scope_t *scope,
    int rank,
    long trials
) {
    // Calibrate the compute length on rank 0 only.
    uint64_t nwork = 0;
    if (rank == 0) {
        // The first probe runs on a cold CPU, so use the fastest of a few.
        const uint64_t probe = 4000000ULL;
        uint64_t dt = UINT64_MAX;
        for (int i = 0; i < 4; ++i) {
            const uint64_t t0 = qvb_now_ns();
            spin_work(probe);
            const uint64_t d = qvb_now_ns() - t0;
            if (d < dt) dt = d;
        }
        nwork = (uint64_t)(
            (double)probe * (double)QVB_BARRIER_WORK_NS / (double)dt
        );
    }
    ctu_mpi_check(MPI_Bcast(&nwork, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD));

    // Put every rank on rank 0's CPU for this test.
    cpu_set_t saved;
    CPU_ZERO(&saved);
    ctu_assert(
        sched_getaffinity(0, sizeof(saved), &saved) == 0, "getaffinity failed"
    );
    int cpu = (rank == 0) ? sched_getcpu() : 0;
    ctu_mpi_check(MPI_Bcast(&cpu, 1, MPI_INT, 0, MPI_COMM_WORLD));
    ctu_assert(cpu >= 0, "sched_getcpu failed");
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    ctu_assert(
        sched_setaffinity(0, sizeof(one), &one) == 0, "setaffinity failed"
    );

    double *base = (double *)calloc((size_t)trials, sizeof(double));
    double *wait = (double *)calloc((size_t)trials, sizeof(double));
    ctu_assert(base && wait, "calloc failed");
    for (long t = 0; t < trials; ++t) {
        // Alternate which variant goes first to cancel slow drift.
        for (int k = 0; k < 2; ++k) {
            const bool waiters = ((k + t) % 2) == 0;
            ctu_mpi_check(MPI_Barrier(MPI_COMM_WORLD));
            double dt = 0.0;
            if (rank == 0) {
                // Let the other ranks reach their wait first.
                sleep_ns(5ULL * 1000000ULL);
                const uint64_t t0 = qvb_now_ns();
                spin_work(nwork);
                dt = (double)(qvb_now_ns() - t0) / 1e6;
            }
            else if (!waiters) {
                sleep_ns(QVB_BARRIER_WORK_NS * 3ULL);
            }
            ctu_check(qv_barrier(scope));
            if (rank == 0) {
                if (waiters) wait[t] = dt;
                else base[t] = dt;
            }
        }
    }
    ctu_assert(
        sched_setaffinity(0, sizeof(saved), &saved) == 0,
        "restore affinity failed"
    );
    if (rank == 0) {
        const stats_t sb = stats_of(base, trials);
        const stats_t sw = stats_of(wait, trials);
        print_row("rank 0 compute, other ranks sleeping", sb, "ms");
        print_row("rank 0 compute, other ranks in qv_barrier", sw, "ms");
        // The minimum is the least disturbed run, so it resists machine noise.
        printf(
            "%-44s %12s %12.2f %12s  %%\n",
            "interference (median slowdown)", "",
            (sw.med / sb.med - 1.0) * 100.0, ""
        );
        printf(
            "%-44s %12s %12.2f %12s  %%\n",
            "interference (min-based slowdown)", "",
            (sw.min / sb.min - 1.0) * 100.0, ""
        );
    }
    free(base);
    free(wait);
}

/** The names that QVB_BARRIER_TESTS accepts. */
static const char *const test_names[] = {
    "latency", "wake", "setup", "noise", "interference"
};

/** Returns the length of the first item of a comma-separated list. */
static size_t
item_len(
    const char *list
) {
    const char *end = strchr(list, ',');
    return end ? (size_t)(end - list) : strlen(list);
}

/** Returns true if the comma-separated list has the item. */
static bool
list_has(
    const char *list,
    const char *item
) {
    const size_t n = strlen(item);
    for (const char *p = list; *p != '\0'; ) {
        const size_t len = item_len(p);
        if (len == n && strncmp(p, item, n) == 0) return true;
        p += len;
        if (*p == ',') ++p;
    }
    return false;
}

/** Stops with a message if the list has an item that is not a test name. */
static void
check_test_list(
    const char *list
) {
    for (const char *p = list; *p != '\0'; ) {
        const size_t len = item_len(p);
        bool known = false;
        const size_t ntests = sizeof(test_names) / sizeof(test_names[0]);
        for (size_t i = 0; i < ntests; ++i) {
            known = known || (len == strlen(test_names[i]) &&
                              strncmp(p, test_names[i], len) == 0);
        }
        ctu_assert(
            known, "Unknown test '%.*s' in QVB_BARRIER_TESTS. Use: "
            "latency, wake, setup, noise, interference.", (int)len, p
        );
        p += len;
        if (*p == ',') ++p;
    }
}

int
main(
    int argc,
    char **argv
) {
    ctu_mpi_check(MPI_Init(&argc, &argv));
    int rank = 0, size = 1;
    ctu_mpi_check(MPI_Comm_rank(MPI_COMM_WORLD, &rank));
    ctu_mpi_check(MPI_Comm_size(MPI_COMM_WORLD, &size));

    qv_scope_t *scope = NULL;
    ctu_check(
        qv_mpi_scope(
            MPI_COMM_WORLD, QV_SCOPE_USER, QV_SCOPE_FLAG_NONE, &scope
        )
    );
    const long trials = qvb_iters();

    if (rank == 0) {
        printf("qvb-barrier: ranks=%d trials=%ld\n", size, trials);
        printf(
            "%-44s %12s %12s %12s  %s\n",
            "metric", "min", "median", "max", "unit"
        );
    }

    // QVB_BARRIER_TESTS="latency,wake,setup,noise,interference" selects tests.
    const char *sel = getenv("QVB_BARRIER_TESTS");
    const bool all = (sel == NULL);
    if (!all) check_test_list(sel);
    if (all || list_has(sel, "latency")) test_latency(scope, rank, trials);
    if (size > 1) {
        if (all || list_has(sel, "wake")) {
            // QVB_BARRIER_WAKE_MS="1,5,50" sets the arrival delays of rank 0.
            const char *wl = getenv("QVB_BARRIER_WAKE_MS");
            char delays[128];
            snprintf(delays, sizeof(delays), "%s", wl ? wl : "1,5,50");
            for (char *sp = NULL, *tok = strtok_r(delays, ",", &sp); tok;
                 tok = strtok_r(NULL, ",", &sp)) {
                char *end = NULL;
                const unsigned long ms = strtoul(tok, &end, 10);
                ctu_assert(
                    end != tok && *end == '\0',
                    "Bad delay '%s' in QVB_BARRIER_WAKE_MS", tok
                );
                test_wake(scope, rank, trials, ms);
            }
        }
        if (all || list_has(sel, "setup")) test_setup(scope, rank, trials);
        if (all || list_has(sel, "noise")) {
            test_waiter_noise(scope, rank, size, trials);
        }
        if (all || list_has(sel, "interference")) {
            test_interference(scope, rank, trials);
        }
    }
    else if (rank == 0) {
        printf("(one rank: other tests skipped)\n");
    }

    ctu_check(qv_free(scope));
    ctu_mpi_check(MPI_Finalize());
    return EXIT_SUCCESS;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
