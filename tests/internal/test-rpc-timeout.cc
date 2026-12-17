/* -*- Mode: C++; c-basic-offset:4; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2026      Triad National Security, LLC
 *                         All rights reserved.
 *
 * This file is part of the quo-vadis project. See the LICENSE file at the
 * top-level directory of this distribution.
 */

/**
 * @file test-rpc-timeout.cc
 *
 * Tests the client RPC reply timeout set by QV_RPC_TIMEOUT:
 * - The parser accepts integer seconds and rejects malformed values.
 * - A client whose server never replies gives up after the timeout, fails
 *   later RPCs at once, and releases its resources without a hang.
 * - connect() returns QV_ERR_ENV for a malformed value.
 */

#include "quo-vadis.h"
#include "qvi-utils.h"
#include "qvi-rmi.h"

#include "common-test-utils.h"

#include <future>

/** The URL of the server that never replies. */
static const std::string g_url = "tcp://127.0.0.1:55993";

static void
set_timeout_env(
    const char *value
) {
    if (value) {
        const int rc = setenv(QVI_ENV_RPC_TIMEOUT.c_str(), value, 1);
        ctu_assert(rc == 0, "setenv() failed");
    }
    else {
        const int rc = unsetenv(QVI_ENV_RPC_TIMEOUT.c_str());
        ctu_assert(rc == 0, "unsetenv() failed");
    }
}

static void
check_parse_ok(
    const char *value,
    int expected_ms
) {
    set_timeout_env(value);
    int timeout_ms = 0;
    const int rc = qvi_rpc_timeout_from_env(timeout_ms);
    ctu_assert(
        rc == QV_SUCCESS, "parse of '%s' failed (rc=%s)",
        value ? value : "(unset)", qv_err_string(rc)
    );
    ctu_assert(
        timeout_ms == expected_ms, "parse of '%s' gave %d, expected %d",
        value ? value : "(unset)", timeout_ms, expected_ms
    );
    printf("# ✓ '%s' -> %d ms\n", value ? value : "(unset)", timeout_ms);
}

static void
check_parse_bad(
    const char *value
) {
    set_timeout_env(value);
    int timeout_ms = 12345;
    const int rc = qvi_rpc_timeout_from_env(timeout_ms);
    ctu_assert(
        rc == QV_ERR_ENV, "parse of '%s' should fail (rc=%s)",
        value, qv_err_string(rc)
    );
    ctu_assert(
        timeout_ms == 12345, "failed parse of '%s' changed the output", value
    );
    printf("# ✓ '%s' -> QV_ERR_ENV\n", value);
}

static void
test_parser(void)
{
    printf("# Testing the QV_RPC_TIMEOUT parser\n");
    check_parse_ok(nullptr, QVI_RPC_TIMEOUT_DEFAULT_S * 1000);
    check_parse_ok("1", 1000);
    check_parse_ok("5", 5000);
    check_parse_ok("0", -1);
    check_parse_ok("-1", -1);
    check_parse_ok("-100", -1);
    check_parse_ok("2147483", 2147483000);

    check_parse_bad("");
    check_parse_bad("abc");
    check_parse_bad("5s");
    check_parse_bad("1.5");
    check_parse_bad(" 5");
    check_parse_bad("5 ");
    check_parse_bad("+5");
    check_parse_bad("2147484");
    check_parse_bad("99999999999999999999");
    check_parse_bad("-99999999999999999999");
}

/**
 * Runs a server that receives one request and never replies. It signals bound
 * after it binds, then holds the request until done is set.
 */
