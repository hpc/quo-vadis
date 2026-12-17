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
 * @file qvi-utils.cc
 */

#include "qvi-utils.h"

/** Maps return codes to their respective descriptions. */
static const std::map<uint_t, std::string> qvi_rc2str = {
    {QV_SUCCESS, "Success"},
    {QV_SUCCESS_SHUTDOWN, "Success, shut down"},
    {QV_ERR, "Unspecified error"},
    {QV_ERR_ENV, "Environment error"},
    {QV_ERR_INTERNAL, "Internal error"},
    {QV_ERR_FILE_IO, "File I/O error"},
    {QV_ERR_SYS, "System error"},
    {QV_ERR_OOR, "Out of resources"},
    {QV_ERR_INVLD_ARG, "Invalid argument"},
    {QV_ERR_HWLOC, "Hardware locality error"},
    {QV_ERR_MPI, "MPI error"},
    {QV_ERR_RPC, "Remote procedure call error"},
    {QV_ERR_NOT_SUPPORTED, "Operation not supported"},
    {QV_ERR_NOT_FOUND, "Not found"},
    {QV_ERR_SPLIT, "Split error"},
    {QV_ERR_UNAVAILABLE, "Resources unavailable"}
};

const char *
qv_err_string(int ec)
{
    const auto got = qvi_rc2str.find(ec);
    // Not found.
    if (got == qvi_rc2str.end()) {
        static const cstr_t bad = "";
        return bad;
    }
    return got->second.c_str();
}

bool
qvi_envset(
    const std::string &varname
) noexcept {
    return (getenv(varname.c_str()) != nullptr);
}

double
qvi_time(void)
{
    using namespace std::chrono;

    const auto n = steady_clock::now();
    const auto m = time_point_cast<microseconds>(n).time_since_epoch().count();
    return static_cast<double>(m) / 1e6;
}

bool
qvi_access(
    const std::string &path,
    int mode,
    int *errc
) {
    *errc = 0;
    if (access(path.c_str(), mode) == -1) {
        *errc = errno;
        return false;
    }
    return true;
}

int
qvi_stoi(
    const std::string &str,
    int base
) {
    try {
        return std::stoi(str, nullptr, base);
    }
    catch (const std::invalid_argument &e) { }
    catch (const std::out_of_range &e) { }
    throw qvi_runtime_error(QV_ERR_INVLD_ARG);
}

std::vector<std::string>
qvi_split_string(
    const std::string &str,
    const std::string &delimiter
) {
    std::vector<std::string> tokens;
    size_t start = 0;
    size_t end = str.find(delimiter);

    while (end != std::string::npos) {
        tokens.push_back(str.substr(start, end - start));
        start = end + delimiter.length();
        end = str.find(delimiter, start);
    }
    // Add the last token.
    tokens.push_back(str.substr(start));

    return tokens;
}

std::string
qvi_spadtolen(
    const std::string &text,
    const std::string &padding,
    size_t maxlen
) {
    // If no padding provided or text already meets/exceeds
    // max length, return the (possibly truncated) text.
    if (text.size() >= maxlen || padding.empty()) {
        return std::string{text.substr(0, maxlen)};
    }

    std::string result{text};
    result.reserve(maxlen);
    // Fill the remaining space by cycling through the padding string.
    std::size_t pad_idx = 0;
    while (result.size() < maxlen) {
        result.push_back(padding[pad_idx]);
        pad_idx = (pad_idx + 1) % padding.size();
    }
    return result;
}

std::string
qvi_swrap(
    const std::string &text,
    size_t max_line_len
) {
    if (max_line_len == 0) return std::string{text};

    std::string result;
    std::string curline;

    std::istringstream istream{std::string{text}};
    std::string word;

    while (istream >> word) {
        // Handle words longer than the max
        // line length by hard-splitting them.
        while (word.size() > max_line_len) {
            if (!curline.empty()) {
                result += curline + '\n';
                curline.clear();
            }
            result += word.substr(0, max_line_len) + '\n';
            word = word.substr(max_line_len);
        }

        if (curline.empty()) {
            curline = word;
        }
        else if (curline.size() + 1 + word.size() <= max_line_len) {
            curline += ' ' + word;   // fits on current line
        }
        else {
            result += curline + '\n'; // start a new line
            curline = word;
        }
    }
    if (!curline.empty()) result += curline;

    return result;
}

