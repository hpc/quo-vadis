/* -*- Mode: C++; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2026      Triad National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file test-discovery-timeout.cc
 *
 * Tests the daemon discovery timeout set by QV_DISCOVERY_TIMEOUT:
 * - The parser accepts integer seconds and rejects malformed values.
 * - Discovery gives up at its deadline, not later.
 * - A timeout of 0 makes one attempt.
 * - qvi_rmi_client::discover() returns QV_ERR_ENV for a malformed value.
 * - Threads that call discover() at the same time wait about one timeout
 *   in total, not one timeout each.
 *
 * The timing checks look for a daemon on a port that no test uses, so a
 * daemon that another test (or user) runs cannot change the result.
 */

#include "quo-vadis.h"
#include "qvi-utils.h"
#include "qvi-rmi.h"

#include "common-test-utils.h"

/** A port that no daemon uses. */
static const int g_unused_port = 55992;

static void
set_timeout_env(
    const char *value
) {
    if (value) {
        const int rc = setenv(QVI_ENV_DISCOVERY_TIMEOUT.c_str(), value, 1);
        ctu_assert(rc == 0, "setenv() failed");
    }
    else {
        const int rc = unsetenv(QVI_ENV_DISCOVERY_TIMEOUT.c_str());
        ctu_assert(rc == 0, "unsetenv() failed");
    }
}

static void
check_parse(
    const char *value,
    int expected_rc,
    int expected_ms
) {
    set_timeout_env(value);
    int timeout_ms = 12345;
    const int rc = qvi_discovery_timeout_from_env(timeout_ms);
    ctu_assert(
        rc == expected_rc, "parse of '%s' gave rc=%s",
        value ? value : "(unset)", qv_err_string(rc)
    );
    ctu_assert(
        timeout_ms == expected_ms, "parse of '%s' gave %d, expected %d",
        value ? value : "(unset)", timeout_ms, expected_ms
    );
    printf("# ✓ '%s' -> %s, %d ms\n",
        value ? value : "(unset)", qv_err_string(rc), timeout_ms
    );
}

static void
test_parser(void)
{
    printf("# Testing the QV_DISCOVERY_TIMEOUT parser\n");
    check_parse(nullptr, QV_SUCCESS, QVI_DISCOVERY_TIMEOUT_DEFAULT_S * 1000);
    check_parse("3", QV_SUCCESS, 3000);
    check_parse("0", QV_SUCCESS, -1);
    check_parse("-1", QV_SUCCESS, -1);
    // On failure, the output does not change.
    check_parse("abc", QV_ERR_ENV, 12345);
    check_parse("2s", QV_ERR_ENV, 12345);
    check_parse("2147484", QV_ERR_ENV, 12345);
}

/**
 * Returns the time that qvi_session_discover() takes to give up, in ms.
 */
static long long
time_failed_discovery(
    int timeout_ms
) {
    namespace sc = std::chrono;

    int portno = g_unused_port;
    const auto start = sc::steady_clock::now();
    const int rc = qvi_session_discover(timeout_ms, portno);
    const auto elapsed = sc::duration_cast<sc::milliseconds>(
        sc::steady_clock::now() - start
    ).count();
    ctu_assert(
        rc == QV_ERR_NOT_FOUND,
        "discovery on unused port %d should fail (rc=%s)",
        g_unused_port, qv_err_string(rc)
    );
    ctu_assert(
        portno == g_unused_port, "failed discovery changed the port to %d",
        portno
    );
    return static_cast<long long>(elapsed);
}

static void
test_deadline(void)
{
    printf("# Testing the discovery deadline\n");
    // One attempt: no sleep.
    const long long once = time_failed_discovery(0);
    ctu_assert(once < 500, "one attempt took %lld ms", once);
    printf("# ✓ timeout 0 gave up after %lld ms\n", once);
    // The back-off must stop at the deadline. Before the deadline fix, the
    // timeout only capped the delay between attempts, so a 2500 ms timeout
    // took about 4 s or more.
    const long long elapsed = time_failed_discovery(2500);
    ctu_assert(
        elapsed >= 2500 && elapsed < 3500,
        "timeout 2500 gave up after %lld ms", elapsed
    );
    printf("# ✓ timeout 2500 gave up after %lld ms\n", elapsed);
}

static void
test_discover_bad_env(void)
{
    printf("# Testing discover() with a malformed value\n");
    set_timeout_env("abc");
    int portno = QVI_PORT_UNSET;
    const int rc = qvi_rmi_client::discover(portno);
    ctu_assert(
        rc == QV_ERR_ENV, "discover() should return QV_ERR_ENV (rc=%s)",
        qv_err_string(rc)
    );
    printf("# ✓ discover() returned QV_ERR_ENV\n");
}

/**
 * Must run last: a successful discover() caches the port for the process.
 */
static void
test_discover_threads(void)
{
    namespace sc = std::chrono;

    printf("# Testing discover() from many threads\n");
    // Ask for a daemon on the unused port. If no daemon at all runs, every
    // thread fails. If some other daemon runs, the fallback finds it. Either
    // way, the threads must not wait one after another.
    const std::string ports = std::to_string(g_unused_port);
    int rc = setenv(QVI_ENV_PORT.c_str(), ports.c_str(), 1);
    ctu_assert(rc == 0, "setenv() failed");
    set_timeout_env("2");

    const int nthreads = 4;
    std::vector<std::thread> threads;
    const auto start = sc::steady_clock::now();
    for (int i = 0; i < nthreads; ++i) {
        threads.emplace_back([] {
            int portno = QVI_PORT_UNSET;
            // Success means that some other daemon runs.
            const int rc = qvi_rmi_client::discover(portno);
            ctu_assert(
                rc == QV_SUCCESS || rc == QV_ERR_NOT_FOUND,
                "discover() from a thread failed (rc=%s)", qv_err_string(rc)
            );
        });
    }
    for (auto &t : threads) t.join();
    const auto elapsed = sc::duration_cast<sc::milliseconds>(
        sc::steady_clock::now() - start
    ).count();
    // One 2 s wait plus margin. Waiting one after another takes about 8 s.
    ctu_assert(
        elapsed < 3500, "%d threads took %lld ms", nthreads,
        static_cast<long long>(elapsed)
    );
    printf("# ✓ %d threads finished after %lld ms\n", nthreads,
        static_cast<long long>(elapsed)
    );
    rc = unsetenv(QVI_ENV_PORT.c_str());
    ctu_assert(rc == 0, "unsetenv() failed");
}

int
main(void)
{
    test_parser();
    test_deadline();
    test_discover_bad_env();
    test_discover_threads();
    set_timeout_env(nullptr);
    printf("# Done\n");
    return EXIT_SUCCESS;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