static void
silent_server(
    std::promise<void> &bound,
    std::future<void> done
) {
    void *zctx = zmq_ctx_new();
    ctu_assert(zctx, "zmq_ctx_new() failed");
    void *zsock = zmq_socket(zctx, ZMQ_REP);
    ctu_assert(zsock, "zmq_socket() failed");
    // Discard the unanswered request when we close the socket.
    const int linger = 0;
    int zrc = zmq_setsockopt(zsock, ZMQ_LINGER, &linger, sizeof(linger));
    ctu_assert(zrc == 0, "zmq_setsockopt(ZMQ_LINGER) failed");
    // Do not wait forever if the client never sends a request.
    const int rcvtimeo = 30000;
    zrc = zmq_setsockopt(zsock, ZMQ_RCVTIMEO, &rcvtimeo, sizeof(rcvtimeo));
    ctu_assert(zrc == 0, "zmq_setsockopt(ZMQ_RCVTIMEO) failed");
    zrc = zmq_bind(zsock, g_url.c_str());
    ctu_assert(zrc == 0, "zmq_bind(%s) failed", g_url.c_str());
    bound.set_value();

    zmq_msg_t msg;
    zrc = zmq_msg_init(&msg);
    ctu_assert(zrc == 0, "zmq_msg_init() failed");
    zrc = zmq_msg_recv(&msg, zsock, 0);
    ctu_assert(zrc != -1, "the server did not get the client's request");
    zmq_msg_close(&msg);
    printf("# [server] Got a request. Not replying.\n");
    // Hold the request without a reply until the client side is done.
    done.wait();

    zrc = zmq_close(zsock);
    ctu_assert(zrc == 0, "zmq_close() failed");
    zrc = zmq_ctx_term(zctx);
    ctu_assert(zrc == 0, "zmq_ctx_term() failed");
}

static void
test_timeout(void)
{
    namespace sc = std::chrono;

    printf("# Testing a server that never replies\n");
    set_timeout_env("1");

    std::promise<void> bound;
    std::promise<void> done;
    std::thread server(silent_server, std::ref(bound), done.get_future());
    bound.get_future().wait();

    {
        qvi_rmi_client client;
        const auto start = sc::steady_clock::now();
        int rc = client.connect(QV_SCOPE_FLAG_NONE, g_url, 55993);
        const auto elapsed = sc::duration_cast<sc::milliseconds>(
            sc::steady_clock::now() - start
        ).count();
        ctu_assert(
            rc == QV_ERR_RPC, "connect() should time out (rc=%s)",
            qv_err_string(rc)
        );
        ctu_assert(
            elapsed >= 900 && elapsed < 10000,
            "connect() gave up after %lld ms, expected about 1000 ms",
            static_cast<long long>(elapsed)
        );
        printf("# ✓ connect() timed out after %lld ms\n",
            static_cast<long long>(elapsed)
        );
        // A later RPC must fail at once, without using the socket.
        int depth = 0;
        const auto start2 = sc::steady_clock::now();
        rc = client.get_obj_depth(QV_HW_CORE, depth);
        const auto elapsed2 = sc::duration_cast<sc::milliseconds>(
            sc::steady_clock::now() - start2
        ).count();
        ctu_assert(
            rc == QV_ERR_RPC, "RPC after a timeout should fail (rc=%s)",
            qv_err_string(rc)
        );
        ctu_assert(
            elapsed2 < 500, "RPC after a timeout took %lld ms",
            static_cast<long long>(elapsed2)
        );
        printf("# ✓ RPC after a timeout failed at once\n");
        // The destructor runs here. It must not hang on the queued request.
    }
    printf("# ✓ client released its resources\n");

    done.set_value();
    server.join();
}

static void
test_connect_bad_env(void)
{
    printf("# Testing connect() with a malformed value\n");
    set_timeout_env("abc");
    qvi_rmi_client client;
    const int rc = client.connect(QV_SCOPE_FLAG_NONE, g_url, 55993);
    ctu_assert(
        rc == QV_ERR_ENV, "connect() should return QV_ERR_ENV (rc=%s)",
        qv_err_string(rc)
    );
    printf("# ✓ connect() returned QV_ERR_ENV\n");
}

int
main(void)
{
    test_parser();
    test_timeout();
    test_connect_bad_env();
    set_timeout_env(nullptr);
    printf("# Done\n");
    return EXIT_SUCCESS;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