std::string
qvi_sbanner(
    const std::string &text,
    size_t maxlen
) {
    const auto line = qvi_spadtolen("", "#", maxlen);
    const auto bantop = "\n" + line + "\n";
    const auto banbot = "\n" + line + "\n";

    return bantop + qvi_swrap(text, maxlen) + banbot;
}

static int
rmall_cb(
    const char *path,
    const struct stat *,
    int,
    struct FTW *
) {
    errno = 0;
    const int rc = remove(path);
    if (qvi_unlikely(rc != 0)) {
        const int eno = errno;
        qvi_log_error(
            "remove({}) failed with errno={} ({})",
            path, eno, strerror(eno)
        );
    }
    return rc;
}

int
qvi_rmall(
    const std::string &path
) {
    const int rc = nftw(path.c_str(), rmall_cb, 64, FTW_DEPTH | FTW_PHYS);
    if (qvi_unlikely(rc != 0)) return QV_ERR_FILE_IO;
    return QV_SUCCESS;
}

std::string
qvi_tmpdir(void)
{
    cstr_t qvenv = getenv(QVI_ENV_TMPDIR.c_str());
    if (qvenv) return std::string(qvenv);

    qvenv = getenv("TMPDIR");
    if (qvenv) return std::string(qvenv);

    return std::string("/tmp");
}

int
qvi_file_size(
    const std::string &path,
    size_t *size
) {
    struct stat st;
    const int rc = stat(path.c_str(), &st);
    if (qvi_unlikely(rc == -1)) return QV_ERR_FILE_IO;
    *size = st.st_size;
    return QV_SUCCESS;
}

int
qvi_port_from_env(void)
{
    const cstr_t ports = getenv(QVI_ENV_PORT.c_str());
    if (!ports) {
        return QVI_PORT_UNSET;
    }
    return qvi_stoi(std::string(ports));
}

/**
 * Gets a timeout in milliseconds from an environment variable that holds an
 * integer number of seconds. See qvi_rpc_timeout_from_env() for the rules.
 */
static int
timeout_from_env(
    const std::string &varname,
    int default_s,
    int &timeout_ms
) {
    const cstr_t tos = getenv(varname.c_str());
    if (!tos) {
        timeout_ms = default_s * 1000;
        return QV_SUCCESS;
    }
    // Parse strictly: the whole string must be a base-10 integer. Unlike
    // std::stoi, std::from_chars rejects leading whitespace and a leading '+',
    // and we reject trailing characters such as "5s" or "1.5".
    const cstr_t end = tos + strlen(tos);
    long long secs = 0;
    const auto [ptr, ec] = std::from_chars(tos, end, secs);
    if (qvi_unlikely(ec != std::errc() || ptr != end || ptr == tos)) {
        return QV_ERR_ENV;
    }
    if (secs <= 0) {
        timeout_ms = -1;
        return QV_SUCCESS;
    }
    // ZMQ takes the timeout as an int number of milliseconds. Check the bound
    // before the multiplication so that it cannot overflow.
    if (qvi_unlikely(secs > INT_MAX / 1000)) {
        return QV_ERR_ENV;
    }
    timeout_ms = static_cast<int>(secs) * 1000;
    return QV_SUCCESS;
}

int
qvi_rpc_timeout_from_env(
    int &timeout_ms
) {
    return timeout_from_env(
        QVI_ENV_RPC_TIMEOUT, QVI_RPC_TIMEOUT_DEFAULT_S, timeout_ms
    );
}

int
qvi_discovery_timeout_from_env(
    int &timeout_ms
) {
    return timeout_from_env(
        QVI_ENV_DISCOVERY_TIMEOUT, QVI_DISCOVERY_TIMEOUT_DEFAULT_S, timeout_ms
    );
}

uint64_t
qvi_cantor_pairing(
    uint_t a,
    uint_t b
) {
    const uint64_t sum = static_cast<uint64_t>(a + b);
    return (sum * (sum + 1)) / 2 + b;
}

/**
 * Attempts discovery until success or until timeout_ms expires. A timeout_ms
 * of 0 makes one attempt. A timeout_ms < 0 retries until success.
 */
