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
 * @file qvi-common.h
 */

#ifndef QVI_COMMON_H
#define QVI_COMMON_H

// IWYU pragma: begin_keep
#include "quo-vadis/config.h"
#include "qvi-macros.h"
#include "quo-vadis.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <getopt.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __cplusplus
#include "qvi-log.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <condition_variable>
#include <new>
#include <numeric>
#include <queue>
#include <random>
#include <ranges>
#include <regex>
#include <set>
#include <stack>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cereal/access.hpp"
#endif
// IWYU pragma: end_keep

// Internal type aliases.
using byte_t = uint8_t;
using cstr_t = char const *;
using uint_t = unsigned int;

// Constants
/** Unset port number constant. */
const int QVI_PORT_UNSET = -1;
/** Name of the Quo Vadis daemon. */
static const std::string QVI_DAEMON_NAME = "quo-vadisd";
/** Port environment variable name. */
static const std::string QVI_ENV_PORT = "QV_PORT";
/** Temporary directory environment variable name. */
static const std::string QVI_ENV_TMPDIR = "QV_TMPDIR";
/** Verbose exceptions environment variable name. */
static const std::string QVI_ENV_VEXCEPT = "QV_VEXCEPT";
/** Verbose mapping environment variable name. */
static const std::string QVI_ENV_VMAP = "QV_VMAP";
/** RPC reply timeout (in seconds) environment variable name. */
static const std::string QVI_ENV_RPC_TIMEOUT = "QV_RPC_TIMEOUT";
/** Default RPC reply timeout in seconds. */
const int QVI_RPC_TIMEOUT_DEFAULT_S = 20;
/** Daemon discovery timeout (in seconds) environment variable name. */
static const std::string QVI_ENV_DISCOVERY_TIMEOUT = "QV_DISCOVERY_TIMEOUT";
/** Default daemon discovery timeout in seconds. */
const int QVI_DISCOVERY_TIMEOUT_DEFAULT_S = 5;

/**
 * Quo Vadis runtime error.
 */
struct qvi_rterror : public std::runtime_error {
private:
    int m_rc = QV_ERR;

public:
    qvi_rterror(void) = delete;

    qvi_rterror(
        const std::string& message,
        int rc
    ) : std::runtime_error(message)
      , m_rc(rc) { }

    int
    rc(void) const
    {
        return m_rc;
    }
};

#endif

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