static int
discover_with_backoff(
    std::function<int(int &)> discover_fn,
    int &portno,
    int timeout_ms
) {
    namespace sc = std::chrono;
    // The delay between attempts doubles up to this cap. The cap lets a long
    // wait find a daemon soon after it starts.
    static constexpr sc::milliseconds max_delay(1000);

    const bool forever = (timeout_ms < 0);
    const auto deadline = sc::steady_clock::now() +
                          sc::milliseconds(forever ? 0 : timeout_ms);
    // Initial delay.
    sc::milliseconds cur_delay(1);
    // Jitter random number generator.
    std::mt19937 jitter_rng(std::random_device{}());

    while (true) {
        const int rc = discover_fn(portno);
        if (rc == QV_SUCCESS) return rc;
        // Calculate jitter: e.g., 0% to 50% of current_delay.
        std::uniform_int_distribution<int> jdist(0, cur_delay.count() / 2);
        sc::milliseconds delay = cur_delay + sc::milliseconds(jdist(jitter_rng));
        if (!forever) {
            const auto now = sc::steady_clock::now();
            if (now >= deadline) return rc;
            // Do not sleep past the deadline. The loop makes one last attempt
            // at the deadline.
            delay = std::min(
                delay, sc::ceil<sc::milliseconds>(deadline - now)
            );
        }
        std::this_thread::sleep_for(delay);
        // Double the delay for the next attempt, up to max_delay.
        cur_delay = std::min(cur_delay * 2, max_delay);
    }
}

static int
get_portno_from_pid_cmdline(
    pid_t pid
) {
    std::vector<std::string> argv;
    int rc = qvi_pid_cmdline(pid, argv);
    if (qvi_unlikely(rc != QV_SUCCESS)) return QVI_PORT_UNSET;

    const size_t len = argv.size();
    for (size_t i = 0; i < len; ++i) {
        // This must match the command line
        // argument structure set by quo-vadisd.
        if (argv[i].find("--port=") == 0) {
            const auto kv = qvi_split_string(argv[i], "=");
            if (qvi_unlikely(kv.size() != 2)) {
                throw qvi_runtime_error(QV_ERR_INTERNAL);
            }
            return qvi_stoi(kv.at(1));
        }
        if (argv[i] == "--port") {
            if (qvi_unlikely(i + 1 >= len)) return QVI_PORT_UNSET;
            return qvi_stoi(argv.at(i + 1));
        }
    }
    return QVI_PORT_UNSET;
}

static int
get_portno_from_pid_environ(
    pid_t pid
) {
    const std::string delim = "=";
    std::vector<std::string> envs;
    int rc = qvi_pid_environ(pid, envs);
    if (qvi_unlikely(rc != QV_SUCCESS)) return QVI_PORT_UNSET;

    const size_t len = envs.size();
    for (size_t i = 0; i < len; ++i) {
        if (envs[i].find(QVI_ENV_PORT + delim) == 0) {
            const auto kv = qvi_split_string(envs[i], delim);
            if (qvi_unlikely(kv.size() != 2)) {
                throw qvi_runtime_error(QV_ERR_INTERNAL);
            }
            return qvi_stoi(kv.at(1));
        }
    }
    return QVI_PORT_UNSET;
}

static int
discover_impl(
    int &target_port
) {
    std::vector<pid_t> pids;
    int rc = qvi_running(QVI_DAEMON_NAME, pids);
    if (qvi_unlikely(rc != QV_SUCCESS)) return rc;

    for (const auto &pid : pids) {
        int port = get_portno_from_pid_cmdline(pid);
        if (port == QVI_PORT_UNSET) {
            port = get_portno_from_pid_environ(pid);
            if (port == QVI_PORT_UNSET) continue;
        }
        // The caller doesn't care which port to use.
        if (target_port == QVI_PORT_UNSET) {
            target_port = port;
            return QV_SUCCESS;
        }
        // Found a daemon that is using the requested port.
        else if (target_port == port) return QV_SUCCESS;
    }
    return QV_ERR_NOT_FOUND;
}

int
qvi_session_discover(
    int timeout_ms,
    int &portno
) {
    // Account for potential delays in publishing session
    // information between server startup and client discovery.
    return discover_with_backoff(discover_impl, portno, timeout_ms);
}

int
qvi_start_quo_vadisd(
    int portno
) {
    const auto dname = QVI_DAEMON_NAME;
    const pid_t pid = fork();
    // Fork failed.
    if (qvi_unlikely(pid == -1)) {
        qvi_log_error(
            qvi_sbanner(
                "fork() failed while starting " + dname, qvi_maxolen
            )
        );
        return QV_ERR_SYS;
    }
    // Child
    else if (pid == 0) {
        std::vector<std::string> argss = {
            dname,
            "--port",
            std::to_string(portno)
        };

        std::vector<char *> argv;
        for (const auto &arg : argss) {
            argv.push_back(const_cast<char *>(arg.c_str()));
        }
        argv.push_back(nullptr);
        // Exec the daemon.
        execvp(argv[0], argv.data());
        // If we get here, then the command failed.
        qvi_log_error(
            qvi_sbanner(
                "Could not start " + dname + ". For automatic startup, ensure "
                "the path to " + dname + " is in your PATH and try again. For "
                "manual startup, ensure " + dname + " is running across all "
                "the servers in your job.", qvi_maxolen
            )
        );
        _exit(EXIT_FAILURE);
    }
    return QV_SUCCESS;
}

static inline bool
is_numeric(
    const std::string &str
) {
    return !str.empty() && std::all_of(str.begin(), str.end(), ::isdigit);
}

static inline bool
is_pid_directory(
    const std::filesystem::path &p
) {
    return is_numeric(p.filename().string());
}

int
qvi_running(
    const std::string &name,
    std::vector<pid_t> &pids
) {
    namespace fs = std::filesystem;
    int rc = QV_SUCCESS;

    try {
        for (const auto &entry : fs::directory_iterator("/proc")) {
            if (!entry.is_directory()) continue;
            if (!is_pid_directory(entry.path())) continue;
            fs::path comm_path = entry.path() / "comm";
            if (!fs::exists(comm_path)) continue;
            std::ifstream comm_file(comm_path);
            std::string process_name;
            if (std::getline(comm_file, process_name)) {
                // Remove potential newline character.
                if (!process_name.empty() &&
                    process_name.back() == '\n') {
                    process_name.pop_back();
                }
                if (process_name != name) continue;
                const pid_t pid = qvi_stoi(entry.path().filename().string());
                pids.push_back(pid);
            }
        }
    }
    catch (const fs::filesystem_error &e) {
        qvi_log_error(e.what());
        rc = QV_ERR_FILE_IO;
    }
    return rc;
}

int
qvi_pid_cmdline(
    pid_t pid,
    std::vector<std::string> &argv
) {
    namespace fs = std::filesystem;
    int rc = QV_SUCCESS;

    try {
        fs::path cmdline("/proc/" + std::to_string(pid) + "/cmdline");
        if (!fs::exists(cmdline)) return QV_ERR_NOT_FOUND;
        // Open as binary to ensure every byte is read exactly as it is.
        std::ifstream file(cmdline.string(), std::ios::binary);
        // Read the entire content of the file into a string
        std::string content(
            (std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>()
        );
        // Tokenize the string by null bytes.
        std::string current_arg;
        for (char c : content) {
            if (c == '\0') {
                // Avoid adding empty strings if multiple nulls occur.
                if (!current_arg.empty()) {
                    argv.push_back(current_arg);
                    current_arg.clear();
                }
            }
            else {
                current_arg += c;
            }
        }
    }
    catch (const fs::filesystem_error &e) {
        qvi_log_error(e.what());
        rc = QV_ERR_FILE_IO;
    }
    return rc;
}

int
qvi_pid_environ(
    pid_t pid,
    std::vector<std::string> &envs
) {
    namespace fs = std::filesystem;
    int rc = QV_SUCCESS;

    try {
        fs::path environ("/proc/" + std::to_string(pid) + "/environ");
        if (!fs::exists(environ)) return QV_ERR_NOT_FOUND;
        // Open as binary to ensure every byte is read exactly as it is.
        std::ifstream file(environ.string(), std::ios::binary);
        // Read the entire content of the file into a string
        std::string content(
            (std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>()
        );
        // Split the content by the null byte character.
        std::size_t start = 0;
        std::size_t end = content.find('\0');

        while (end != std::string::npos) {
            envs.push_back(content.substr(start, end - start));
            start = end + 1;
            end = content.find('\0', start);
        }
        // Handle the final entry if there is no trailing null byte.
        if (start < content.length()) {
            envs.push_back(content.substr(start));
        }
    }
    catch (const fs::filesystem_error &e) {
        qvi_log_error(e.what());
        rc = QV_ERR_FILE_IO;
    }
    return rc;
}

size_t
qvi_maxfit(
    size_t max_chunk,
    size_t space_left
) {
    return std::min(max_chunk, space_left);
}

size_t
qvi_maxiperk(
    size_t i,
    size_t k
) {
    // Guard against division by zero.
    if (k == 0) return 0;
    return (i + k - 1) / k;
}

/*
 * vim: ft=cpp ts=4 sts=4 sw=4 expandtab
 */
