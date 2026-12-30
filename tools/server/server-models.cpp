#include "server-common.h"
#include "http.h"
#include "server-models.h"
#include "server-context.h"
#include "server-kv-budget.h"
#include "server-stream.h"

#include "build-info.h"
#include "preset.h"
#include "download.h"
#include "fit.h"
#include "hf-cache.h"
#include "http.h"
#include "subproc.h"

#include <cpp-httplib/httplib.h> // TODO: remove this once we use HTTP client from download.h
#include <optional>

#include <exception>
#include <functional>
#include <optional>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <climits>
#include <sched.h>

static void server_kv_warn_no_affinity(const common_params & params, const std::vector<kv_affinity_surface> & surfaces);
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <deque>
#include <queue>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <cstring>

#ifndef _WIN32
extern char **environ;
#endif

#define DEFAULT_STOP_TIMEOUT 10 // seconds

bool server_load_watchdog_expired(int64_t now_ms, int64_t last_progress_ms, int64_t started_ms,
                                  int64_t silent_ms, int64_t absolute_ms) {
    if (now_ms - started_ms >= absolute_ms) {
        return true;
    }
    // no progress stamp yet means the child has not been observed at all: do not judge it
    return last_progress_ms > 0 && now_ms - last_progress_ms >= silent_ms;
}

// note: SIGPIPE is ignored by the server
static void request_child_cmd(server_subproc & proc, const char * cmd) {
    FILE * stdin_file = proc.sproc.stdin_file();
    if (stdin_file) {
        fprintf(stdin_file, "%s\n", cmd);
        fflush(stdin_file);
    }
}

static void request_child_exit(server_subproc & proc) {
    request_child_cmd(proc, CMD_ROUTER_TO_CHILD_EXIT);
}

// single-threaded, watching all child processes at once
struct server_monitor {
    server_monitor(server_models & models) : models(models) {
        th = std::thread([this]() { run(); });
    }

    ~server_monitor() {
        push({ cmd_t::QUIT, {}, "", 0, 0, false });
        th.join();
    }

    // thread-safe
    // kill_after > 0: force-kill the child after that many seconds
    // replica_id joins the child back to its replica; -1 for measure children
    void watch(const std::string & name, std::shared_ptr<server_subproc> proc, server_role_type role, int port, int kill_after, int replica_id = -1) {
        child_t c;
        c.name = name;
        c.proc = std::move(proc);
        c.role = role;
        c.port = port;
        c.replica_id = replica_id;
        const int64_t now_ms = ggml_time_ms();
        // an instance child is watched for a load that never lands, see server_load_watchdog_expired()
        if (role == SERVER_ROLE_INSTANCE) {
            c.load_started_ms = now_ms;
            c.load_deadline   = now_ms + SERVER_LOAD_STALE_MS; // absolute backstop
        }
        c.last_output_ms = now_ms;
        if (kill_after > 0) {
            c.deadline = now_ms + (int64_t) kill_after * 1000;
        }
        if (!c.proc->has_output()) {
            SRV_ERR("failed to get stdout/stderr of child process for name=%s\n", name.c_str());
            c.eof = true;
        }
        push({ cmd_t::WATCH, std::move(c), "", 0, 0, false });
    }

    // thread-safe
    void stop(const std::string & name, int replica_id, int stop_timeout, bool send_exit) {
        push({ cmd_t::STOP, {}, name, replica_id, stop_timeout, send_exit });
    }

    // thread-safe: command one replica's child through its normal sleep path
    void sleep(const std::string & name, int replica_id) {
        push({ cmd_t::SLEEP, {}, name, replica_id, 0, false });
    }

    // thread-safe: command one replica's child to publish and clear its slots for a new session
    void slot_reset(const std::string & name, int replica_id) {
        push({ cmd_t::SLOT_RESET, {}, name, replica_id, 0, false });
    }

    // thread-safe: command one replica's child to resize its prompt cache cap
    void kv_resize(const std::string & name, int replica_id, int64_t generation, int32_t limit_mib) {
        push({ cmd_t::KV_RESIZE, {}, name, replica_id, 0, false, generation, limit_mib });
    }

    // thread-safe: the load landed, stop watching this child for a stuck load
    void load_done(const std::string & name, int replica_id) {
        push({ cmd_t::LOAD_DONE, {}, name, replica_id, 0, false });
    }

private:
    struct child_t {
        std::string name;
        std::shared_ptr<server_subproc> proc;
        server_role_type role = SERVER_ROLE_INSTANCE;
        int port = 0;
        int replica_id = -1;
        std::string buf[SERVER_SUBPROC_STREAMS]; // partial line of each pipe
        bool eof = false;     // output closed, waiting for the process to be reaped
        int64_t deadline = 0; // force-kill time in ms, 0 when no stop is pending
        int64_t load_started_ms = 0; // load watchdog: when this child began loading
        int64_t load_deadline = 0;   // load watchdog: earliest kill time, 0 when not watched
        int64_t last_output_ms = 0;  // load watchdog: last byte read from this child
    };

    struct cmd_t {
        enum { WATCH, STOP, SLEEP, SLOT_RESET, KV_RESIZE, LOAD_DONE, QUIT } type;
        child_t child;
        std::string name;
        int  replica_id = -1;
        int  stop_timeout = 0;
        bool send_exit = false;
        int64_t generation = -1; // kv-resize payload
        int32_t limit_mib  = 0;  // kv-resize payload
    };

    void push(cmd_t && cmd) {
        {
            std::lock_guard<std::mutex> lk(mu);
            cmds.push_back(std::move(cmd));
        }
        waiter.wake();
    }

    // returns true if the loop should exit
    bool handle_commands() {
        std::deque<cmd_t> batch;
        {
            std::lock_guard<std::mutex> lk(mu);
            batch.swap(cmds);
        }
        for (auto & cmd : batch) {
            switch (cmd.type) {
                case cmd_t::WATCH:
                    children.push_back(std::move(cmd.child));
                    break;
                case cmd_t::STOP:
                    // the newest child with this (name, replica) is the one the registry knows
                    for (auto it = children.rbegin(); it != children.rend(); ++it) {
                        // a measure child has the same name, skip it
                        if (it->name != cmd.name || it->replica_id != cmd.replica_id || it->role == SERVER_ROLE_MEASURE) {
                            continue;
                        }
                        if (cmd.send_exit && !it->eof) {
                            request_child_exit(*it->proc);
                        }
                        it->deadline = ggml_time_ms() + (int64_t) cmd.stop_timeout * 1000;
                        break;
                    }
                    break;
                case cmd_t::SLEEP:
                    for (auto it = children.rbegin(); it != children.rend(); ++it) {
                        if (it->name != cmd.name || it->replica_id != cmd.replica_id || it->role == SERVER_ROLE_MEASURE) {
                            continue;
                        }
                        if (!it->eof) {
                            request_child_cmd(*it->proc, CMD_ROUTER_TO_CHILD_SLEEP);
                        }
                        break;
                    }
                    break;
                case cmd_t::SLOT_RESET:
                    for (auto it = children.rbegin(); it != children.rend(); ++it) {
                        if (it->name != cmd.name || it->replica_id != cmd.replica_id || it->role == SERVER_ROLE_MEASURE) {
                            continue;
                        }
                        if (!it->eof) {
                            request_child_cmd(*it->proc, CMD_ROUTER_TO_CHILD_SLOT_RESET);
                        }
                        break;
                    }
                    break;
                case cmd_t::KV_RESIZE: {
                    for (auto it = children.rbegin(); it != children.rend(); ++it) {
                        if (it->name != cmd.name || it->replica_id != cmd.replica_id || it->role == SERVER_ROLE_MEASURE) {
                            continue;
                        }
                        if (!it->eof) {
                            char cmd_buf[128];
                            snprintf(cmd_buf, sizeof(cmd_buf), "%s:%lld:%d",
                                    CMD_ROUTER_TO_CHILD_KV_RESIZE, (long long) cmd.generation, (int) cmd.limit_mib);
                            request_child_cmd(*it->proc, cmd_buf);
                        }
                        break;
                    }
                    break;
                }
                case cmd_t::LOAD_DONE:
                    for (auto it = children.rbegin(); it != children.rend(); ++it) {
                        if (it->name != cmd.name || it->replica_id != cmd.replica_id || it->role == SERVER_ROLE_MEASURE) {
                            continue;
                        }
                        it->load_deadline = 0;
                        break;
                    }
                    break;
                case cmd_t::QUIT:
                    return true;
            }
        }
        return false;
    }

    // read what the child wrote, handle its commands and forward its logs, line by line
    void read_output(child_t & c) {
        for (int i = 0; i < SERVER_SUBPROC_STREAMS; i++) {
            read_stream(c, (server_subproc_stream) i);
        }
        c.eof = c.proc->output_closed();
    }

    void read_stream(child_t & c, server_subproc_stream stream) {
        char chunk[4096];
        std::string & buf = c.buf[stream];
        bool closed = false;
        while (true) {
            int n = c.proc->read_output(stream, chunk, sizeof(chunk));
            if (n < 0) {
                closed = true;
                break;
            }
            if (n == 0) {
                break;
            }
            c.last_output_ms = ggml_time_ms();
            buf.append(chunk, (size_t) n);
            size_t start = 0;
            while (true) {
                size_t nl = buf.find('\n', start);
                if (nl == std::string::npos) {
                    break;
                }
                on_line(c, stream, buf.substr(start, nl + 1 - start));
                start = nl + 1;
            }
            buf.erase(0, start);
            if (buf.size() > max_line) {
                buf.clear(); // a child that never writes a newline must not grow this without bound
            }
        }
        if (closed && !buf.empty()) {
            on_line(c, stream, buf);
            buf.clear();
        }
    }

    void on_line(child_t & c, server_subproc_stream stream, const std::string & line) {
        if (stream == SERVER_SUBPROC_STDERR) {
            LOG("[%5d] %s", c.port, line.c_str()); // forward log
            if (c.role != SERVER_ROLE_MEASURE) {
                models.on_child_log(c.name, line);
            }
        } else if (string_starts_with(line, CMD_CHILD_TO_ROUTER_STATE)) {
            LOG_DBG("[%5d] %s", c.port, line.c_str()); // prevent spamming the log
            models.handle_child_state(c.name, c.role, c.replica_id, line);
        } else {
            SRV_WRN("[%5d] unexpected output on the command pipe: %s", c.port, line.c_str());
        }
    }

    void run() {
        while (true) {
            if (handle_commands()) {
                return;
            }

            // wait for output, a wakeup, or the next deadline;
            // a child whose output closed is polled for its exit every 50 ms
            int64_t now     = ggml_time_ms();
            int64_t timeout = -1;
            for (const auto & c : children) {
                if (c.eof) {
                    timeout = timeout < 0 ? 50 : std::min<int64_t>(timeout, 50);
                }
                if (c.deadline) {
                    int64_t d = std::max<int64_t>(0, c.deadline - now);
                    timeout = timeout < 0 ? d : std::min(timeout, d);
                }
                if (c.load_deadline) {
                    // wake when the silence window closes or the absolute bound is reached
                    int64_t d = std::max<int64_t>(0,
                            std::min(c.load_deadline, c.last_output_ms + SERVER_LOAD_SILENT_MS) - now);
                    timeout = timeout < 0 ? d : std::min(timeout, d);
                }
            }
            std::vector<server_subproc *> procs;
            std::vector<child_t *>        owners;
            for (auto & c : children) {
                if (!c.eof) {
                    procs.push_back(c.proc.get());
                    owners.push_back(&c);
                }
            }
            std::vector<bool> ready;
            waiter.wait(procs, ready, timeout);
            for (size_t i = 0; i < owners.size(); i++) {
                if (ready[i]) {
                    read_output(*owners[i]);
                }
            }

            // deadlines and exits
            now = ggml_time_ms();
            for (auto it = children.begin(); it != children.end();) {
                if (it->deadline && now >= it->deadline && !it->proc->stopped.load(std::memory_order_acquire)) {
                    SRV_WRN("force-killing child process for name=%s after timeout\n", it->name.c_str());
                    it->proc->terminate();
                    it->deadline = 0;
                }
                if (it->load_deadline && !it->proc->stopped.load(std::memory_order_acquire)
                        && server_load_watchdog_expired(now, it->last_output_ms, it->load_started_ms)) {
                    // the child never became ready and is not working: it holds every waiter on
                    // this model. stamp the replica first so a waiter retries the load instead of
                    // reporting the model as not running
                    SRV_WRN("force-killing child process for name=%s: no load progress\n", it->name.c_str());
                    models.mark_load_watchdog(it->name, it->replica_id);
                    it->proc->terminate();
                    it->load_deadline = 0;
                }
                if (it->eof && !it->proc->is_alive()) {
                    int exit_code = it->proc->join();
                    it->proc->stopped.store(true, std::memory_order_release);
                    models.on_child_exit(it->name, it->proc, it->role, it->replica_id, exit_code);
                    SRV_INF("instance name=%s exited with status %d\n", it->name.c_str(), exit_code);
                    it = children.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    static constexpr size_t max_line = 1024 * 1024;

    server_models & models;
    std::mutex mu;
    std::deque<cmd_t> cmds;
    std::vector<child_t> children; // monitor thread only
    server_subproc::waiter waiter;
    std::thread th;
};

// short loopback budget for the resumable stream router to child JSON calls (probe, lookup,
// delete). distinct from params.timeout_read/write which only applies to the generation proxy
static constexpr int STREAM_LOOKUP_TIMEOUT_MS = 250;

// budget for the loopback fetch of a child's /metrics from the router's ?model= scrape
static constexpr int METRICS_PROXY_TIMEOUT_MS = 1000;

// router already checked the origin; child sees a loopback Host, so do not forward origin headers
static bool is_browser_origin_header(const std::string & key) {
    std::string lower = key;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower == "origin" || lower.compare(0, 10, "sec-fetch-") == 0;
}

static std::map<std::string, std::string> child_request_headers(const std::map<std::string, std::string> & headers) {
    std::map<std::string, std::string> out;
    for (const auto & [key, value] : headers) {
        if (!is_browser_origin_header(key)) {
            out.emplace(key, value);
        }
    }
    return out;
}

// the options the router owns, a child never gets them from a preset or a spawn request
static const char * ROUTER_RESERVED_ARGS[] = {
    "LLAMA_ARG_SSL_KEY_FILE",
    "LLAMA_ARG_SSL_CERT_FILE",
    "LLAMA_API_KEY",
    "LLAMA_ARG_API_KEY_FILE",
    "LLAMA_ARG_MODELS_DIR",
    "LLAMA_ARG_MODELS_MAX",
    "LLAMA_ARG_MODELS_MEMORY_MARGIN",
    "LLAMA_ARG_MODELS_PRESET",
    "LLAMA_ARG_MODELS_AUTOLOAD",
    "LLAMA_ARG_CONNECT",
    "LLAMA_ARG_CONNECT_CODE",
    "LLAMA_ARG_MCP_SERVERS_CONFIG",
    "LLAMA_ARG_MCP_SERVERS_JSON",
    "LLAMA_ARG_SERVICE_SOCK",
    // router-level dupe knobs never reach the children; per-replica device/cpu-range are
    // injected per child via set_child_env instead
    "LLAMA_ARG_MODEL_DUPE_MAX",
    "LLAMA_ARG_MODEL_DUPE_DEVICE",
    "LLAMA_ARG_MODEL_DUPE_MIN",
    "LLAMA_ARG_MODEL_DUPE_AFFINITY",
    "LLAMA_ARG_MODEL_DUPE_EVICTION",
    "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT",
    "LLAMA_ARG_MODEL_DUPE_SESSION_HEADER",
    "LLAMA_ARG_MODEL_DUPE_AFFINITY_TTL",
    "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS",
    "LLAMA_ARG_MODEL_DUPE_CPU_RANGE",
    "LLAMA_ARG_MODEL_DUPE_CPU_RANGE_BATCH",
};

template<auto... fields>
static bool same_option(const common_params & a, const common_params & b) {
    return ((a.*fields == b.*fields) && ...);
}

template<std::string common_params::* field>
static bool same_path(const common_params & a, const common_params & b) {
    if (a.*field == b.*field) {
        return true;
    }
    std::error_code ec;
    return std::filesystem::equivalent(a.*field, b.*field, ec);
}

struct router_option {
    using compare_fn = bool (*)(const common_params &, const common_params &);
    compare_fn matches;
    bool is_path;

    router_option(compare_fn matches, bool is_path = false) : matches(matches), is_path(is_path) {}
};

static const std::map<std::string, router_option> ROUTER_OPTIONS = {
    {"LLAMA_ARG_SSL_KEY_FILE",                    {same_path<&common_params::ssl_file_key>, true}},
    {"LLAMA_ARG_SSL_CERT_FILE",                   {same_path<&common_params::ssl_file_cert>, true}},
    {"LLAMA_API_KEY",                             same_option<&common_params::api_keys>},
    {"LLAMA_ARG_API_KEY_FILE",                    {same_option<&common_params::api_keys>, true}},
    {"LLAMA_ARG_MODELS_DIR",                      {same_path<&common_params::models_dir>, true}},
    {"LLAMA_ARG_MODELS_MAX",                      same_option<&common_params::models_max>},
    {"LLAMA_ARG_MODELS_MEMORY_MARGIN",            same_option<&common_params::models_memory_margin>},
    {"LLAMA_ARG_MODELS_PRESET",                   {same_path<&common_params::models_preset>, true}},
    {"LLAMA_ARG_MODELS_AUTOLOAD",                 same_option<&common_params::models_autoload>},
    {"LLAMA_ARG_CONNECT",                         same_option<&common_params::server_connect>},
    {"LLAMA_ARG_CONNECT_CODE",                    same_option<&common_params::server_connect_code>},
    {"LLAMA_ARG_MCP_SERVERS_CONFIG",              {same_path<&common_params::mcp_servers_config>, true}},
    {"LLAMA_ARG_MCP_SERVERS_JSON",                same_option<&common_params::mcp_servers_json>},
    {"LLAMA_ARG_HOST",                            same_option<&common_params::hostnames>},
    {"LLAMA_ARG_PORT",                            same_option<&common_params::port>},
    {"LLAMA_ARG_API_PREFIX",                      same_option<&common_params::api_prefix>},
    {"LLAMA_ARG_THREADS_HTTP",                    same_option<&common_params::n_threads_http>},
    {"LLAMA_ARG_TIMEOUT",                         same_option<&common_params::timeout_read>},
    {"LLAMA_ARG_AGENT",                           same_option<&common_params::server_tools, &common_params::ui_mcp_proxy>},
    {"LLAMA_ARG_TOOLS",                           same_option<&common_params::server_tools>},
    {"LLAMA_ARG_TOOLS_RUNTIME",                   same_option<&common_params::server_tools_runtime>},
    {"LLAMA_ARG_ALLOW_UNAUTHENTICATED_TOOLS",     same_option<&common_params::server_tools_allow_unauth>},
    {"LLAMA_ARG_CORS_ORIGINS",                    same_option<&common_params::cors_origins>},
    {"LLAMA_ARG_CORS_HEADERS",                    same_option<&common_params::cors_headers>},
    {"LLAMA_ARG_CORS_METHODS",                    same_option<&common_params::cors_methods>},
    {"LLAMA_ARG_CORS_CREDENTIALS",                same_option<&common_params::cors_credentials>},
    {"LLAMA_ARG_UI",                              same_option<&common_params::ui>},
    {"LLAMA_ARG_UI_CONFIG",                       same_option<&common_params::ui_config_json>},
    {"LLAMA_ARG_UI_CONFIG_FILE",                  {same_option<&common_params::ui_config_json>, true}},
    {"LLAMA_ARG_UI_MCP_PROXY",                    same_option<&common_params::ui_mcp_proxy>},
    {"LLAMA_ARG_UI_MCP_PROXY_ALLOW_PRIVATE_URLS", same_option<&common_params::ui_mcp_proxy_allow_private_urls>},
};

common_preset server_models_router_options(const common_preset & preset) {
    common_preset router;
    for (const auto & [opt, value] : preset.options) {
        if (opt.env && ROUTER_OPTIONS.count(opt.env)) {
            router.options[opt] = value;
        }
    }
    return router;
}

static void check_router_options(const common_preset & preset, const common_params & current,
                                 const common_preset_context & ctx, const server_models::spawn_options & opts) {
    auto router = server_models_router_options(preset);
    common_preset auth;
    for (const char * key : { "LLAMA_API_KEY", "LLAMA_ARG_API_KEY_FILE" }) {
        auto it = opts.env.find(key);
        if (it != opts.env.end()) {
            auth.set_option(ctx, key, it->second);
        }
    }
    if (router.options.empty() && auth.options.empty()) {
        return;
    }
    common_params wanted;
    try {
        for (auto * source : { &auth, &router }) {
            for (auto & [opt, value] : source->options) {
                if (!opts.cwd.empty() && !value.empty() && ROUTER_OPTIONS.at(opt.env).is_path) {
                    value = (std::filesystem::path(opts.cwd) / value).string();
                }
            }
            source->apply_to_params(wanted);
        }
    } catch (const std::exception &) {
        throw std::invalid_argument("invalid router options");
    }
    std::vector<std::string> differ;
    for (const auto & [opt, value] : auth.options) {
        if (!ROUTER_OPTIONS.at(opt.env).matches(current, wanted)) {
            differ.push_back(opt.env);
        }
    }
    for (const auto & [opt, value] : router.options) {
        if (!ROUTER_OPTIONS.at(opt.env).matches(current, wanted)) {
            differ.push_back(!opt.args_neg.empty() && value == "0" ? opt.args_neg.back() : opt.args.back());
        }
    }
    if (!differ.empty()) {
        throw std::invalid_argument("the running llama service uses other values for " + string_join(differ, ", ") +
                                    "; restart it with 'llama service restart' and these options");
    }
}

static void unset_reserved_args(common_preset & preset, bool unset_model_args) {
    for (const char * key : ROUTER_RESERVED_ARGS) {
        preset.unset_option(key);
    }
    if (unset_model_args) {
        preset.unset_option("LLAMA_ARG_MODEL");
        preset.unset_option("LLAMA_ARG_SHARD");
        preset.unset_option("LLAMA_ARG_MMPROJ");
        preset.unset_option("LLAMA_ARG_ALIAS");
        preset.unset_option("LLAMA_ARG_HF_REPO");
    }
}

static std::vector<std::string> get_environment() {
    std::vector<std::string> env;

#ifdef _WIN32
    LPWCH env_block = GetEnvironmentStringsW();
    if (!env_block) {
        return env;
    }
    for (LPWCH e = env_block; *e; e += wcslen(e) + 1) {
        env.emplace_back(wstring_to_utf8(e));
    }
    FreeEnvironmentStringsW(env_block);
#else
    if (environ == nullptr) {
        return env;
    }
    for (char ** e = environ; *e != nullptr; e++) {
        env.emplace_back(*e);
    }
#endif

    return env;
}

// scale a thread count to the slice share of the total partitioned width, >= 1
static int server_scale_threads(int base, int slice_width, int total) {
    if (base <= 0 || total <= 0 || slice_width <= 0) return std::max(1, base);
    const int64_t scaled = ((int64_t) base * slice_width + total / 2) / total;
    return (int) std::clamp<int64_t>(scaled, 1, INT_MAX);
}

static int server_parse_int_or(const std::string & s, int def) {
    try {
        return std::stoi(s);
    } catch (...) {
        return def;
    }
}

// read one CPU's SMT sibling list from the sysfs topology, best-effort: an absent file
// leaves the map without an entry and the CPU becomes a single-CPU unit
static void server_read_cpu_siblings(int cpu, std::map<int, std::vector<int>> & siblings) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/thread_siblings_list");
    if (!f) return;
    std::string line;
    std::getline(f, line);
    std::vector<int> list;
    size_t pos = 0;
    while (pos < line.size()) {
        const size_t comma = line.find(',', pos);
        const std::string seg = line.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t dash = seg.find('-');
        try {
            if (dash == std::string::npos) {
                list.push_back(std::stoi(seg));
            } else {
                const int lo = std::stoi(seg.substr(0, dash));
                const int hi = std::stoi(seg.substr(dash + 1));
                for (int i = lo; i <= hi; i++) list.push_back(i);
            }
        } catch (...) {
            return;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (!list.empty()) siblings[cpu] = std::move(list);
}

// per-replica CPU partition of a duplicate model: the runtime affinity set minus the
// persistent-KV CPUs, split SMT-aware into dupe_max disjoint slices. Sizing is worst-case
// by dupe_max, so a solo replica runs on one slice and late dispatches never see resized slices.
static server_replica_partition server_replica_cpu_partition(
        const server_model_meta & meta, const common_params & base_params, int replica_id) {
    server_replica_partition part;
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) return part;

    std::vector<int> eff;
    for (int i = 0; i < GGML_MAX_N_THREADS; i++) {
        if (CPU_ISSET(i, &allowed)) eff.push_back(i);
    }

    std::set<int> kv;
    bool kv_mask[GGML_MAX_N_THREADS] = {false};
    if (!base_params.kv_cpu_range.empty() && kv_parse_range_local(base_params.kv_cpu_range, kv_mask)) {
        for (int i = 0; i < GGML_MAX_N_THREADS; i++) {
            if (kv_mask[i]) kv.insert(i);
        }
    }

    std::map<int, std::vector<int>> siblings;
    for (int c : eff) server_read_cpu_siblings(c, siblings);

    const auto slices = server_partition_cpus(eff, kv, meta.dupe_max, siblings);
    if (replica_id < 0 || replica_id >= (int) slices.size()) return part;

    int total = 0;
    for (const auto & s : slices) total += (int) s.size();
    part.slice = slices[replica_id];
    part.total = total;
    if (part.slice.empty()) return part;

    const int w = (int) part.slice.size();
    // an explicit preset value scales by its own base; unset threads would fall back to the
    // child default of the full host width, so they become one thread per slice CPU
    std::string tv;
    const int t_base = meta.preset.get_option("LLAMA_ARG_THREADS", tv) ? server_parse_int_or(tv, total) : total;
    part.threads = server_scale_threads(t_base, w, total);

    // --threads-batch has no env surface, read the rendered preset by arg name
    int tb_base = part.threads;
    for (const auto & [opt, val] : meta.preset.options) {
        bool hit = false;
        for (const char * a : opt.args) hit = hit || std::string(a) == "--threads-batch";
        if (hit) {
            try {
                tb_base = server_scale_threads(std::stoi(val), w, total);
            } catch (...) {
                tb_base = part.threads; // already scaled, a parse failure must not rescale it
            }
            break;
        }
    }
    part.threads_batch = tb_base;

    // the child HTTP pool defaults from the full host concurrency; give the slice its
    // proportional share instead
    const int http_default = std::max((int) base_params.n_parallel + 4, (int) std::thread::hardware_concurrency() - 1);
    part.threads_http = std::max(4, server_scale_threads(http_default, w, total));
    return part;
}

void server_model_meta::update_args(common_preset_context & ctx_preset, const std::string & bin_path, int port, std::vector<std::string> & out, const std::string & device, const server_replica_partition & part) const {
    // render into a copy, the declared preset stays untouched
    common_preset rendered = preset;
    unset_reserved_args(rendered, false);
    {
        std::string mg;
        if (rendered.get_option("LLAMA_ARG_MAIN_GPU", mg) && !mg.empty()) {
            // a device name here cannot become the integer index the child parser expects;
            // --device already designates the card, so drop the redundant option
            bool uint_ok = mg[0] != '-' || mg.size() > 1;
            if (uint_ok) {
                for (char c : mg) {
                    if (!isdigit((unsigned char) c)) { uint_ok = false; break; }
                }
            }
            if (!uint_ok) {
                rendered.unset_option("LLAMA_ARG_MAIN_GPU");
            }
        }
    }
    rendered.set_option(ctx_preset, "LLAMA_ARG_HOST",  CHILD_ADDR);
    rendered.set_option(ctx_preset, "LLAMA_ARG_PORT",  std::to_string(port));
    rendered.set_option(ctx_preset, "LLAMA_ARG_ALIAS", name);
    // the child output goes through the router to its terminal, so it follows the router colors
    rendered.set_option(ctx_preset, "LLAMA_ARG_LOG_COLORS", common_log_get_colors(common_log_main()) ? "on" : "off");
    if (!device.empty()) {
        // the replica runs on one designated device: the arg must win over the inherited
        // selection, and the multi-device placement args would force splitting on it
        rendered.set_option(ctx_preset, "LLAMA_ARG_DEVICE", device);
        std::string val;
        if (rendered.get_option("LLAMA_ARG_TENSOR_SPLIT", val) && val.find(',') != std::string::npos) {
            rendered.unset_option("LLAMA_ARG_TENSOR_SPLIT");
        }
        rendered.unset_option("LLAMA_ARG_MAIN_GPU");
        // scalar device refs equal to the model's own device follow the assigned card; a
        // deviating ref stays where it was configured. these args have no env, match aliases
        for (auto & [opt, val] : rendered.options) {
            const bool is_dev_ref = std::any_of(opt.args.begin(), opt.args.end(),
                    [](const char * a) {
                        const std::string s(a);
                        return s == "--spec-draft-device" || s == "--mmproj-device" || s == "-mmdev";
                    });
            if (is_dev_ref && !own_device.empty() && val == own_device) {
                val = device;
            }
        }
    }
    if (!part.slice.empty() && part.total > 0) {
        // per-replica CPU partition: the mask args have no env surface, they render
        // through the arg-name keys of the preset registry
        const std::string mask = server_render_cpu_mask(part.slice);
        rendered.set_option(ctx_preset, "cpu-mask",       mask);
        rendered.set_option(ctx_preset, "cpu-mask-batch", mask);
        rendered.set_option(ctx_preset, "threads",        std::to_string(part.threads));
        rendered.set_option(ctx_preset, "threads-batch",  std::to_string(part.threads_batch));
    }
    // TODO: maybe validate preset before rendering ?
    // render args
    out = rendered.to_args(bin_path);

    // unified binary dispatches by subcommand, re-inject it right after the
    // binary path so the child starts as 'llama serve ...' not 'llama ...'
    const char * app_cmd = std::getenv("LLAMA_APP_CMD");
    if (app_cmd != nullptr && app_cmd[0] != '\0' && !bin_path.empty()) {
        out.insert(out.begin() + 1, app_cmd);
    }
}

void server_model_meta::update_caps(const common_params & base) {
    std::string mg;
    if (preset.get_option("LLAMA_ARG_MAIN_GPU", mg) && !mg.empty()) {
        bool uint_ok = mg[0] != '-' || mg.size() > 1;
        if (uint_ok) {
            for (char c : mg) {
                if (!isdigit((unsigned char) c)) { uint_ok = false; break; }
            }
        }
        if (!uint_ok) {
            throw std::runtime_error("model " + name + ": --main-gpu must be an integer GPU index, got '" + mg + "'");
        }
    }
    // reset to the default so a failed refresh cannot keep old values
    architecture = server_model_architecture_json(false, false, false, {"text"});
    n_ctx_train  = 0;

    // resolve the model file offline; do not download
    common_params params;
    params.model = base.model;
    // --no-mmproj applies to child models and blocks auto-attached projectors
    params.no_mmproj = base.no_mmproj;
    try {
        preset.apply_to_params(params, {
            "LLAMA_ARG_MODEL",
            "LLAMA_ARG_MODEL_URL",
            "LLAMA_ARG_MMPROJ",
            "LLAMA_ARG_MMPROJ_URL",
            "LLAMA_ARG_MMPROJ_AUTO",
            "LLAMA_ARG_HF_REPO",
            "LLAMA_ARG_HF_FILE",
        });
        params.offline = true;
        common_models_handler handler = common_models_handler_init(params, LLAMA_EXAMPLE_SERVER);
        common_models_handler_apply(handler, params);
    } catch (const std::exception & e) {
        LOG_WRN("failed to resolve the model of '%s': %s\n", name.c_str(), e.what());
        return;
    }

    bool inp_image = false;
    bool inp_audio = false;
    bool gen_audio = false;
    try {
        if (!params.no_mmproj && !params.mmproj.path.empty()) {
            mtmd_caps caps = mtmd_get_cap_from_file(params.mmproj.path.c_str());
            inp_image = caps.inp_vision;
            inp_audio = caps.inp_audio;
            gen_audio = caps.gen_audio;
        }
    } catch (const std::exception & e) {
        LOG_WRN("failed to read the multimodal capabilities of '%s': %s\n", name.c_str(), e.what());
        // keep the output modalities from the GGUF metadata
    }

    // read the output modalities and the trained context from the GGUF metadata
    std::vector<std::string> output_modalities = {"text"};
    if (!params.model.path.empty()) {
        const common_gguf_info info = common_get_gguf_info(params.model.path);
        // same rule as mtmd_helper_get_capabilities()
        const bool can_chat = !gen_audio || info.has_chat_tmpl;
        output_modalities = server_model_output_modalities(info.decision_type, can_chat, gen_audio);
        n_ctx_train       = info.n_ctx_train;
    }

    // offline discovery cannot see video; a loaded model reports it
    architecture = server_model_architecture_json(inp_image, inp_audio, false, output_modalities);
}

//
// server_models
//

server_models::server_models(
        const common_params & params,
        int argc,
        char ** argv)
            : ctx_preset(LLAMA_EXAMPLE_SERVER),
              base_params(params),
              base_env(get_environment()),
              base_preset(ctx_preset.load_from_args(argc, argv)),
              sched(std::make_unique<server_models_sched>(*this)),
              monitor(std::make_unique<server_monitor>(*this)) {
    // propagate base params to child
    unset_reserved_args(base_preset, true);

    // do not propagate these options, but allow preset to explicitly set them
    base_preset.unset_option("LLAMA_ARG_LOG_FILE");

    // set binary path
    try {
        bin_path = get_server_exec_path().string();
    } catch (const std::exception & e) {
        bin_path = argv[0];
        SRV_WRN("failed to get server executable path: %s\n", e.what());
        SRV_WRN("using original argv[0] as fallback: %s\n", argv[0]);
    }

    // duplication is per-model now: the router-global dupe keys no longer enable it
    if (base_params.model_dupe_max > 1 || !base_params.model_dupe_device.empty()) {
        SRV_WRN("%s", "ignoring the router-global model-dupe-max/-device: duplication is enabled per model by LLAMA_ARG_MODEL_DUPE_MAX and LLAMA_ARG_MODEL_DUPE_DEVICE in the model's preset section, --model-dupe-min stays a global respawn and eviction policy\n");
    }

    // the per-replica cpu-range env loses to an inherited --cpu-range in the child args,
    // refuse the ambiguity instead of silently picking one
    std::string dupe_val;
    if (!base_params.model_dupe_cpu_range.empty() && base_preset.get_option("LLAMA_ARG_CPU_RANGE", dupe_val)) {
        throw std::runtime_error("model-dupe-cpu-range conflicts with the router --cpu-range, unset one");
    }
    if (!base_params.model_dupe_cpu_range_batch.empty() && base_preset.get_option("LLAMA_ARG_CPU_RANGE_BATCH", dupe_val)) {
        throw std::runtime_error("model-dupe-cpu-range-batch conflicts with the router --cpu-range-batch, unset one");
    }

    unfinished_downloads.load();
    load_models();
    debug_fake_timing = !common_get_env("LLAMA_SERVER_DEBUG_FAKE_TIMING").empty();
    admission_seam_key = common_get_env("LLAMA_SERVER_DEBUG_ADMISSION_SEAM");
    admission_seam_cancel = !common_get_env("LLAMA_SERVER_DEBUG_ADMISSION_CANCEL").empty();
    admission_proxy_fail = !common_get_env("LLAMA_SERVER_DEBUG_ADMISSION_PROXY_FAIL").empty();
    admission_target_dead = !common_get_env("LLAMA_SERVER_DEBUG_ADMISSION_TARGET_DEAD").empty();

    conv_models.ttl_ms = base_params.model_dupe_affinity_ttl > 0
            ? (int64_t) base_params.model_dupe_affinity_ttl * 1000 : -1;

    session_store = std::make_unique<server_session_store_record>();

    // the loop applies a per-model idle override, so it runs even when the global value is off
    dupe_sleep_thread = std::thread([this]() { dupe_sleep_loop(); });
}

server_models::~server_models() {
    dupe_sleep_stop.store(true);
    if (dupe_sleep_thread.joinable()) {
        dupe_sleep_thread.join();
    }
}

void replica_t::request_exit() const {
    request_child_exit(*subproc);
}

// aliases and tags from the --alias and --tags options of the preset (comma-separated)
static void parse_aliases_tags(server_model_meta & meta) {
    std::string alias_str;
    if (meta.preset.get_option("LLAMA_ARG_ALIAS", alias_str) && !alias_str.empty()) {
        for (auto & alias : string_split<std::string>(alias_str, ',')) {
            alias = string_strip(alias);
            if (!alias.empty()) {
                meta.aliases.insert(alias);
            }
        }
    }
    std::string tags_str;
    if (meta.preset.get_option("LLAMA_ARG_TAGS", tags_str) && !tags_str.empty()) {
        for (auto & tag : string_split<std::string>(tags_str, ',')) {
            tag = string_strip(tag);
            if (!tag.empty()) {
                meta.tags.insert(tag);
            }
        }
    }
}

void server_models::ensure_ggml_backends() {
    if (!backends_loaded) {
        ggml_backend_load_all();
        backends_loaded = true;
    }
}

// the per-model INI keys are the only activation path; the device pool serves additional replicas
void server_models::resolve_dupe_settings(server_model_meta & meta) {
    meta.dupe_sleep_idle_seconds = base_params.model_dupe_sleep_idle_seconds;

    std::string val;
    bool max_specified = false;
    if (meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_MAX", val)) {
        try {
            meta.dupe_max = std::stoi(val);
        } catch (...) {
            throw std::runtime_error("model '" + meta.name + "': model-dupe-max must be an integer, got '" + val + "'");
        }
        if (meta.dupe_max < 1) {
            throw std::runtime_error("model '" + meta.name + "': model-dupe-max must be >= 1");
        }
        max_specified = true;
    } else {
        meta.dupe_max = 1; // provisional, rule-(a) below raises it to the effective device set size
    }
    if (meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS", val)) {
        try {
            meta.dupe_sleep_idle_seconds = std::stoi(val);
        } catch (...) {
            throw std::runtime_error("model '" + meta.name + "': model-dupe-sleep-idle-seconds must be an integer, got '" + val + "'");
        }
    }
    if (meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT", val)) {
        try {
            meta.dupe_queue_timeout = std::stoi(val);
        } catch (...) {
            throw std::runtime_error("model '" + meta.name + "': model-dupe-queue-timeout must be an integer, got '" + val + "'");
        }
    }
    if (meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_DEVICE", val) && !val.empty()) {
        ensure_ggml_backends();
        std::vector<std::string> list = string_split<std::string>(val, ',');
        std::set<std::string> seen;
        for (const auto & dev : list) {
            if (seen.count(dev)) {
                throw std::runtime_error("model '" + meta.name + "': model-dupe-device lists device '" + dev + "' twice");
            }
            seen.insert(dev);
            if (!ggml_backend_dev_by_name(dev.c_str())) {
                throw std::runtime_error("model '" + meta.name + "': model-dupe-device: unknown device '" + dev + "', see --list-devices");
            }
        }
        meta.dupe_devices = list;
    }

    // effective set = model device (implicit first) + pool, deduped; rule-(a)/(b) pick dupe_max from it
    // own_device is captured before the CLI overlay; fall back to the preset's --device
    std::string anchor_device = meta.own_device;
    if (anchor_device.empty() && meta.preset.get_option("LLAMA_ARG_DEVICE", val) && !val.empty()) {
        anchor_device = val;
    }
    std::vector<std::string> effective_devices = server_effective_dupe_devices(anchor_device, meta.dupe_devices);
    meta.dupe_max = server_resolve_dupe_max(max_specified, meta.dupe_max, effective_devices,
                                            !meta.dupe_devices.empty(), base_params.n_parallel, meta.name);

    if (base_params.model_dupe_min > meta.dupe_max) {
        SRV_WRN("model '%s': global --model-dupe-min %d exceeds its max %d, warm protection clamped to the max\n",
                meta.name.c_str(), base_params.model_dupe_min, meta.dupe_max);
    }
    // the pool is for additional replicas only: report the attainable total, never clamp
    if (meta.dupe_max > 1 && !meta.dupe_devices.empty()) {
        size_t pool = meta.dupe_devices.size();
        if (!meta.own_device.empty()
                && std::find(meta.dupe_devices.begin(), meta.dupe_devices.end(), meta.own_device) != meta.dupe_devices.end()) {
            pool--; // the original instance occupies its own device
        }
        if (pool < (size_t) meta.dupe_max - 1) {
            SRV_WRN("model '%s': the device pool leaves %zu device(s) for %d additional replica(s), the attainable total is %zu\n",
                    meta.name.c_str(), pool, meta.dupe_max - 1, pool + 1);
        }
    }

    std::string pool_str;
    for (const auto & dev : meta.dupe_devices) {
        pool_str += (pool_str.empty() ? "" : ",") + dev;
    }
    SRV_INF("model '%s' dupe config: max=%d pool=[%s] min=%d sleep_idle=%d timeout=%d\n",
            meta.name.c_str(), meta.dupe_max, pool_str.empty() ? "none" : pool_str.c_str(),
            meta.effective_dupe_min(base_params.model_dupe_min), meta.dupe_sleep_idle_seconds,
            meta.dupe_queue_timeout >= 0 ? meta.dupe_queue_timeout : base_params.model_dupe_queue_timeout);
}

// cache dir and disk size limit a preset configures, empty dir or -1 when unset
static std::pair<std::string, int> server_cache_dir_budget(const common_preset & preset) {
    std::string dir, val;
    if (!preset.get_option("LLAMA_PERSISTENT_KV_DIR", dir)) {
        preset.get_option("LLAMA_ARG_CACHE_DISK", dir);
    }
    if (dir.empty()) {
        dir = common_get_env("LLAMA_PERSISTENT_KV_DIR");
        if (dir.empty()) {
            dir = common_get_env("LLAMA_ARG_CACHE_DISK");
        }
    }
    if (!preset.get_option("LLAMA_PERSISTENT_KV_MB", val) && !preset.get_option("LLAMA_ARG_CACHE_DISK_MAX_SIZE", val)) {
        val = common_get_env("LLAMA_PERSISTENT_KV_MB");
        if (val.empty()) {
            val = common_get_env("LLAMA_ARG_CACHE_DISK_MAX_SIZE");
        }
    }
    int budget = -1;
    try {
        budget = std::stoi(val);
    } catch (...) {}
    return std::make_pair(dir, budget);
}

// the staging RAM cap is router-owned: write it to the shared budget table so a
// cap change takes effect without deleting the table, a refusal is logged only
static void server_write_staging_cap(const common_preset & preset) {
    const std::string dir = server_cache_dir_budget(preset).first;
    std::string ram_val;
    if (!preset.get_option("LLAMA_PERSISTENT_KV_RAM_MB", ram_val)) {
        ram_val = common_get_env("LLAMA_PERSISTENT_KV_RAM_MB");
    }
    const int ram_mib = server_parse_int_or(ram_val, 0);
    if (dir.empty() || ram_mib <= 0) {
        return;
    }
    std::string err;
    if (!server_kv_budget_write_cap(dir, (size_t) ram_mib, err)) {
        SRV_ERR("persistent-KV staging budget: %s\n", err.c_str());
    }
}

void server_models::add_model(server_model_meta && meta) {
    if (mapping.find(meta.name) != mapping.end()) {
        throw std::runtime_error(string_format("model '%s' appears multiple times", meta.name.c_str()));
    }

    // check model name does not conflict with existing aliases
    for (const auto & [key, inst] : mapping) {
        if (inst.meta.aliases.count(meta.name)) {
            throw std::runtime_error(string_format("model name '%s' conflicts with alias of model '%s'",
                meta.name.c_str(), key.c_str()));
        }
    }

    parse_aliases_tags(meta);

    // validate aliases do not conflict with existing names or aliases
    for (const auto & alias : meta.aliases) {
        if (mapping.find(alias) != mapping.end()) {
            throw std::runtime_error(string_format("alias '%s' for model '%s' conflicts with existing model name",
                alias.c_str(), meta.name.c_str()));
        }
        for (const auto & [key, inst] : mapping) {
            if (inst.meta.aliases.count(alias)) {
                throw std::runtime_error(string_format("alias '%s' for model '%s' conflicts with alias of model '%s'",
                    alias.c_str(), meta.name.c_str(), key.c_str()));
            }
        }
    }

    meta.update_args(ctx_preset, bin_path, 0, meta.args); // render for display
    meta.update_caps(base_params);
    std::string name = meta.name;
    instance_t inst;
    inst.meta = std::move(meta);
    resolve_dupe_settings(inst.meta);
    inst.replicas.resize(std::max(1, inst.meta.dupe_max));
    for (int i = 0; i < (int) inst.replicas.size(); i++) {
        inst.replicas[i].id = i;
        // a spawned instance shares the request's cwd/env across its replicas
        if (i > 0 && inst.meta.is_spawned()) {
            inst.replicas[i].spawn_cwd = inst.replicas[0].spawn_cwd;
            inst.replicas[i].spawn_env  = inst.replicas[0].spawn_env;
        }
    }
    if (!inst.replicas.empty() && !inst.meta.own_device.empty()) {
        inst.replicas[0].device = inst.meta.own_device; // the original instance keeps the model device
    }
    mapping[name] = std::move(inst);

    // the size limit is global over the shared cache dir: models sharing a dir with
    // different positive limits fight over it, reject the registration
    const auto cache = server_cache_dir_budget(mapping[name].meta.preset);
    if (!cache.first.empty() && cache.second > 0) {
        for (const auto & [other_name, other] : mapping) {
            if (other_name == name) {
                continue;
            }
            const auto other_cache = server_cache_dir_budget(other.meta.preset);
            if (other_cache.first == cache.first && other_cache.second > 0 && other_cache.second != cache.second) {
                throw std::runtime_error(string_format(
                        "models '%s' and '%s' share the disk cache dir '%s' with conflicting size limits (%d vs %d MiB)",
                        name.c_str(), other_name.c_str(), cache.first.c_str(), cache.second, other_cache.second));
            }
        }
    }

    server_write_staging_cap(mapping[name].meta.preset);
}

static bool has_sidecar(const std::vector<std::string> & sidecars, const std::string & kind) {
    return std::find(sidecars.begin(), sidecars.end(), kind) != sidecars.end();
}

// reject a sidecar kind no download can pull
static void check_sidecar(const std::string & kind) {
    std::vector<std::string> kinds;
    for (const auto & s : common_download_sidecars()) {
        kinds.emplace_back(s.name);
    }
    if (!has_sidecar(kinds, kind)) {
        throw std::invalid_argument("unknown sidecar '" + kind + "', expected one of " + string_join(kinds, ", "));
    }
}

// the sidecars a download asks for; by default the ones -hf pulls without a draft type
static std::vector<std::string> parse_sidecars(const json & body) {
    std::vector<std::string> defaults;
    for (const auto & s : common_download_sidecars()) {
        if (!s.draft) {
            defaults.emplace_back(s.name);
        }
    }
    std::vector<std::string> sidecars = json_value(body, "sidecars", defaults);
    for (const auto & kind : sidecars) {
        check_sidecar(kind);
    }
    return sidecars;
}

// the download options of a model with its sidecars, the plan a removal purges partials from
static common_download_opts sidecar_download_opts(const common_params & params, const std::vector<std::string> & sidecars) {
    common_download_opts opts;
    opts.bearer_token = params.hf_token;
    for (const auto & kind : sidecars) {
        common_download_opts_add_sidecar(opts, kind);
    }
    return opts;
}

// the HF repo a model resolves from: a preset names its own, a cached model is
// listed under it, and a local file or a models dir entry has none
static std::string model_hf_repo(const server_model_meta & meta) {
    std::string hf_repo;
    if (meta.preset.get_option("LLAMA_ARG_HF_REPO", hf_repo) && !hf_repo.empty()) {
        return hf_repo;
    }
    return meta.source == SERVER_MODEL_SOURCE_CACHE ? meta.name : "";
}

// the sidecar kinds of a HF repo present on disk, as the offline plan resolves them
static json cached_sidecars(const std::string & hf_repo) {
    common_params_model model;
    model.hf_repo = hf_repo;

    common_download_opts opts;
    opts.offline = true;
    for (const auto & s : common_download_sidecars()) {
        opts.*s.opt = true;
    }

    return common_download_plan_sidecars(common_download_get_hf_plan(model, opts));
}

// replace any inherited value of `key` in a child environment
static void set_child_env(std::vector<std::string> & env, const std::string & key, const std::string & value) {
    env.erase(std::remove_if(env.begin(), env.end(), [&](const std::string & e) {
        return e.rfind(key + "=", 0) == 0;
    }), env.end());
    env.push_back(key + "=" + value);
}

// divide a positive MiB env budget across the replica bound: unset and non-positive
// values (-1 no limit, 0 disable) pass through untouched, results floor with a
// minimum of 1 so a small budget never collapses to 0
static void scale_child_env_mib(std::vector<std::string> & env, const std::string & key, int bound) {
    if (bound <= 1) {
        return;
    }
    for (auto & e : env) {
        if (e.rfind(key + "=", 0) != 0) {
            continue;
        }
        const int val = server_parse_int_or(e.substr(key.size() + 1), 0);
        if (val <= 0) {
            continue;
        }
        e = key + "=" + std::to_string(std::max(1, val / bound));
        return;
    }
}

// same division for a CLI arg value, which the child parse applies over the env
static void scale_child_arg_mib(std::vector<std::string> & args, const std::string & key, int bound) {
    if (bound <= 1) {
        return;
    }
    for (size_t i = 0; i + 1 < args.size(); i++) {
        if (args[i] != key) {
            continue;
        }
        const int val = server_parse_int_or(args[i + 1], 0);
        if (val <= 0) {
            continue;
        }
        args[i + 1] = std::to_string(std::max(1, val / bound));
        return;
    }
}


// ack budget of a dispatched kv-resize: bounded wait, then bounded resends of the command
static constexpr int64_t KV_RESIZE_ACK_TIMEOUT_MS  = 15000;
static constexpr int64_t KV_RESIZE_RETRY_MS        = 3000;
static constexpr int64_t KV_DEGRADED_LOG_INTERVAL  = 60000; // rate-limit repeated degraded warnings to once per minute
static constexpr int     KV_RESIZE_MAX_RETRIES      = 3;
// a deferred report is liveness only: it extends the ack wait once per generation
static constexpr int64_t KV_RESIZE_DEFERRED_LIVENESS_MS = 30000;

// LLAMA_SERVER_DEBUG_KV_NO_ACK_N is "<name>:<n>", 0 when unset or malformed
static int kv_noack_n_budget(const std::string & name) {
    const std::string val = common_get_env("LLAMA_SERVER_DEBUG_KV_NO_ACK_N");
    const size_t colon = val.rfind(':');
    if (colon == std::string::npos || val.substr(0, colon) != name) {
        return 0;
    }
    return server_parse_int_or(val.substr(colon + 1), 0);
}

// LLAMA_SERVER_DEBUG_KV_REORDER_GEN is the generation LLAMA_SERVER_DEBUG_KV_REORDER holds back;
// inert when unset or malformed, and never throws
static bool kv_reorder_gen_armed(int64_t generation) {
    if (generation < 0) {
        return false;
    }
    const std::string gen = common_get_env("LLAMA_SERVER_DEBUG_KV_REORDER_GEN");
    return !gen.empty() && (int64_t) server_parse_int_or(gen, -1) == generation;
}

// one replica's share of the aggregate budget: floor division, a share below 1 MiB
// disables the replica instead of rounding up past the aggregate
static int32_t kv_share_mib(int64_t budget_mib, size_t population) {
    if (budget_mib <= 0 || population == 0) {
        return 0;
    }
    const int64_t share = budget_mib / (int64_t) population;
    return share < 1 ? 0 : (int32_t) share;
}

// the aggregate RAM cache budget is one configured value over all models and replicas;
// presets that disagree keep the static per-spawn division, warned once
bool server_models::kv_aggregate_mode() {
    int64_t budget = -1;
    bool mismatch = false;
    for (const auto & [name, inst] : mapping) {
        std::string val;
        if (!inst.meta.preset.get_option("LLAMA_ARG_CACHE_RAM", val)) {
            val = common_get_env("LLAMA_ARG_CACHE_RAM");
        }
        const int64_t mib = server_parse_int_or(val, 0);
        if (budget < 0) {
            budget = mib;
        } else if (budget != mib) {
            mismatch = true;
            break;
        }
    }
    if (mismatch && !kv_budget_warned) {
        kv_budget_warned = true;
        SRV_WRN("%s", "persistent-KV: model presets disagree on the RAM cache budget, keeping the static per-spawn division\n");
    }
    kv_budget_mib = (!mismatch && budget > 0) ? budget : 0;
    return kv_budget_mib > 0;
}

// dispatch one resize command: the generation is monotonic per replica, the child ignores
// a stale one; a resend re-pushes the in-flight command after a lost-command window
void server_models::kv_send_resize(const std::string & name, int replica_id, int32_t limit_mib, bool resend) {
    auto it = mapping.find(name);
    if (it == mapping.end() || replica_id < 0 || replica_id >= (int) it->second.replicas.size()) {
        return;
    }
    auto & rep = it->second.replicas[replica_id];
    // test seam: the command is never delivered but the pending bookkeeping stays set,
    // exactly like a genuine lost command
    if (common_get_env("LLAMA_SERVER_DEBUG_KV_DROP") == name) {
        SRV_INF("kv_seam: replica %s event=command_dropped gen_pending=%lld limit_mib=%d\n",
                server_replica_key(name, replica_id).c_str(), (long long) rep.kv_gen_pending, limit_mib);
        if (rep.kv_gen_pending == -1) {
            rep.kv_gen_sent += 1; // -1 -> 0
            rep.kv_gen_pending = rep.kv_gen_sent;
            rep.kv_limit_mib   = limit_mib;
        }
        return;
    }
    if (rep.kv_gen_pending != -1) {
        if (resend && rep.kv_limit_mib == limit_mib) {
            // resend the same pending command without incrementing generation
            SRV_INF("kv_seam: replica %s event=resize_resent gen=%lld limit_mib=%d\n",
                    server_replica_key(name, replica_id).c_str(), (long long) rep.kv_gen_pending, limit_mib);
            monitor->kv_resize(name, replica_id, rep.kv_gen_pending, limit_mib);
            return;
        }
        if (!resend && rep.kv_limit_mib == limit_mib) {
            return; // the same limit is already in flight
        }
    }
    rep.kv_gen_sent += 1; // -1 -> 0
    rep.kv_gen_pending = rep.kv_gen_sent;
    rep.kv_limit_mib   = limit_mib;
    // a new generation re-arms the seam budgets, a resend keeps the current ones
    rep.kv_noack_n_left = kv_noack_n_budget(name);
    rep.kv_deferred_ms  = 0;
    monitor->kv_resize(name, replica_id, rep.kv_gen_sent, limit_mib);
}

// recompute the shares of the live population and dispatch the changes; a LOADING replica
// without a child yet takes its cap from the spawn args instead
void server_models::kv_reconcile() {
    if (!kv_aggregate_mode()) {
        return;
    }
    size_t population = 0;
    for (const auto & [name, inst] : mapping) {
        for (const auto & rep : inst.replicas) {
            if (rep.is_running()) {
                population++;
            }
        }
    }
    const int32_t share = kv_share_mib(kv_budget_mib, population);
    for (const auto & [name, inst] : mapping) {
        for (const auto & rep : inst.replicas) {
            if (!rep.is_running() || rep.subproc == nullptr || rep.kv_limit_mib == share) {
                continue;
            }
            kv_send_resize(name, rep.id, share, false);
        }
    }
}


// owner-mandated admission ordering: propose the share of the new population, request the
// reductions from the replicas above it, wait for the applied acks, and only then let the
// caller spawn. A reduction that is deferred, rejected or timed out defers the admission:
// the previous committed caps are retained, the replica is marked degraded and the throw
// keeps the request queued, the aggregate is never temporarily overcommitted.
int32_t server_models::kv_admit(const std::string & name, int replica_id, std::unique_lock<std::mutex> & lk, int64_t queue_deadline_ms) {
    auto it = mapping.find(name);
    if (it == mapping.end()) {
        return 0;
    }
    if (!kv_aggregate_mode()) {
        return -1;
    }
    auto & rep = it->second.replicas[replica_id];
    // a configured queue timeout also bounds the admission waits below
    auto bounded = [&](int64_t ms) {
        return queue_deadline_ms > 0 ? (std::min)(ms, queue_deadline_ms) : ms;
    };
    // the conservative cap of a replica: the larger of the cap it was last told to use
    // and the cap it reported, so an unacked reduction never looks like freed capacity
    auto kv_cur_cap = [](const replica_t & o) {
        return o.kv_cap_reported ? (std::max)(o.kv_committed_mib, o.kv_limit_mib) : o.kv_limit_mib;
    };
    const int64_t ack_base = ggml_time_ms();
    int32_t share = 0;
    // revalidation loop: a concurrent admission can supersede the dispatched command with
    // a different target, and its ack then satisfies this thread's stale share check, so
    // the share is recomputed once the wait is done and the admission redone if it moved
    for (;;) {
        size_t population = 0; // the new replica is LOADING already, it counts
        for (const auto & [oname, oinst] : mapping) {
            for (const auto & o : oinst.replicas) {
                if (o.is_running()) {
                    population++;
                }
            }
        }
        share = kv_share_mib(kv_budget_mib, population);
        rep.kv_limit_mib = share; // the spawn cap equals the reserved share
        std::vector<std::pair<std::string, int>> required;
        std::vector<std::pair<std::string, int>> degraded_members;
        for (auto & [oname, oinst] : mapping) {
            for (auto & o : oinst.replicas) {
                if (!o.is_running() || (oname == name && o.id == replica_id)) {
                    continue;
                }
                if (o.subproc == nullptr) {
                    // LOADING without a child yet: no command can reach it and the spawn
                    // reads kv_limit_mib under this same lock, so lower it in place
                    if (o.kv_limit_mib > share) {
                        o.kv_limit_mib = share;
                    }
                    continue;
                }
                if (kv_cur_cap(o) > share) {
                    kv_send_resize(oname, o.id, share, false);
                    required.push_back({ oname, o.id });
                    if (o.kv_degraded) {
                        degraded_members.push_back({ oname, o.id });
                    }
                } else if (!o.kv_cap_reported && o.kv_gen_pending != -1) {
                    // unreported replica with an unacked reduction in flight: kv_limit_mib
                    // is the dispatched target, not the physical cap, so the capacity is
                    // not known to be freed; wait for the ack instead of trusting it
                    required.push_back({ oname, o.id });
                } else if (o.kv_degraded) {
                    // degraded but not in the required set: its cap is already <= share,
                    // so the reduction was resolved but the degraded flag was not cleared
                    // by a previous recovery path; include it to clear the flag
                    degraded_members.push_back({ oname, o.id });
                }
            }
        }
        if (!degraded_members.empty()) {
            // a degraded member means a prior reduction never landed: resend the identical
            // logical operation (same generation) and wait for recovery; every recovery path
            // (applied ack, replica exit, load transition) notifies cv, so recovery is
            // event-driven; bounded wait keeps queue timeout and cancellation working
            auto rec_deadline = [&]() {
                int64_t extra = 0;
                for (const auto & [oname, orid] : degraded_members) {
                    auto oit = mapping.find(oname);
                    if (oit == mapping.end() || orid < 0 || orid >= (int) oit->second.replicas.size()) {
                        continue;
                    }
                    extra = (std::max)(extra, oit->second.replicas[orid].kv_deferred_ms);
                }
                return bounded(ack_base + KV_RESIZE_ACK_TIMEOUT_MS + extra);
            };
            int rec_retries = 0;
            int64_t last_rec_send = ggml_time_ms();
            while (true) {
                bool all_recovered = true;
                for (const auto & [oname, orid] : degraded_members) {
                    auto oit = mapping.find(oname);
                    if (oit == mapping.end() || orid < 0 || orid >= (int) oit->second.replicas.size()) {
                        continue; // replica gone, its capacity freed
                    }
                    const auto & o = oit->second.replicas[orid];
                    if (o.is_running() && (!o.kv_cap_reported || kv_cur_cap(o) > share)) {
                        all_recovered = false;
                        break;
                    }
                }
                if (all_recovered) {
                    for (const auto & [oname, orid] : degraded_members) {
                        auto oit = mapping.find(oname);
                        if (oit != mapping.end() && orid >= 0 && orid < (int) oit->second.replicas.size()) {
                            oit->second.replicas[orid].kv_degraded = false;
                            oit->second.replicas[orid].kv_degraded_log_ms = 0;
                        }
                    }
                    SRV_INF("kv_admit: model %s replica %d degraded members recovered\n", name.c_str(), replica_id);
                    break;
                }
                const int64_t now = ggml_time_ms();
                if (now >= rec_deadline()) {
                    throw std::runtime_error("persistent-KV degraded members not recovered, admission deferred");
                }
                // resend the identical logical operation to trigger recovery
                if (rec_retries < KV_RESIZE_MAX_RETRIES && now - last_rec_send >= KV_RESIZE_RETRY_MS) {
                    rec_retries++;
                    last_rec_send = now;
                    for (const auto & [oname, orid] : degraded_members) {
                        auto oit = mapping.find(oname);
                        if (oit != mapping.end() && orid >= 0 && orid < (int) oit->second.replicas.size()) {
                            auto & o = oit->second.replicas[orid];
                            if (o.is_running() && (!o.kv_cap_reported || kv_cur_cap(o) > share)) {
                                kv_send_resize(oname, orid, share, true); // resend same generation
                            }
                        }
                    }
                }
                cv.wait_for(lk, std::chrono::milliseconds((std::min)(rec_deadline() - now, (int64_t) 200)));
            }
        }
        auto acked = [&](const std::string & oname, int orid) {
            auto oit = mapping.find(oname);
            if (oit == mapping.end() || orid < 0 || orid >= (int) oit->second.replicas.size()) {
                return true; // the replica is gone, its capacity is freed
            }
            const auto & o = oit->second.replicas[orid];
            if (!o.is_running()) {
                return true; // it exited while we waited, the reconcile recomputes the shares
            }
            return o.kv_cap_reported && o.kv_committed_mib <= share && o.kv_gen_pending == -1;
        };
        // a deferred report extends the wait by what it granted, capped per generation
        auto ack_deadline = [&]() {
            int64_t extra = 0;
            for (const auto & [oname, orid] : required) {
                auto oit = mapping.find(oname);
                if (oit == mapping.end() || orid < 0 || orid >= (int) oit->second.replicas.size()) {
                    continue;
                }
                extra = (std::max)(extra, oit->second.replicas[orid].kv_deferred_ms);
            }
            return bounded(ack_base + KV_RESIZE_ACK_TIMEOUT_MS + extra);
        };
        int retries = 0;
        int64_t last_send = ack_base;
        int32_t next_share = share;
        while (true) {
            bool done = true;
            for (const auto & [oname, orid] : required) {
                if (!acked(oname, orid)) {
                    done = false;
                    break;
                }
            }
            if (done) {
                // the wait released the lock; a changed share means the dispatched caps
                // are stale, redo the admission with the fresh population
                size_t population2 = 0;
                for (const auto & [oname, oinst] : mapping) {
                    for (const auto & o : oinst.replicas) {
                        if (o.is_running()) {
                            population2++;
                        }
                    }
                }
                const int32_t share2 = kv_share_mib(kv_budget_mib, population2);
                if (share2 == share) {
                    for (const auto & [oname, orid] : required) {
                        auto oit = mapping.find(oname);
                        if (oit != mapping.end() && orid >= 0 && orid < (int) oit->second.replicas.size()) {
                            oit->second.replicas[orid].kv_degraded = false;
                        }
                    }
                    return share;
                }
                // sustained population churn must not outlive the configured deadline
                if (ggml_time_ms() >= ack_deadline()) {
                    throw std::runtime_error("persistent-KV budget admission churned past its deadline, admission deferred");
                }
                next_share = share2;
                break;
            }
            const int64_t now = ggml_time_ms();
            const int64_t deadline = ack_deadline();
            if (now >= deadline) {
                std::string degraded_list;
                for (const auto & [oname, orid] : required) {
                    auto oit = mapping.find(oname);
                    if (oit != mapping.end() && orid >= 0 && orid < (int) oit->second.replicas.size()
                            && oit->second.replicas[orid].is_running()) {
                        auto & o = oit->second.replicas[orid];
                        o.kv_degraded = true;
                        degraded_list += (degraded_list.empty() ? "" : ", ") + server_replica_key(oname, orid);
                        const int64_t now_ms = ggml_time_ms();
                        if (now_ms - o.kv_degraded_log_ms >= KV_DEGRADED_LOG_INTERVAL) {
                            o.kv_degraded_log_ms = now_ms;
                            SRV_WRN("kv_admit: replica %s timed out, state=%s requested=%dMiB confirmed=%dMiB gen_sent=%lld gen_pending=%lld elapsed=%lldms retries=%d deferred=yes action=mark_degraded\n",
                                    server_replica_key(oname, orid).c_str(),
                                    o.is_running() ? "running" : "not_running",
                                    share, o.kv_committed_mib,
                                    (long long) o.kv_gen_sent, (long long) o.kv_gen_pending,
                                    (long long) (now - ack_base),
                                    retries);
                        }
                    }
                }
                throw std::runtime_error("persistent-KV budget reduction of model '" + name + "' was not acknowledged, admission deferred: " + degraded_list);
            }
            cv.wait_for(lk, std::chrono::milliseconds((std::min)(deadline - now, KV_RESIZE_RETRY_MS)));
            // a lost command never acks: resend the in-flight ones a bounded number of times
            if (retries < KV_RESIZE_MAX_RETRIES && ggml_time_ms() - last_send >= KV_RESIZE_RETRY_MS) {
                retries++;
                last_send = ggml_time_ms();
                for (const auto & [oname, orid] : required) {
                    if (!acked(oname, orid)) {
                        kv_send_resize(oname, orid, share, true);
                    }
                }
            }
        }
        share = next_share;
    }
}


// any replica of the model is up
bool server_models::instance_running(const server_models::instance_t & inst) {
    for (const auto & rep : inst.replicas) {
        if (rep.is_running()) {
            return true;
        }
    }
    return false;
}

static bool instance_evicted(const server_models::instance_t & inst) {
    for (const auto & rep : inst.replicas) {
        if (rep.evicted) {
            return true;
        }
    }
    return false;
}

// status of replica 0, the download child slot
static server_model_status replicas_download_status(const std::vector<replica_t> & replicas) {
    return replicas.empty() ? SERVER_MODEL_STATUS_UNLOADED : replicas[0].status;
}

server_model_status server_models::instance_download_status(const server_models::instance_t & inst) {
    return replicas_download_status(inst.replicas);
}

// where the unfinished downloads are remembered, inside the model cache
static std::string unfinished_downloads_path() {
    return hf_cache::get_cache_path() + "/unfinished-downloads.json";
}

void server_unfinished_downloads::load() {
    std::ifstream in(unfinished_downloads_path());
    if (!in) {
        return;
    }
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::lock_guard<std::mutex> lk(mutex);
    try {
        json data = json::parse(raw);
        for (const auto & d : data.value("downloads", json::array())) {
            server_unfinished_download download;
            download.model    = json_value(d, "model", std::string());
            download.sidecars = json_value(d, "sidecars", std::vector<std::string>());
            for (const auto & p : d.value("partials", json::array())) {
                download.partials.push_back({ json_value(p, "kind", std::string()), json_value(p, "path", std::string()) });
            }
            if (!download.model.empty()) {
                downloads.push_back(std::move(download));
            }
        }
    } catch (const std::exception & e) {
        LOG_WRN("failed to read unfinished downloads: %s\n", e.what());
    }
}

void server_unfinished_downloads::save() {
    json data;
    data["downloads"] = json::array();
    for (const auto & d : downloads) {
        json partials = json::array();
        for (const auto & p : d.partials) {
            partials.push_back({ {"kind", p.kind}, {"path", p.path} });
        }
        data["downloads"].push_back({ {"model", d.model}, {"sidecars", d.sidecars}, {"partials", partials} });
    }
    try {
        fs_write_atomic(unfinished_downloads_path(), data.dump());
    } catch (const std::exception & e) {
        LOG_WRN("failed to record unfinished downloads: %s\n", e.what());
    }
}

void server_unfinished_downloads::delete_partials(const std::vector<common_download_partial> & parts) {
    for (const auto & p : parts) {
        const bool shared = std::any_of(downloads.begin(), downloads.end(), [&](const server_unfinished_download & d) {
            return std::any_of(d.partials.begin(), d.partials.end(), [&](const common_download_partial & q) {
                return q.path == p.path;
            });
        });
        if (shared) {
            continue;
        }
        std::error_code ec;
        std::filesystem::remove(p.path, ec);
    }
}

void server_unfinished_downloads::add(const server_unfinished_download & download) {
    std::lock_guard<std::mutex> lk(mutex);
    std::vector<common_download_partial> stale;
    auto it = std::find_if(downloads.begin(), downloads.end(), [&](const auto & d) { return d.model == download.model; });
    if (it != downloads.end()) {
        stale = std::move(it->partials);
        *it = download;
    } else {
        downloads.push_back(download);
    }
    save();
    delete_partials(stale);
}

void server_unfinished_downloads::forget(const std::string & model) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = std::find_if(downloads.begin(), downloads.end(), [&](const auto & d) { return d.model == model; });
    if (it != downloads.end()) {
        downloads.erase(it);
        save();
    }
}

bool server_unfinished_downloads::remove(const std::string & model) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = std::find_if(downloads.begin(), downloads.end(), [&](const auto & d) { return d.model == model; });
    if (it == downloads.end()) {
        return false;
    }
    auto partials = std::move(it->partials);
    downloads.erase(it);
    save();
    delete_partials(partials);
    return true;
}

bool server_unfinished_downloads::remove_sidecar(const std::string & model, const std::string & kind) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = std::find_if(downloads.begin(), downloads.end(), [&](const auto & d) { return d.model == model; });
    if (it == downloads.end() || !has_sidecar(it->sidecars, kind)) {
        return false;
    }
    it->sidecars.erase(std::remove(it->sidecars.begin(), it->sidecars.end(), kind), it->sidecars.end());

    std::vector<common_download_partial> dropped;
    auto & partials = it->partials;
    auto pos = std::stable_partition(partials.begin(), partials.end(), [&](const common_download_partial & p) {
        return p.kind != kind;
    });
    dropped.assign(pos, partials.end());
    partials.erase(pos, partials.end());

    save();
    delete_partials(dropped);
    return true;
}

std::vector<server_unfinished_download> server_unfinished_downloads::get_all() {
    std::lock_guard<std::mutex> lk(mutex);
    return downloads;
}

std::vector<server_unfinished_download> server_models::unfinished_downloads_get() {
    return unfinished_downloads.get_all();
}

void server_models::unfinished_downloads_remove(const std::string & name) {
    // under the lock, so a download of the same tag cannot start while its files go
    std::lock_guard<std::mutex> lk(mutex);
    if (mapping.find(name) != mapping.end()) {
        throw std::invalid_argument("model '" + name + "' is downloading");
    }
    // a name with no record is no model: its files belong to the cached tags of the repo
    if (!unfinished_downloads.remove(name)) {
        throw std::runtime_error("model name=" + name + " is not found");
    }
    bool ok = common_download_remove(name);
    SRV_INF("removing unfinished download name=%s (%s)\n", name.c_str(), ok ? "succeeded" : "nothing cached");
    // other clients still list it as a paused download
    notify_sse("model_remove", name, {});
}

bool server_models::remove_sidecar(const std::string & name, const std::string & kind) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end() && (instance_running(it->second) || instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADING)) {
        throw std::invalid_argument("model '" + name + "' is in use, unload it first");
    }
    // a sidecar that only ever landed as a partial is still something removed
    bool ok = unfinished_downloads.remove_sidecar(name, kind);
    ok = common_download_remove_sidecars(name, sidecar_download_opts(base_params, { kind })) || ok;
    SRV_INF("removing sidecar %s of model name=%s (%s)\n", kind.c_str(), name.c_str(), ok ? "succeeded" : "nothing cached");
    return ok;
}

void server_models::notify_sse(const std::string & event, const std::string & model_id, const json & data) {
    sse.notify(event, model_id, data);
}

void server_models::load_models() {
    // Phase 1: load presets from all sources - pure I/O, no lock needed
    // 1. cached models
    common_presets cached_models = ctx_preset.load_from_cache();
    SRV_TRC("Loaded %zu cached model presets from %s\n", cached_models.size(), hf_cache::get_cache_path().c_str());
    // 2. local models from --models-dir
    common_presets local_models;
    if (!base_params.models_dir.empty()) {
        local_models = ctx_preset.load_from_models_dir(base_params.models_dir);
        SRV_TRC("Loaded %zu local model presets from %s\n", local_models.size(), base_params.models_dir.c_str());
    }
    // 3. custom-path models from presets
    common_preset global = {};
    common_presets custom_presets = {};
    if (!base_params.models_preset.empty()) {
        custom_presets = ctx_preset.load_from_ini(base_params.models_preset, global);
        SRV_TRC("Loaded %zu custom model presets from %s\n", custom_presets.size(), base_params.models_preset.c_str());
    }

    // the [*] dupe enabler keys do not enable duplication: strip them so per-model config stays distinguishable
    {
        bool stripped = false;
        for (auto it = global.options.begin(); it != global.options.end(); ) {
            const std::string env = it->first.env ? it->first.env : "";
            if (env == "LLAMA_ARG_MODEL_DUPE_MAX" || env == "LLAMA_ARG_MODEL_DUPE_DEVICE") {
                it = global.options.erase(it);
                stripped = true;
            } else {
                ++it;
            }
        }
        if (stripped) {
            SRV_WRN("%s", "ignoring the LLAMA_ARG_MODEL_DUPE_MAX and LLAMA_ARG_MODEL_DUPE_DEVICE keys of the global preset section: duplication is enabled per model by these keys in the model's section\n");
        }
    }

    // the router-side dupe keys are read from the CLI/env only: a preset value is a silent no-op
    {
        static const std::set<std::string> router_side = {
            "LLAMA_ARG_MODEL_DUPE_MIN",         "LLAMA_ARG_MODEL_DUPE_AFFINITY",
            "LLAMA_ARG_MODEL_DUPE_EVICTION",    "LLAMA_ARG_MODEL_DUPE_SESSION_HEADER",
            "LLAMA_ARG_MODEL_DUPE_AFFINITY_TTL","LLAMA_ARG_MODEL_DUPE_CPU_RANGE",
            "LLAMA_ARG_MODEL_DUPE_CPU_RANGE_BATCH",
        };
        std::vector<std::string> hits;
        auto scan = [&hits](const std::string & section, const common_preset & p) {
            for (const auto & opt : p.options) {
                const std::string env = opt.first.env ? opt.first.env : "";
                if (router_side.count(env) > 0) {
                    hits.push_back(section + ":" + env);
                }
            }
        };
        scan("[*]", global);
        for (const auto & kv : custom_presets) {
            scan(kv.first.c_str(), kv.second);
        }
        for (const auto & kv : local_models) {
            scan(kv.first.c_str(), kv.second);
        }
        if (!hits.empty()) {
            std::string joined;
            for (size_t i = 0; i < hits.size(); i++) {
                joined += (i ? ", " : "") + hits[i];
            }
            SRV_WRN("ignoring router-side dupe keys in preset sections (%s): these keys are read from the CLI/env only\n", joined.c_str());
        }
    }

    // KV coordination validation: every surface visible pre-cascade, provenance attributed
    {
        std::vector<kv_affinity_surface> kv_surfaces;
        auto add_from = [&kv_surfaces](const common_preset & p, const std::string & src, const char * env, const char * param) {
            std::string val;
            if (p.get_option(env, val) && !val.empty()) { kv_surfaces.push_back({src, param, val}); }
        };
        static const std::pair<const char *, const char *> envs[] = {
            {"LLAMA_ARG_CPU_RANGE", "CPU_RANGE"}, {"LLAMA_ARG_CPU_MASK", "CPU_MASK"},
            {"LLAMA_ARG_CPU_RANGE_BATCH", "CPU_RANGE_BATCH"}, {"LLAMA_ARG_CPU_MASK_BATCH", "CPU_MASK_BATCH"}};
        for (const auto & ep : envs) add_from(base_preset, ".env", ep.first, ep.second);
        if (!base_params.model_dupe_cpu_range.empty()) kv_surfaces.push_back({".env", "CPU_RANGE", base_params.model_dupe_cpu_range});
        if (!base_params.model_dupe_cpu_range_batch.empty()) kv_surfaces.push_back({".env", "CPU_RANGE_BATCH", base_params.model_dupe_cpu_range_batch});
        std::vector<std::pair<std::string, const common_preset *>> secs;
        for (const auto & kv : custom_presets) secs.push_back({kv.first, &kv.second});
        std::sort(secs.begin(), secs.end(), [](const auto & a, const auto & b) { return a.first < b.first; });
        for (const auto & sec : secs) {
            const std::string src = "router definition \"" + sec.first + "\"";
            for (const auto & ep : envs) add_from(*sec.second, src, ep.first, ep.second);
        }
        for (const auto & ep : envs) add_from(global, "router definition \"[*]\"", ep.first, ep.second);
        server_validate_kv_config(base_params, kv_surfaces);
        server_kv_warn_no_affinity(base_params, kv_surfaces);
    }

    // cascade, apply global preset first
    cached_models  = ctx_preset.cascade(global, cached_models);
    local_models   = ctx_preset.cascade(global, local_models);
    custom_presets = ctx_preset.cascade(global, custom_presets);

    // note: if a model exists in both cached and local, local takes precedence
    common_presets final_presets;
    std::unordered_map<std::string, server_model_source> source_map;
    for (const auto & [name, preset] : cached_models) {
        final_presets[name] = preset;
        source_map[name] = SERVER_MODEL_SOURCE_CACHE;
    }
    for (const auto & [name, preset] : local_models)  {
        final_presets[name] = preset;
        source_map[name] = SERVER_MODEL_SOURCE_MODELS_DIR;
    }
    for (const auto & [name, custom] : custom_presets) {
        if (final_presets.find(name) != final_presets.end()) {
            final_presets[name].merge(custom);
        } else {
            final_presets[name] = custom;
        }
        source_map[name] = SERVER_MODEL_SOURCE_PRESET;
    }

    // the model's own device before the overlay, for the dupe device list validation
    std::map<std::string, std::string> own_devices;
    for (const auto & [name, preset] : final_presets) {
        std::string dev;
        if (preset.get_option("LLAMA_ARG_DEVICE", dev) && !dev.empty()) {
            own_devices[name] = dev;
        }
    }

    // overlay router's own CLI args on top of every model preset so that
    // e.g. `llama-server --temp 0` is honoured by all child processes
    for (auto & [name, preset] : final_presets) {
        preset.merge(base_preset);
    }

    auto get_source = [&](const std::string & name) {
        return source_map.count(name) ? source_map.at(name) : SERVER_MODEL_SOURCE_PRESET;
    };

    // hide cache models whose resolved file is already used by a preset with dedup-cache-models enabled
    std::set<std::string> hidden_models;
    {
        std::set<std::string> preset_paths;
        auto add_hf_path = [&preset_paths](const common_preset & preset, const char * repo_key, const char * file_key) {
            std::string hf_repo;
            if (!preset.get_option(repo_key, hf_repo) || hf_repo.empty()) {
                return;
            }
            std::string hf_file;
            preset.get_option(file_key, hf_file);
            std::string path = common_download_resolve_path(hf_repo, hf_file);
            if (!path.empty()) {
                preset_paths.insert(path);
            }
        };
        for (const auto & [name, preset] : custom_presets) {
            std::string val;
            if (!preset.get_option(COMMON_ARG_PRESET_DEDUP_CACHE_MODELS, val) || !common_arg_utils::is_truthy(val)) {
                continue;
            }
            add_hf_path(preset, "LLAMA_ARG_HF_REPO", "LLAMA_ARG_HF_FILE");
            add_hf_path(preset, "LLAMA_ARG_SPEC_DRAFT_HF_REPO", "LLAMA_ARG_SPEC_DRAFT_MODEL");
        }
        if (!preset_paths.empty()) {
            for (const auto & [name, preset] : cached_models) {
                if (get_source(name) != SERVER_MODEL_SOURCE_CACHE) {
                    continue; // merged with another source, not a pure cache entry
                }
                std::string path = common_download_resolve_path(name);
                if (!path.empty() && preset_paths.count(path)) {
                    SRV_INF("hiding cache model name=%s (deduplicated by a preset)\n", name.c_str());
                    hidden_models.insert(name);
                }
            }
        }
    }

    // Helpers that read `mapping` - must be called while holding the lock.
    auto join_set = [](const std::set<std::string> & s) {
        std::string result;
        for (const auto & v : s) {
            if (!result.empty()) result += ", ";
            result += v;
        }
        return result;
    };
    auto log_available_models = [&]() {
        SRV_INF("Available models (%zu):\n", mapping.size());
        if (mapping.empty()) {
            SRV_INF("%s", "  no models found on the system (visit https://llama.app/models for suggestions)\n");
        } else {
            for (const auto & [name, inst] : mapping) {
                const std::string source = server_model_source_to_string(inst.meta.source);

                std::string info;
                if (!inst.meta.aliases.empty()) info += " (aliases: " + join_set(inst.meta.aliases) + ")";
                if (!inst.meta.tags.empty())    info += " [tags: "    + join_set(inst.meta.tags)    + "]";

                SRV_INF("  [%10s] %s%s\n", source.c_str(), name.c_str(), info.c_str());
            }
        }
    };
    auto apply_stop_timeout = [&]() {
        for (auto & [name, inst] : mapping) {
            std::string val;
            if (inst.meta.preset.get_option(COMMON_ARG_PRESET_STOP_TIMEOUT, val)) {
                try {
                    inst.meta.stop_timeout = std::stoi(val);
                } catch (...) {
                    SRV_WRN("invalid stop-timeout value '%s' for model '%s', using default %d seconds\n",
                        val.c_str(), name.c_str(), DEFAULT_STOP_TIMEOUT);
                    inst.meta.stop_timeout = DEFAULT_STOP_TIMEOUT;
                }
            }
        }
    };
    auto apply_hidden = [&]() {
        for (auto & [name, inst] : mapping) {
            inst.meta.hidden = hidden_models.count(name) > 0;
        }
    };
    // update_args() injects HOST/PORT/ALIAS/LOG_COLORS, so strip them before comparing presets
    auto preset_options_for_compare = [](common_preset p) {
        p.unset_option("LLAMA_ARG_HOST");
        p.unset_option("LLAMA_ARG_PORT");
        p.unset_option("LLAMA_ARG_ALIAS");
        p.unset_option("LLAMA_ARG_LOG_COLORS");
        return p.options;
    };

    // Phase 2: acquire the lock once for all mapping mutations.
    // We temporarily release it only when calling functions that acquire it internally (unload)
    std::unique_lock<std::mutex> lk(mutex);

    need_reload = false;
    bool is_first_load = mapping.empty();

    if (is_first_load) {
        // FIRST LOAD: add all models, then unlock for autoloading
        for (const auto & [name, preset] : final_presets) {
            server_model_meta meta;
            meta.source       = get_source(name);
            meta.preset       = preset;
            meta.name         = name;
            meta.stop_timeout = DEFAULT_STOP_TIMEOUT;
            auto own = own_devices.find(name);
            if (own != own_devices.end()) {
                meta.own_device = own->second;
            }
            add_model(std::move(meta));
        }
        apply_stop_timeout();
        apply_hidden();
        log_available_models();
        sched->measure_unmeasured(lk);

        // skipped on reload, see startup_models
        if (startup_models.has_value()) {
            std::vector<std::string> models_to_load;
            for (const auto & [name, inst] : mapping) {
                std::string val;
                if (inst.meta.preset.get_option(COMMON_ARG_PRESET_LOAD_ON_STARTUP, val) && common_arg_utils::is_truthy(val)) {
                    models_to_load.push_back(name);
                }
            }
            if ((int)models_to_load.size() > base_params.models_max) {
                throw std::runtime_error(string_format(
                    "number of models to load on startup (%zu) exceeds models_max (%d)",
                    models_to_load.size(), base_params.models_max));
            }

            // to be lazy-loaded after main() setup phase is completed
            startup_models = std::move(models_to_load);
        }

        lk.unlock();
    } else {
        // RELOAD: diff the new preset list against the current mapping and reconcile
        // note: a reloaded model keeps its per-model dupe fields (max, device list),
        // they are resolved only at startup; a restart is required to change them
        is_reloading = true;

        // find running models whose source was removed or whose preset changed
        std::vector<std::string> to_unload;
        for (const auto & [name, inst] : mapping) {
            if (!instance_running(inst)) continue;
            auto it = final_presets.find(name);
            if (it == final_presets.end()) {
                to_unload.push_back(name); // removed from source
            } else if (preset_options_for_compare(inst.meta.preset) != preset_options_for_compare(it->second)) {
                to_unload.push_back(name); // preset changed
            }
        }

        // unload() acquires the lock internally, so release before each call
        for (const auto & name : to_unload) {
            SRV_INF("(reload) unloading model name=%s (source updated or removed)\n", name.c_str());
            lk.unlock();
            unload(name);
            lk.lock();
        }

        // wait for all targeted models to reach UNLOADED; cv.wait handles unlock/relock
        cv.wait(lk, [&]() {
            for (const auto & name : to_unload) {
                auto it = mapping.find(name);
                if (it != mapping.end() && instance_running(it->second)) return false;
            }
            return true;
        });

        // erase models no longer in any source; a captured instance carries its resolved dupe
        // config over when the add loop re-adds the same name in this pass
        std::map<std::string, server_model_meta> erased;
        for (auto it = mapping.begin(); it != mapping.end(); ) {
            if (instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADING) {
                ++it; // download thread is still busy, skip
            } else if (instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADED) {
                // download finished, safe to erase
                erased[it->first] = it->second.meta;
                it = mapping.erase(it);
            } else if (it->second.meta.is_spawned() && (instance_running(it->second) || instance_evicted(it->second))) {
                ++it; // started by a spawn request, not from a source
            } else if (final_presets.find(it->first) == final_presets.end()) {
                SRV_INF("(reload) removing model name=%s (no longer in source)\n", it->first.c_str());
                erased[it->first] = it->second.meta;
                it = mapping.erase(it);
            } else {
                ++it;
            }
        }

        // update presets for non-running models still in source
        for (auto & [name, inst] : mapping) {
            if (instance_running(inst)) continue;
            auto it = final_presets.find(name);
            if (it == final_presets.end()) continue; // erased above

            if (preset_options_for_compare(inst.meta.preset) != preset_options_for_compare(it->second)) {
                // different args, different memory: measure again
                inst.memory = {};

                // carry the startup-resolved dupe config over: the old preset's keys win,
                // a key it did not have is removed, a restart is required to change them
                for (const auto * key : { "LLAMA_ARG_MODEL_DUPE_MAX", "LLAMA_ARG_MODEL_DUPE_DEVICE",
                        "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS", "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT" }) {
                    std::string val;
                    if (inst.meta.preset.get_option(key, val)) {
                        it->second.set_option(ctx_preset, key, val);
                    } else {
                        it->second.unset_option(key);
                    }
                }
            }
            inst.meta.preset = it->second;

            // the updated preset may carry a new staging cap, the write is idempotent
            server_write_staging_cap(inst.meta.preset);
            if (inst.meta.is_spawned()) {
                // a spawned model that exited and is in a source now, for ex. the -hf it downloaded
                inst.meta.source = get_source(name);
                for (auto & rep : inst.replicas) {
                    rep.spawn_cwd.clear();
                    rep.spawn_env.clear();
                }
                inst.shadow.reset();
            }

            // re-parse aliases, then validate against other models
            std::set<std::string> new_aliases;
            std::string alias_str;
            if (inst.meta.preset.get_option("LLAMA_ARG_ALIAS", alias_str) && !alias_str.empty()) {
                for (auto & alias : string_split<std::string>(alias_str, ',')) {
                    alias = string_strip(alias);
                    if (!alias.empty()) new_aliases.insert(alias);
                }
            }
            inst.meta.aliases.clear();
            for (const auto & alias : new_aliases) {
                bool conflict = false;
                for (const auto & [other_name, other_inst] : mapping) {
                    if (other_name == name) continue;
                    if (other_name == alias || other_inst.meta.aliases.count(alias)) {
                        SRV_WRN("(reload) alias '%s' for model '%s' conflicts with model '%s', skipping\n",
                            alias.c_str(), name.c_str(), other_name.c_str());
                        conflict = true;
                        break;
                    }
                }
                if (!conflict) inst.meta.aliases.insert(alias);
            }

            // re-parse tags
            inst.meta.tags.clear();
            std::string tags_str;
            if (inst.meta.preset.get_option("LLAMA_ARG_TAGS", tags_str) && !tags_str.empty()) {
                for (auto & tag : string_split<std::string>(tags_str, ',')) {
                    tag = string_strip(tag);
                    if (!tag.empty()) inst.meta.tags.insert(tag);
                }
            }

            for (auto & rep : inst.replicas) {
                rep.exit_code = 0; // clear failed state so the model can be reloaded
            }
            inst.meta.update_args(ctx_preset, bin_path, 0, inst.meta.args);
            inst.meta.update_caps(base_params);
        }

        // add models that are new in this reload, load-on-startup is not honored here since a
        // reload never spawns an instance
        for (const auto & [name, preset] : final_presets) {
            if (mapping.find(name) == mapping.end()) {
                server_model_meta meta;
                meta.source       = get_source(name);
                meta.preset       = preset;
                meta.name         = name;
                meta.stop_timeout = DEFAULT_STOP_TIMEOUT;
                auto own = own_devices.find(name);
                if (own != own_devices.end()) {
                    meta.own_device = own->second;
                }
                auto prev = erased.find(name);
                if (prev != erased.end()) {
                    // carry the startup-resolved dupe config over: the erased instance's
                    // preset keys win, a key it did not have is removed from the new preset
                    for (const auto * key : { "LLAMA_ARG_MODEL_DUPE_MAX", "LLAMA_ARG_MODEL_DUPE_DEVICE",
                            "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS", "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT" }) {
                        std::string val;
                        if (prev->second.preset.get_option(key, val)) {
                            meta.preset.set_option(ctx_preset, key, val);
                        } else {
                            meta.preset.unset_option(key);
                        }
                    }
                }
                add_model(std::move(meta));
            }
        }

        apply_stop_timeout();
        apply_hidden();
        sched->measure_unmeasured(lk);

        // clear reload flag under the lock, this releases the load() calls waiting on !is_reloading
        is_reloading = false;
        cv.notify_all();

        log_available_models();

        lk.unlock();

        notify_sse("models_reload", "*");
    }
}

void server_models::load_startup_models() {
    std::vector<std::string> to_load;
    {
        std::lock_guard<std::mutex> lk(mutex);
        if (!startup_models.has_value()) {
            return; // already drained
        }
        to_load = std::move(*startup_models);
        startup_models.reset();
    }
    for (const auto & name : to_load) {
        SRV_INF("(startup) loading model %s\n", name.c_str());
        load(name);
    }
}

bool server_models::has_model(const std::string & name) {
    std::lock_guard<std::mutex> lk(mutex);
    if (mapping.find(name) != mapping.end()) {
        return true;
    }
    for (const auto & [key, inst] : mapping) {
        if (inst.meta.aliases.count(name)) {
            return true;
        }
    }
    return false;
}

// aggregate the replica runtime state into the public view; caller must hold mutex
static server_model_view make_view(const server_models::instance_t & inst) {
    server_model_view view;
    view.meta     = inst.meta;
    view.memory   = inst.memory;
    view.replicas = inst.replicas;
    view.args     = inst.meta.args;

    size_t n_loaded = 0;
    for (const auto & rep : inst.replicas) {
        view.running = view.running || rep.is_running();
        if (rep.is_failed()) {
            view.failed    = true;
            view.exit_code = rep.exit_code;
        }
        if (rep.status == SERVER_MODEL_STATUS_LOADED || rep.status == SERVER_MODEL_STATUS_SLEEPING) {
            n_loaded++;
        }
    }

    // any replica loaded wins, then any loading, else the LRU-most replica's state
    if (n_loaded > 0) {
        view.status = SERVER_MODEL_STATUS_LOADED;
    } else {
        bool any_loading = false;
        int64_t lru_used = 0;
        view.status = SERVER_MODEL_STATUS_UNLOADED;
        for (const auto & rep : inst.replicas) {
            if (rep.status == SERVER_MODEL_STATUS_LOADING) {
                any_loading = true;
            }
            if (rep.status != SERVER_MODEL_STATUS_UNLOADED
                    && (view.status == SERVER_MODEL_STATUS_UNLOADED || rep.last_used < lru_used)) {
                view.status = rep.status;
                lru_used    = rep.last_used;
            }
        }
        if (any_loading) {
            view.status = SERVER_MODEL_STATUS_LOADING;
        }
    }

    // display args: a rendered replica arg set when there are several replicas (ports differ)
    if (inst.replicas.size() > 1) {
        for (const auto & rep : inst.replicas) {
            if (!rep.args.empty()) {
                view.args = rep.args;
                break;
            }
        }
    }

    for (const auto & rep : inst.replicas) {
        if (rep.is_ready_or_sleep() && !rep.loaded_info.is_null()) {
            view.loaded_info = rep.loaded_info;
            break;
        }
    }
    return view;
}

std::optional<server_model_view> server_models::get_view(const std::string & name) {
    std::unique_lock<std::mutex> lk(mutex);
    if (need_reload) {
        lk.unlock();
        load_models();
        lk.lock();
    }

    auto it = mapping.find(name);
    if (it == mapping.end()) {
        for (auto it2 = mapping.begin(); it2 != mapping.end(); ++it2) {
            if (it2->second.meta.aliases.count(name)) {
                it = it2;
                break;
            }
        }
    }
    if (it == mapping.end()) {
        return std::nullopt;
    }
    return make_view(it->second);
}

std::vector<server_model_view> server_models::get_all_views() {
    std::unique_lock<std::mutex> lk(mutex);
    if (need_reload) {
        lk.unlock();
        load_models();
        lk.lock();
    }

    std::vector<server_model_view> result;
    result.reserve(mapping.size());
    for (const auto & [name, inst] : mapping) {
        result.push_back(make_view(inst));
    }
    return result;
}

int server_models::load(const std::string & name) {
    return load(name, load_options{});
}

int server_models::load(const std::string & name, const load_options & opts) {
    // download children never use replicas: they run on replica 0
    if (opts.custom_meta.has_value()) {
        load_replica(name, 0, opts);
        return 0;
    }
    if (!has_model(name)) {
        throw std::runtime_error("model name=" + name + " is not found");
    }

    // first UNLOADED replica with a free device, subject to the placement rules
    int rid = -1;
    {
        std::unique_lock<std::mutex> lk(mutex);
        cv.wait(lk, [this]() { return !is_reloading; });
        auto & inst = mapping[name];
        std::vector<std::string> occupied;
        size_t n_loaded = 0;
        for (const auto & [other_name, other] : mapping) {
            for (const auto & r : other.replicas) {
                if (r.is_running() && !r.device.empty()) {
                    // a device list occupies every member card
                    for (const auto & dev : string_split<std::string>(r.device, ',')) {
                        occupied.push_back(dev);
                    }
                }
            }
        }
        for (const auto & [dev, key] : device_reservations) {
            occupied.push_back(dev);
        }
        for (const auto & r : inst.replicas) {
            if (r.is_running()) {
                n_loaded++;
            }
        }
        std::vector<int> excluded;
        for (const auto & r : inst.replicas) {
            if (sched->has_queue_entry(name, r.id)
                    || (r.last_exit_ms && ggml_time_ms() - r.last_exit_ms < 30000)) {
                excluded.push_back(r.id); // queued or recently crashed: back off, place elsewhere
            }
        }
        rid = server_place_replica(inst.replicas, occupied, std::max(1, inst.meta.dupe_max), n_loaded, excluded, inst.meta.own_device);
        if (rid < 0) {
            // nothing placeable: any UNLOADED replica, the spawn backstop checks devices
            for (const auto & r : inst.replicas) {
                if (r.status != SERVER_MODEL_STATUS_UNLOADED || stopping_models.count(server_replica_key(name, r.id))
                        || std::find(excluded.begin(), excluded.end(), r.id) != excluded.end()) {
                    continue;
                }
                rid = r.id;
                break;
            }
        }
    }
    if (rid < 0) {
        return -1;
    }
    load_replica(name, rid, opts);
    return rid;
}

// true when two device specs share a member, a device list included
static bool device_specs_collide(const std::string & a, const std::string & b) {
    for (const auto & x : string_split<std::string>(a, ',')) {
        for (const auto & y : string_split<std::string>(b, ',')) {
            if (x == y) {
                return true;
            }
        }
    }
    return false;
}

void server_models::load_replica(const std::string & name, int replica_id, const load_options & opts) {
    // the fake load time of a model; a download worker loads none
    if (debug_fake_timing && opts.role == SERVER_ROLE_INSTANCE) {
        // do not hold the mutex here, other requests must keep making progress
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }

    if (!opts.custom_meta.has_value()) {
        if (!has_model(name)) {
            throw std::runtime_error("model name=" + name + " is not found");
        }
    }

    // resolve the destination before memory admission: a pool replica is admitted against its
    // destination device, not against the unplaced state. the reservation and the memory charge
    // are held until the spawn lands or the admission is abandoned
    struct reservation_guard {
        server_models * models;
        std::string device;
        std::string key;
        bool        charged = false; // the memory estimate is committed at the recheck
        std::string charge_name;
        int         charge_rid = -1;
        ~reservation_guard() {
            if (charged) {
                models->release_admission_charge(charge_name, charge_rid);
            }
            if (!device.empty()) {
                models->release_device_reservation(device, key);
            }
        }
    } guard { this, {}, {}, false, {}, -1 };

    if (opts.role == SERVER_ROLE_INSTANCE && !opts.custom_meta.has_value()) {
        std::unique_lock<std::mutex> lk(mutex);
        cv.wait(lk, [this]() { return !is_reloading; });
        auto & inst = mapping[name];
        auto & rep_pre = inst.replicas[replica_id];
        if (rep_pre.status == SERVER_MODEL_STATUS_UNLOADED && replica_id > 0 && !inst.meta.dupe_devices.empty()) {
            std::string placed;
            // a claim-time reservation is consumed instead of re-selecting
            for (const auto & [dev, key] : device_reservations) {
                if (key == server_replica_key(name, replica_id)) {
                    placed = dev;
                    break;
                }
            }
            for (int attempt = 0; placed.empty(); attempt++) {
                std::vector<std::string> occupied;
                for (const auto & [other_name, other_inst] : mapping) {
                    for (const auto & other : other_inst.replicas) {
                        if (other.is_running() && !other.device.empty()) {
                            occupied.push_back(other.device);
                        }
                    }
                }
                for (const auto & [dev, key] : device_reservations) {
                    occupied.push_back(dev);
                }
                placed = server_pool_device_select(inst.meta.dupe_devices, occupied, rep_pre.device,
                        [&](const std::string & dev) { return sched->device_accommodates(name, dev); },
                        [&](const std::string & dev) { return sched->device_measurable(dev); });
                if (!placed.empty()) {
                    break;
                }
                // retry the selection once after an eviction attempt
                if (attempt > 0) {
                    break;
                }
                // the pool is exhausted: evict one replica holding a pool device above its warm
                // floor, wait for it to exit, then retry the selection
                const auto victim = sched->pick_victim_devices(lk, inst.meta.dupe_devices);
                if (victim.empty()) {
                    break;
                }
                SRV_INF("pool of model '%s' is exhausted, evicting replica %s to free a pool device\n",
                        name.c_str(), server_replica_key(victim.name, victim.replica_id).c_str());
                evict_replica(victim.name, victim.replica_id, victim.owner_hash);
                // bounded like the ownership-swap path: on timeout fall through to the throw
                const int64_t deadline = ggml_time_ms() + 30000;
                while (ggml_time_ms() < deadline) {
                    auto vit = mapping.find(victim.name);
                    if (vit != mapping.end() && !vit->second.replicas[victim.replica_id].is_running()) {
                        break;
                    }
                    cv.wait_for(lk, std::chrono::milliseconds(100));
                }
            }
            if (placed.empty()) {
                // the throw keeps the request queued for pool capacity instead of spawning
                // off-pool, the queue waiter retries on every state change
                throw std::runtime_error(string_format(
                        "model '%s' replica %d: all %zu pool device(s) are occupied, eligible capacity temporarily unavailable",
                        name.c_str(), replica_id, inst.meta.dupe_devices.size()));
            }
            rep_pre.device = placed;
            device_reservations[placed] = server_replica_key(name, replica_id);
            guard.device = placed;
            guard.key    = server_replica_key(name, replica_id);
        }
        lk.unlock();
    }

    if (opts.role == SERVER_ROLE_INSTANCE && !opts.custom_meta.has_value()) {
        sched->make_room(name, replica_id);
    }

    std::unique_lock<std::mutex> lk(mutex);
    // edge case: block until any in-progress reload has finished so we always load
    // against the freshest preset and a consistent mapping state
    cv.wait(lk, [this]() { return !is_reloading; });

    // a download over an existing entry is decided under the lock, so a load of the
    // same model cannot start in between: a paused download or an idle cached model
    // is downloaded again with its files kept, a download on its way and a running
    // model are refused, and a preset or local model is not a download
    if (opts.role == SERVER_ROLE_DOWNLOAD) {
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            if (instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADING) {
                throw std::invalid_argument("model '" + name + "' is already downloading");
            }
            if (instance_running(it->second)) {
                throw std::invalid_argument("model '" + name + "' is running, unload it first");
            }
            if (it->second.meta.source != SERVER_MODEL_SOURCE_CACHE) {
                throw std::invalid_argument("model '" + name + "' already exists");
            }
            SRV_INF("resuming download for model '%s'\n", name.c_str());
        }

        // two downloads writing the same partial would interleave their bytes
        for (const auto & d : unfinished_downloads.get_all()) {
            auto other = mapping.find(d.model);
            if (d.model == name || other == mapping.end() || instance_download_status(other->second) != SERVER_MODEL_STATUS_DOWNLOADING) {
                continue;
            }
            for (const auto & p : d.partials) {
                const bool shared = std::any_of(opts.partials.begin(), opts.partials.end(), [&](const common_download_partial & q) {
                    return q.path == p.path;
                });
                if (shared) {
                    throw std::invalid_argument("model '" + name + "' shares files with the download of '" + d.model + "' on its way, retry once it is done");
                }
            }
        }
    }

    if (opts.custom_meta.has_value() && mapping.find(name) == mapping.end()) {
        // a download of a model not in the list yet: one replica slot on child role
        instance_t inst;
        inst.meta = *opts.custom_meta;
        inst.replicas.resize(1);
        inst.replicas[0].id = 0;
        mapping[name] = std::move(inst);
    }

    auto meta = opts.custom_meta.has_value() ? *opts.custom_meta : mapping[name].meta;
    auto & rep = mapping[name].replicas[replica_id];
    if (rep.status != SERVER_MODEL_STATUS_UNLOADED) {
        SRV_INF("model %s replica %d is not ready\n", name.c_str(), replica_id);
        return;
    }

    // a claim-time charge is adopted by the guard: every abandonment below releases it,
    // the early return above keeps it for the load that owns the replica
    if (opts.role == SERVER_ROLE_INSTANCE && sched->admission_charged(name, replica_id)) {
        guard.charged     = true;
        guard.charge_name = name;
        guard.charge_rid  = replica_id;
    }

    // Re-check capacity under the lock to prevent concurrent loads from
    // exceeding models_max. Without this, the window between make_room()
    // releasing its lock and this lock_guard acquiring allows multiple
    // threads to each observe capacity and all proceed to load.
    // Download workers do not use models_max slots.
    std::string constraint;
    if (opts.role == SERVER_ROLE_INSTANCE && sched->limits_exceeded(lk, name, replica_id, /* verbose */ false, &constraint)) {
        throw std::runtime_error(constraint.empty()
            ? std::string("admission refused, try again later")
            : constraint + ", try again later");
    }
    // commit the memory estimate under this same lock hold: a concurrent admission
    // rechecks under the lock and must see the charge before its own check passes
    if (opts.role == SERVER_ROLE_INSTANCE) {
        sched->charge_admission(name, replica_id);
        guard.charged     = true;
        guard.charge_name = name;
        guard.charge_rid  = replica_id;
    }

    // replica 0 keeps its preset device: reserve it for the load window so pool placement
    // skips it, the guard releases it if the load is abandoned before the spawn lands
    if (opts.role == SERVER_ROLE_INSTANCE && replica_id == 0 && !rep.device.empty()) {
        device_reservations[rep.device] = server_replica_key(name, replica_id);
        guard.device = rep.device;
        guard.key    = server_replica_key(name, replica_id);
    }

    // device exclusivity backstop: placement prevents this in the normal path,
    // the replica-0 device is a placement preference, not an exclusivity claim
    if (opts.role == SERVER_ROLE_INSTANCE && replica_id > 0 && !rep.device.empty()) {
        for (const auto & [other_name, other_inst] : mapping) {
            for (const auto & other : other_inst.replicas) {
                if (!other.is_running() || other.device.empty() || !device_specs_collide(other.device, rep.device)) {
                    continue;
                }
                if (other_name == name && other.id == replica_id) {
                    continue;
                }
                throw std::runtime_error("device " + rep.device + " is occupied by replica " + server_replica_key(other_name, other.id));
            }
        }
        for (const auto & [dev, key] : device_reservations) {
            if (device_specs_collide(dev, rep.device) && key != server_replica_key(name, replica_id)) {
                throw std::runtime_error("device " + rep.device + " is reserved by " + key);
            }
        }
    }

    // prepare the replica
    rep.port        = common_http_get_free_port();
    rep.status      = SERVER_MODEL_STATUS_LOADING;
    rep.loaded_info = json{};
    rep.last_used   = ggml_time_ms();
    rep.last_active = rep.last_used;

    if (rep.port <= 0) {
        // do not wedge the replica in LOADING, waiters must be able to retry
        rep.status = SERVER_MODEL_STATUS_UNLOADED;
        cv.notify_all();
        throw std::runtime_error("failed to get a port number");
    }

    // the aggregate budget ordering runs before the spawn: reductions to the share of the
    // new population are acknowledged first, a timeout defers the admission (the throw
    // releases the reservation guard above and keeps the request queued)
    if (opts.role == SERVER_ROLE_INSTANCE) {
        try {
            kv_admit(name, replica_id, lk, opts.queue_deadline_ms);
        } catch (...) {
            // do not wedge the replica in LOADING, the deferred admission must be retryable
            rep.status = SERVER_MODEL_STATUS_UNLOADED;
            cv.notify_all();
            throw;
        }
    }

    rep.subproc = std::make_shared<server_subproc>();
    {
        SRV_INF("spawning server instance with name=%s on port %d for replica %d\n", meta.name.c_str(), rep.port, replica_id);

        // only pool replicas get their assigned device in the child args, an env would lose
        // to an inherited CLI --device; the original instance renders its real config
        server_replica_partition part;
        if (opts.role == SERVER_ROLE_INSTANCE && meta.dupe_max > 1) {
            part = server_replica_cpu_partition(meta, base_params, replica_id);
        }
        try {
            meta.update_args(ctx_preset, bin_path, rep.port, rep.args,
                    (opts.role == SERVER_ROLE_INSTANCE && replica_id > 0) ? rep.device : std::string(), part); // render args
        } catch (...) {
            // do not wedge the replica in LOADING, waiters must be able to retry
            rep.status = SERVER_MODEL_STATUS_UNLOADED;
            cv.notify_all();
            throw;
        }

        std::vector<std::string> child_args = rep.args; // copy
        std::vector<std::string> child_env  = base_env; // copy
        for (const auto & kv : rep.spawn_env) {
            const size_t eq = kv.find('=');
            set_child_env(child_env, kv.substr(0, eq), eq == std::string::npos ? "" : kv.substr(eq + 1));
        }
        child_env.push_back(std::string(SERVER_ENV_ROUTER_PORT) + "=" + std::to_string(base_params.port));

        if (opts.role == SERVER_ROLE_INSTANCE) {
            // per-replica overrides reach this child only; the child's own arg parse
            // sees them as defaults, an explicit preset value wins
            if (!base_params.model_dupe_cpu_range.empty()) {
                set_child_env(child_env, "LLAMA_ARG_CPU_RANGE", base_params.model_dupe_cpu_range);
            }
            if (!base_params.model_dupe_cpu_range_batch.empty()) {
                set_child_env(child_env, "LLAMA_ARG_CPU_RANGE_BATCH", base_params.model_dupe_cpu_range_batch);
            }
            if (!part.slice.empty()) {
                // the child thread pools follow the slice instead of the full host width
                set_child_env(child_env, "LLAMA_ARG_THREADS", std::to_string(part.threads));
                set_child_env(child_env, "LLAMA_ARG_THREADS_HTTP", std::to_string(part.threads_http));
            }
            // the plain RAM cache budget is a cumulative host cap. In aggregate mode the
            // spawn cap is the share kv_admit() reserved for this replica, reconciled over
            // the live population. In static mode it divides by every live instance at
            // spawn time. LLAMA_PERSISTENT_KV_RAM_MB is deliberately NOT divided: it is
            // the cumulative KV staging cap, each child registers it against the shared
            // global budget table
            if (kv_aggregate_mode()) {
                const int32_t share = rep.kv_limit_mib; // 0 disables the cache
                set_child_env(child_env, "LLAMA_ARG_CACHE_RAM", std::to_string(share));
                for (size_t i = 0; i + 1 < child_args.size(); i++) {
                    if (child_args[i] == "--cache-ram") {
                        child_args[i + 1] = std::to_string(share);
                        break;
                    }
                }
            } else {
                size_t live_slots = 0;
                for (const auto & inst : mapping) {
                    for (const auto & other : inst.second.replicas) {
                        if (other.is_running()) {
                            live_slots++;
                        }
                    }
                }
                const int bound = (int) live_slots;
                scale_child_env_mib(child_env, "LLAMA_ARG_CACHE_RAM", bound);
                scale_child_arg_mib(child_args, "--cache-ram", bound);
            }
        }

        if (opts.role == SERVER_ROLE_DOWNLOAD) {
            rep.status = SERVER_MODEL_STATUS_DOWNLOADING;
            child_env.push_back(std::string(SERVER_ENV_CHILD_ROLE) + "=" + server_role_type_to_str(SERVER_ROLE_DOWNLOAD));
            child_env.push_back("LLAMA_ARG_HF_REPO=" + name);

            // the sidecars as -hf would pull them: the draft types, and the mmproj switch
            // for the one that is not a draft
            bool        mmproj = false;
            std::string spec_types;
            for (const auto & s : common_download_sidecars()) {
                if (!has_sidecar(opts.sidecars, s.name)) {
                    continue;
                }
                if (s.draft) {
                    spec_types += (spec_types.empty() ? "" : ",") + std::string("draft-") + s.name;
                } else {
                    mmproj = true;
                }
            }
            set_child_env(child_env, "LLAMA_ARG_MMPROJ_AUTO", mmproj ? "1" : "0");
            set_child_env(child_env, "LLAMA_ARG_SPEC_TYPE", spec_types.empty() ? "none" : spec_types);
        }

        if (opts.role == SERVER_ROLE_INSTANCE) {
            // logging only: prove what device config the inference child receives.
            // args render under the last alias of each option, match any accepted alias
            const auto arg_value = [&](std::initializer_list<const char *> names) -> std::string {
                for (size_t i = 0; i + 1 < child_args.size(); i++) {
                    for (const char * n : names) {
                        if (child_args[i] == n) {
                            return child_args[i + 1];
                        }
                    }
                }
                return "-";
            };
            SRV_INF("spawn_config model=%s replica=%d role=instance args_device=%s split_mode=%s main_gpu=%s tensor_split=%s draft_device=%s\n",
                name.c_str(), replica_id,
                arg_value({"--device"}).c_str(), arg_value({"--split-mode"}).c_str(),
                arg_value({"--main-gpu"}).c_str(), arg_value({"--tensor-split"}).c_str(),
                arg_value({"--spec-draft-device", "-devd", "--device-draft"}).c_str());
        }

        SRV_INF("%s", "spawning server instance with args:\n");
        for (const auto & arg : child_args) {
            SRV_INF("  %s\n", arg.c_str());
        }
        rep.args = child_args; // save for debugging

        // the child writes its commands to stdout and its logs to stderr
        int options = subprocess_option_no_window;
        const char * cwd = rep.spawn_cwd.empty() ? nullptr : rep.spawn_cwd.c_str();
        if (!rep.subproc->sproc.create(child_args, options, child_env, cwd)) {
            // do not wedge the replica in LOADING, waiters must be able to retry
            rep.status = SERVER_MODEL_STATUS_UNLOADED;
            cv.notify_all();
            throw std::runtime_error("failed to spawn server instance");
        }
    }

    // the spawn landed: the LOADING replica occupies its device now, the reservation is done,
    // the charge stays in held[] and on_spawned keeps it (idempotent)
    guard.device.clear();
    guard.charged = false;

    mapping[name].log = std::make_shared<server_log_ring>();
    {
        std::lock_guard<std::mutex> lk_logs(logs_mutex);
        log_rings[name] = mapping[name].log;
    }

    // remember the download: the partial files carry a content hash, not the name
    if (opts.role == SERVER_ROLE_DOWNLOAD) {
        unfinished_downloads.add({ name, opts.sidecars, opts.partials });
    }

    notify_sse("model_status", name, {
        {"status", server_model_status_to_string(rep.status)},
        {"replica", replica_id},
    });

    auto proc = rep.subproc;
    if (opts.role == SERVER_ROLE_INSTANCE) {
        metric_replica_spawned.fetch_add(1);
        sched->on_spawned(lk, name, replica_id);
    }
    monitor->watch(name, proc, opts.role, rep.port, 0, replica_id);
    cv.notify_all();
}

void server_models::request_stop(const std::string & name, int replica_id, bool send_exit) {
    auto it = mapping.find(name);
    if (it == mapping.end() || stopping_models.count(server_replica_key(name, replica_id))) {
        return;
    }
    stopping_models.insert(server_replica_key(name, replica_id));
    monitor->stop(name, replica_id, it->second.meta.stop_timeout, send_exit);
}

void server_models::watch_child(const std::string & name, std::shared_ptr<server_subproc> proc, server_role_type role, int port, int kill_after) {
    monitor->watch(name, std::move(proc), role, port, kill_after);
}

void server_models::mark_load_watchdog(const std::string & name, int replica_id) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end() && replica_id >= 0 && replica_id < (int) it->second.replicas.size()) {
        it->second.replicas[replica_id].load_kill_ms = ggml_time_ms();
    }
}

void server_models::evict_replica(const std::string & name, int replica_id, const std::string & owner_hash) {
    // persist the session state before the context goes away, then drop the binding
    if (session_store && !owner_hash.empty()) {
        json state = json{};
        state["hook"] = "evict";
        state["ts_ms"] = ggml_time_ms();
        session_store->persist(name, replica_id, owner_hash, state);
    }
    SRV_INF("evicting replica key=%s owner=[%s] for a queued request\n",
            server_replica_key(name, replica_id).c_str(), owner_hash.c_str());
    metric_replica_evicted.fetch_add(1);
    conv_models.forget_replica(name, replica_id);
    {
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            it->second.replicas[replica_id].owner_hash.clear();
        }
    }
    request_stop(name, replica_id);
}

void server_models::on_child_exit(const std::string & name, const std::shared_ptr<server_subproc> & proc, server_role_type role, int replica_id, int exit_code) {
    if (role == SERVER_ROLE_MEASURE) {
        sched->on_measure_exit(name, proc, exit_code);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it == mapping.end() || it->second.replicas[replica_id].subproc != proc) {
            stopping_models.erase(server_replica_key(name, replica_id));
            return; // entry erased, or a newer instance took the replica
        }
        it->second.replicas[replica_id].last_exit_ms = ggml_time_ms();
        // the dead replica owns no session anymore: parked requests fail their ticket check
        conv_models.forget_replica(name, replica_id);
        // a reserved device of this replica is free again (abandoned admission)
        for (auto rit = device_reservations.begin(); rit != device_reservations.end();) {
            if (rit->second == server_replica_key(name, replica_id)) {
                rit = device_reservations.erase(rit);
            } else {
                ++rit;
            }
        }
        auto & inst = it->second;
        if (inst.log) {
            inst.log->close();
        }
        // the name goes back to the entry the spawned model shadowed, before the status is broadcast
        if (instance_evicted(inst)) {
            SRV_INF("spawned model name=%s was evicted, keeping its entry\n", name.c_str());
        } else if (role == SERVER_ROLE_INSTANCE && inst.shadow.has_value()) {
            SRV_INF("spawned model name=%s exited, restoring the %s entry\n",
                name.c_str(), server_model_source_to_string(inst.shadow->source).c_str());
            inst.meta = std::move(*inst.shadow);
            inst.shadow.reset();
        }
    }
    if (role == SERVER_ROLE_DOWNLOAD) {
        // instance will be cleaned up on next load_models() call
        std::lock_guard<std::mutex> lk(mutex);
        stopping_models.erase(server_replica_key(name, replica_id));
        cv.notify_all();
    } else {
        update_status(name, replica_id, {
            SERVER_MODEL_STATUS_UNLOADED,
            exit_code
        });

        // --model-dupe-min keeps replicas loaded: re-spawn a crashed one, with a backoff
        if (base_params.model_dupe_min > 0) {
            std::lock_guard<std::mutex> lk(mutex);
            auto it = mapping.find(name);
            if (it != mapping.end()) {
                const int dupe_min = it->second.effective_dupe_min(base_params.model_dupe_min);
                size_t n_running = 0;
                for (const auto & rep : it->second.replicas) {
                    if (rep.is_running()) {
                        n_running++;
                    }
                }
                auto & rep = it->second.replicas[replica_id];
                const int64_t now = ggml_time_ms();
                if (n_running < (size_t) dupe_min
                        && now - rep.last_respawn_ms > 5000) {
                    rep.last_respawn_ms = now;
                    std::thread([this, name, replica_id]() {
                        try {
                            load_replica(name, replica_id, load_options{});
                        } catch (const std::exception & e) {
                            SRV_WRN("re-spawn of replica %s failed: %s\n",
                                    server_replica_key(name, replica_id).c_str(), e.what());
                        }
                    }).detach();
                }
            }
        }
    }

}

//
// service API: spawn
//

// backend and device selection, for ex. CUDA_VISIBLE_DEVICES or GGML_VK_VISIBLE_DEVICES
static const char * SPAWN_ENV_PREFIXES[] = {
    "GGML_",
    "CUDA_",
    "HIP_",
    "ROCR_",
    "HSA_",
    "MUSA_",
    "SYCL_",
    "ONEAPI_",
    "ZE_",
};

// the environment a spawn request may set: the variables of the arg table and the backend ones, except the ones the router owns
static bool is_spawn_env_allowed(const common_preset_context & ctx, const std::string & key) {
    for (const char * reserved : ROUTER_RESERVED_ARGS) {
        if (key == reserved) {
            return false;
        }
    }
    if (key == "LLAMA_CACHE") {
        return true;
    }
    for (const char * prefix : SPAWN_ENV_PREFIXES) {
        if (string_starts_with(key, prefix)) {
            return true;
        }
    }
    for (const auto & opt : ctx.ctx_params.options) {
        if (opt.env != nullptr && key == opt.env) {
            return true;
        }
    }
    return false;
}

std::map<std::string, std::string> server_models_spawn_env() {
    common_preset_context ctx(LLAMA_EXAMPLE_SERVER);
    std::map<std::string, std::string> out;
    for (const auto & kv : get_environment()) {
        const size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }
        std::string key = kv.substr(0, eq);
        if (is_spawn_env_allowed(ctx, key)) {
            out[key] = kv.substr(eq + 1);
        }
    }
    return out;
}

std::string server_models::spawn(const spawn_options & opts) {
    // parse the args the way the child will
    std::vector<std::string> args = { "llama-server" };
    args.insert(args.end(), opts.args.begin(), opts.args.end());
    std::vector<char *> argv;
    for (auto & a : args) {
        argv.push_back(a.data());
    }
    common_preset preset;
    try {
        preset = ctx_preset.load_from_args((int) argv.size(), argv.data());
    } catch (const std::exception & e) {
        throw std::invalid_argument(e.what());
    }
    if (opts.check_router_options) {
        check_router_options(preset, base_params, ctx_preset, opts);
    }
    unset_reserved_args(preset, false);

    // a relative model path is relative to the cwd of the request
    if (!opts.cwd.empty()) {
        for (const char * key : { "LLAMA_ARG_MODEL", "LLAMA_ARG_MMPROJ", "LLAMA_ARG_SPEC_DRAFT_MODEL" }) {
            std::string val;
            if (preset.get_option(key, val) && !val.empty() && std::filesystem::path(val).is_relative()) {
                preset.set_option(ctx_preset, key, (std::filesystem::path(opts.cwd) / val).string());
            }
        }
    }

    std::string name = opts.name;
    if (name.empty()) {
        common_params p;
        preset.apply_to_params(p, { "LLAMA_ARG_MODEL", "LLAMA_ARG_MODEL_URL", "LLAMA_ARG_HF_REPO", "LLAMA_ARG_DOCKER_REPO" });
        if (!p.model.hf_repo.empty() && common_download_split_repo_tag(p.model.hf_repo).second.empty()) {
            // -hf without a tag: add the tag of the file the child will load, so the name matches the cache entry
            common_download_opts dl_opts;
            dl_opts.bearer_token = base_params.hf_token;
            if (auto it = opts.env.find("HF_TOKEN"); it != opts.env.end()) {
                dl_opts.bearer_token = it->second;
            }
            try {
                const auto plan = common_download_get_hf_plan(p.model, dl_opts);
                const std::string tag = plan.primary.path.empty() ? "" : common_download_get_tag(plan.primary.path);
                if (!tag.empty()) {
                    p.model.hf_repo += ":" + tag;
                    preset.set_option(ctx_preset, "LLAMA_ARG_HF_REPO", p.model.hf_repo);
                }
            } catch (const std::exception & e) {
                SRV_WRN("spawn: cannot resolve the tag of %s: %s\n", p.model.hf_repo.c_str(), e.what());
            }
        }
        name = p.model.get_name();
        if (p.model.hf_repo.empty() && p.model.docker_repo.empty() && !p.model.path.empty()) {
            name = std::filesystem::path(p.model.path).stem().string();
        }
        if (name.empty()) {
            throw std::invalid_argument("no model specified, use -m or -hf");
        }
    }

    // the request args win over the router args
    common_preset full = base_preset;
    full.merge(preset);
    full.name = name;

    std::vector<std::string> env;
    for (const auto & [key, value] : opts.env) {
        if (opts.check_router_options && (key == "LLAMA_API_KEY" || key == "LLAMA_ARG_API_KEY_FILE")) {
            continue;
        }
        if (is_spawn_env_allowed(ctx_preset, key)) {
            env.push_back(key + "=" + value);
        } else {
            SRV_WRN("spawn of model name=%s: ignoring environment variable %s\n", name.c_str(), key.c_str());
        }
    }

    std::unique_lock<std::mutex> lk(mutex);
    cv.wait(lk, [this]() { return !is_reloading; });

    auto busy = [](const instance_t & inst) {
        return instance_running(inst) || instance_download_status(inst) == SERVER_MODEL_STATUS_DOWNLOADING;
    };
    auto it = mapping.find(name);
    if (it != mapping.end() && busy(it->second)) {
        if (!opts.replace) {
            throw std::invalid_argument("model '" + name + "' is already running");
        }
        SRV_INF("spawn of model name=%s replaces the running instance\n", name.c_str());
        lk.unlock();
        unload(name);
        lk.lock();
        wait(lk, name, [&](const instance_t & inst) { return !busy(inst); });
        it = mapping.find(name);
    }

    // a spawned model that took the name of a listed one gives it back when it exits
    std::optional<server_model_meta> shadow;
    if (it != mapping.end()) {
        shadow = it->second.meta.is_spawned() ? it->second.shadow : std::optional<server_model_meta>(it->second.meta);
    }

    server_model_meta meta;
    meta.source       = SERVER_MODEL_SOURCE_SPAWNED;
    meta.preset       = full;
    meta.name         = name;
    meta.stop_timeout = DEFAULT_STOP_TIMEOUT;
    parse_aliases_tags(meta);
    for (const auto & alias : meta.aliases) {
        for (const auto & [key, inst] : mapping) {
            if (key != name && (key == alias || inst.meta.aliases.count(alias))) {
                throw std::invalid_argument("alias '" + alias + "' conflicts with model '" + key + "'");
            }
        }
    }
    meta.update_args(ctx_preset, bin_path, 0, meta.args); // render for display
    meta.update_caps(base_params);

    instance_t inst;
    inst.replicas.resize(1);
    inst.replicas[0].id = 0;
    inst.replicas[0].spawn_cwd = opts.cwd;
    inst.replicas[0].spawn_env  = env;
    inst.meta    = std::move(meta);
    inst.shadow  = std::move(shadow);
    mapping[name] = std::move(inst);
    lk.unlock();

    notify_sse("models_reload", "*");
    try {
        load(name);
    } catch (...) {
        // nothing started: give the name back
        std::lock_guard<std::mutex> lk_err(mutex);
        auto it_err = mapping.find(name);
        if (it_err != mapping.end() && it_err->second.meta.is_spawned() && !instance_running(it_err->second)) {
            if (it_err->second.shadow.has_value()) {
                it_err->second.meta = std::move(*it_err->second.shadow);
                it_err->second.shadow.reset();
            } else {
                mapping.erase(it_err);
            }
        }
        throw;
    }
    return name;
}

std::shared_ptr<server_log_ring> server_models::get_log_ring(const std::string & name) {
    std::lock_guard<std::mutex> lk(logs_mutex);
    auto it = log_rings.find(name);
    return it == log_rings.end() ? nullptr : it->second;
}

void server_models::on_child_log(const std::string & name, const std::string & line) {
    if (auto ring = get_log_ring(name)) {
        ring->push(line);
    }
}

void server_models::unload(const std::string & name) {
    std::unique_lock<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it == mapping.end()) {
        return;
    }
    if (instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADING) {
        SRV_INF("cancelling download for model name=%s\n", name.c_str());
        auto & rep = it->second.replicas[0];
        rep.download_stop_requested = true;
        rep.request_exit();
        // for convenience, we wait the status change here
        wait(lk, name, [](const instance_t & inst) {
            return instance_download_status(inst) != SERVER_MODEL_STATUS_DOWNLOADING;
        });
        return;
    }
    if (!instance_running(it->second)) {
        SRV_WRN("model instance name=%s is not running\n", name.c_str());
        return;
    }
    // stop replicas down to --model-dupe-min, LRU first
    SRV_INF("stopping model instance name=%s\n", name.c_str());
    std::vector<int> order;
    for (auto & rep : it->second.replicas) {
        order.push_back(rep.id);
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return it->second.replicas[a].last_used > it->second.replicas[b].last_used;
    });
    size_t n_running = 0;
    for (const auto & rep : it->second.replicas) {
        if (rep.is_running()) {
            n_running++;
        }
    }
    for (int rid : order) {
        auto & rep = it->second.replicas[rid];
        if (!rep.is_running() || n_running <= (size_t) std::max(0, it->second.effective_dupe_min(base_params.model_dupe_min))) {
            continue;
        }
        bool loading = rep.status == SERVER_MODEL_STATUS_LOADING;
        if (loading) {
            // special case: if the replica is in loading state, unloading means force-killing it
            SRV_WRN("model name=%s replica=%d is still loading, force-killing\n", name.c_str(), rid);
            rep.subproc->terminate();
        }
        request_stop(name, rid, !loading);
        n_running--;
        // status change will be handled by the monitor
    }
}

void server_models::unload_all() {
    std::unique_lock<std::mutex> lk(mutex);
    sched->cancel_measurements(lk);
    for (auto & [name, inst] : mapping) {
        if (instance_download_status(inst) == SERVER_MODEL_STATUS_DOWNLOADING) {
            SRV_INF("cancelling download for model name=%s\n", name.c_str());
            auto & rep = inst.replicas[0];
            rep.download_stop_requested = true;
            rep.request_exit();
        }
        for (auto & rep : inst.replicas) {
            if (!rep.is_running()) {
                continue;
            }
            SRV_INF("stopping model instance name=%s replica=%d\n", name.c_str(), rep.id);
            bool loading = rep.status == SERVER_MODEL_STATUS_LOADING;
            if (loading) {
                rep.subproc->terminate();
            }
            request_stop(name, rep.id, !loading);
        }
    }
    // wait for every child to exit, the monitor force-kills the ones that ignore the exit command
    cv.wait(lk, [this, &lk]() {
        if (sched->is_measuring(lk)) {
            return false;
        }
        for (const auto & [name, inst] : mapping) {
            if (instance_running(inst) || instance_download_status(inst) == SERVER_MODEL_STATUS_DOWNLOADING) {
                return false;
            }
        }
        return true;
    });
}

// a device ref naming neither the assigned card nor the model's own device stays fixed
// across dupes: warn at the LOADED transition so the split is attributable
static void warn_deviating_device_refs(const std::string & name, int replica_id, const replica_t & rep, const std::string & own_device) {
    for (size_t i = 0; i < rep.args.size(); i++) {
        const std::string & arg = rep.args[i];
        std::string flag, val;
        const size_t eq = arg.find('=');
        if (eq != std::string::npos) {
            flag = arg.substr(0, eq);
            val  = arg.substr(eq + 1);
        } else {
            flag = arg;
            if (i + 1 < rep.args.size()) {
                val = rep.args[i + 1];
            }
        }
        const bool is_ref = flag == "--spec-draft-device" || flag == "--mmproj-device" || flag == "-mmdev";
        // "none" is a supported sentinel meaning no offload: it names no device, so it cannot deviate
        const bool is_sentinel = val == "none";
        if (is_ref && !val.empty() && !is_sentinel && val != rep.device && val != own_device) {
            SRV_WRN("model '%s' replica %d: %s '%s' matches neither the assigned device '%s' nor the model device, the ref stays fixed\n",
                    name.c_str(), replica_id, flag.c_str(), val.c_str(), rep.device.empty() ? "-" : rep.device.c_str());
        }
    }
}

void server_models::update_status(const std::string & name, int replica_id, const update_status_args & args) {
    std::unique_lock<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end()) {
        auto & rep = it->second.replicas[replica_id];
        const bool to_loaded = args.status == SERVER_MODEL_STATUS_LOADED && rep.status != SERVER_MODEL_STATUS_LOADED;
        rep.status    = args.status;
        rep.exit_code = args.exit_code;
        // the loading reports keep the cap's staleness clock at the load's real progress:
        // a wedged child stops reporting and ages out of the load cap accounting
        if (args.status == SERVER_MODEL_STATUS_LOADING) {
            rep.last_active = ggml_time_ms();
        }
        if (args.status == SERVER_MODEL_STATUS_UNLOADED) {
            stopping_models.erase(server_replica_key(name, replica_id));
            // the instance may exit in the middle of a download, drop its stale progress
            if (rep.loaded_info.is_object()) {
                rep.loaded_info.erase("progress");
            }
            // the replica left the population, its budget state goes with it
            rep.kv_gen_sent      = -1;
            rep.kv_gen_pending   = -1;
            rep.kv_limit_mib     = 0;
            rep.kv_committed_mib = -1;
            rep.kv_occupancy_bytes = 0;
            rep.kv_cap_reported  = false;
            rep.kv_degraded      = false;
            rep.kv_degraded_log_ms = 0;
            rep.kv_noack_n_left  = 0;
            rep.kv_deferred_ms   = 0;
            rep.kv_reorder_stash = {};
        }
        if (to_loaded) {
            // the child runs with the spawn-time cap until the first resize ack replaces it
            rep.kv_committed_mib = rep.kv_limit_mib;
            rep.kv_cap_reported  = true;
            rep.kv_degraded      = false;
            rep.kv_degraded_log_ms = 0;
            // the load landed: stop watching this child for a stuck load
            monitor->load_done(name, replica_id);
        }
        if (!args.loaded_info.is_null()) {
            rep.loaded_info = args.loaded_info;
            // the child replaces both arrays in full; a bad or missing value changes nothing
            if (args.loaded_info.contains("architecture") && args.loaded_info.at("architecture").is_object()) {
                const json & child_arch = args.loaded_info.at("architecture");
                for (const char * key : { "input_modalities", "output_modalities" }) {
                    if (!child_arch.contains(key) || !child_arch.at(key).is_array()) {
                        continue;
                    }
                    std::vector<std::string> modalities;
                    bool valid = true;
                    for (const auto & m : child_arch.at(key)) {
                        if (!m.is_string()) {
                            valid = false;
                            break;
                        }
                        modalities.push_back(m.get<std::string>());
                    }
                    if (valid) {
                        it->second.meta.architecture[key] = std::move(modalities);
                    }
                }
            }
        }
        if (!args.progress.is_null()) {
            rep.progress = args.progress;
        }
        switch (args.status) {
            case SERVER_MODEL_STATUS_LOADED:
                if (to_loaded) {
                    warn_deviating_device_refs(name, replica_id, rep, it->second.meta.own_device);
                }
                sched->on_ready(lk, name, replica_id, args.memory); break;
            case SERVER_MODEL_STATUS_SLEEPING: sched->on_sleeping(lk, name, replica_id);           break;
            case SERVER_MODEL_STATUS_UNLOADED: sched->on_unloaded(lk, name, replica_id);           break;
            default:                                                                             break;
        }
        if (args.status == SERVER_MODEL_STATUS_UNLOADED) {
            // effective memory describes a running instance: drop it with the last replica
            bool any_running = false;
            for (const auto & r : it->second.replicas) {
                if (r.is_running()) {
                    any_running = true;
                    break;
                }
            }
            if (!any_running) {
                it->second.memory.effective.reset();
            }
        }
        // a replica that comes up idle or goes down changes the slot count for queued requests
        sched->tick(lk);
        if (args.status == SERVER_MODEL_STATUS_UNLOADED) {
            // the population shrank: recompute the shares, the freed capacity may grow
            kv_reconcile();
        }
    }
    // broadcast status change to SSE
    {
        json data = {
            {"status", server_model_status_to_string(args.status)},
        };
        if (it != mapping.end() && it->second.replicas.size() > 1) {
            data["replica"] = replica_id; // admin surface only, public /v1/models stays replica-free
        }
        if (args.status == SERVER_MODEL_STATUS_UNLOADED) {
            data["exit_code"] = args.exit_code;
        }
        if (!args.loaded_info.is_null()) {
            data["info"] = args.loaded_info;
        }
        if (!args.progress.is_null()) {
            data["progress"] = args.progress;
        }
        if (args.memory.has_value()) {
            data["memory"] = args.memory->to_json();
        }
        // note: notify_sse doesn't acquire the lock, so no deadlock here
        notify_sse("status_change", name, data);
    }
    cv.notify_all();
}

void server_models::update_download_progress(const std::string & name, const common_download_progress & progress, bool done, bool ok) {
    json curr;
    bool stopped = false;
    {
        std::lock_guard<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            auto & rep = it->second.replicas[0]; // the download child runs on replica 0
            if (done) {
                // mark the instance to be erased on next load_models() call
                rep.status = SERVER_MODEL_STATUS_DOWNLOADED;
                need_reload = true;
                stopped = rep.download_stop_requested;

                // a download that failed keeps its tag: its partial files are still
                // there and re-posting the tag resumes them
                if (ok) {
                    unfinished_downloads.forget(name);
                }
            } else {
                json & info = rep.loaded_info;
                if (!info.contains("progress")) {
                    info["progress"] = json{};
                }
                info["progress"][progress.url] = {
                    {"done",  progress.downloaded},
                    {"total", progress.total},
                };
                curr = rep.loaded_info; // copy
            }
        }
    }
    if (done) {
        cv.notify_all(); // notify in case unload() is waiting for download to be cancelled
        // a stop a client asked for (pause or cancel) is no error: say so, so that every
        // client, not only the one that asked, can tell it from a failed download
        if (ok) {
            notify_sse("download_finished", name, {});
        } else {
            notify_sse("download_failed", name, stopped ? json{{"stopped", true}} : json{});
        }
    } else {
        notify_sse("download_progress", name, curr);
    }
}

// an instance that pulls files while loading keeps running, so unlike update_download_progress()
// this only ends the download feed: no status change, no exit
void server_models::finish_instance_download(const std::string & name, bool ok) {
    {
        std::lock_guard<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it == mapping.end()) {
            return;
        }
        if (it->second.replicas.empty()) {
            return;
        }
        json & info = it->second.replicas[0].loaded_info;
        if (info.contains("progress")) {
            info.erase("progress");
        }
    }
    if (ok) {
        notify_sse("download_finished", name, {});
    } else {
        notify_sse("download_failed", name, {});
    }
}

bool server_models::remove(const std::string & name) {
    // do everything under one lock acquisition; avoid get_meta() /
    // unload() because they can trigger load_models() which erases
    // transient DOWNLOADING / DOWNLOADED entries as a side-effect
    std::unique_lock<std::mutex> lk(mutex);

    auto it = mapping.find(name);
    if (it == mapping.end()) {
        throw std::runtime_error("model name=" + name + " is not found");
    }
    if (it->second.meta.source != SERVER_MODEL_SOURCE_CACHE) {
        throw std::runtime_error("model name=" + name + " is not removable (not from cache)");
    }

    if (instance_download_status(it->second) == SERVER_MODEL_STATUS_DOWNLOADING) {
        // cancel in-flight download
        SRV_INF("cancelling download for model name=%s\n", name.c_str());
        auto & rep = it->second.replicas[0];
        rep.download_stop_requested = true;
        rep.request_exit();
    } else if (instance_running(it->second)) {
        // stop running replicas
        SRV_INF("stopping model instance name=%s\n", name.c_str());
        for (auto & rep : it->second.replicas) {
            if (!rep.is_running()) {
                continue;
            }
            bool loading = rep.status == SERVER_MODEL_STATUS_LOADING;
            if (loading) {
                rep.subproc->terminate();
            }
            request_stop(name, rep.id, !loading);
        }
    }

    // wait until every child is gone
    wait(lk, name, [](const instance_t & inst) {
        for (const auto & rep : inst.replicas) {
            if (rep.is_running() || rep.status == SERVER_MODEL_STATUS_DOWNLOADING) {
                return false;
            }
        }
        return true;
    });

    // load_models() may have erased the entry during the wait; the files go under the
    // lock, so a download of the same tag cannot start meanwhile
    mapping.erase(name);
    unfinished_downloads.remove(name);

    // best-effort: a cancelled download may have no cached files
    bool ok = common_download_remove(name);
    SRV_INF("removing model name=%s from cache (%s)\n", name.c_str(), ok ? "succeeded" : "nothing cached");
    notify_sse("model_remove", name, {});
    return true;
}

void server_models::wait(const std::string & name, std::function<bool(const instance_t &)> predicate) {
    std::unique_lock<std::mutex> lk(mutex);
    wait(lk, name, predicate);
}

void server_models::wait(std::unique_lock<std::mutex> & lk, const std::string & name, std::function<bool(const instance_t &)> predicate) {
    cv.wait(lk, [this, &name, &predicate]() {
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            return predicate(it->second);

        }
        // model was removed from mapping by another code path (e.g. load_models()).
        // nothing left to wait for - tell the caller to proceed.
        return true;
    });
}

// the replica a request targets: the explicit one, or for rid < 0 the first ready
// idle replica, falling back to the first ready one. caller must hold mutex
// map the true cause of a session ticket death to an accurate HTTP status and message
static std::pair<std::string, error_type> ticket_death_status(server_models::conv_model_tracker::ticket_death cause) {
    switch (cause) {
        case server_models::conv_model_tracker::ticket_death::reclaimed:
            return { "replica reclaimed during admission, retry later", ERROR_TYPE_UNAVAILABLE };
        case server_models::conv_model_tracker::ticket_death::superseded:
            return { "superseded by a newer request", ERROR_TYPE_INVALID_REQUEST };
        default:
            return { "request cancelled by a stop while the model was loading", ERROR_TYPE_INVALID_REQUEST };
    }
}

static const replica_t * pick_target_replica(const server_models::instance_t & inst, int rid) {
    if (rid >= 0 && rid < (int) inst.replicas.size()) {
        return &inst.replicas[rid];
    }
    const replica_t * busy = nullptr;
    for (const auto & rep : inst.replicas) {
        if (!rep.is_ready_or_sleep()) {
            continue;
        }
        if (rep.req_count == 0) {
            return &rep;
        }
        if (!busy) {
            busy = &rep;
        }
    }
    return busy;
}

bool server_models::ensure_model_ready(const std::string & name, const std::function<bool()> & should_stop, int * out_replica, bool * out_reserved, int in_reserved_id) {
    auto view = get_view(name);
    if (!view.has_value()) {
        throw std::runtime_error("model name=" + name + " is not found");
    }

    int rid = out_replica ? *out_replica : -1;

    // fast path: a ready idle replica takes requests right away
    {
        std::lock_guard<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            const auto * rep = pick_target_replica(it->second, rid);
            if (rep && rep->is_ready_or_sleep() && (rep->req_count == 0 || rep->id == in_reserved_id)
                    && !stopping_models.count(server_replica_key(name, rep->id))) {
                if (rep->req_count == 0) {
                    // hold the slot so a freshly picked replica is not reclaimable before the
                    // caller's proxy takes over; proxy_request consumes this reservation
                    for (auto & r : it->second.replicas) {
                        if (r.id == rep->id) {
                            r.req_count++;
                            break;
                        }
                    }
                }
                if (out_replica) {
                    *out_replica = rep->id;
                }
                if (out_reserved) {
                    *out_reserved = true;
                }
                return false;
            }
        }
    }

    bool queued   = false;
    bool did_load = false;
    bool ready_handoff = false; // a ready replica is handed to the caller
    int  reserved_id = in_reserved_id; // replica this request holds a req_count reservation on
    int  load_attempts = 0; // watchdog kills already answered with a fresh spawn
    bool saw_loading = false; // a load in progress was observed while waiting
    {
        std::unique_lock<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            const auto * rep = pick_target_replica(it->second, rid);
            if (!rep || !rep->is_ready_or_sleep() || rep->req_count > 0) {
                // the queue entry protects the replica from eviction until its waiters leave;
                // a ready-but-busy owner is waited on locally, it is not rebalanced
                sched->join(lk, name, rid);
                sched->tick(lk);
                queued = true;
            }
        }
    }

    // while queued, this is also where the load happens: the head of the queue does it
    SRV_INF("waiting until model name=%s is fully loaded...\n", name.c_str());
    std::unique_lock<std::mutex> lk(mutex);

    // a child the load watchdog killed never became ready and is not working, so spawning a
    // replacement recovers the request. the attempt count bounds it: a model that is genuinely
    // broken must fail loudly rather than respawn forever
    auto retry_watchdog_load = [&](int rid) {
        if (load_attempts >= SERVER_LOAD_MAX_RETRIES) {
            return false;
        }
        auto mit = mapping.find(name);
        if (mit == mapping.end()) {
            return false;
        }
        const int64_t now_ms = ggml_time_ms();
        bool killed = false;
        for (auto & r : mit->second.replicas) {
            if (r.load_kill_ms != 0 && now_ms - r.load_kill_ms <= 60000) {
                r.load_kill_ms = 0;
                killed = true;
            }
        }
        if (!killed) {
            return false;
        }
        load_attempts++;
        // free the slot held for the dead child and the claim it took, so the retry goes
        // through the same capacity and load-cap gates as any other load
        if (reserved_id >= 0) {
            if (mit->second.replicas[reserved_id].req_count > 0) {
                mit->second.replicas[reserved_id].req_count--;
            }
            reserved_id = -1;
        }
        sched->claim_done(lk, name, rid, false);
        did_load    = false;
        saw_loading = false;
        SRV_WRN("retrying the load of name=%s: the watchdog killed a child that never became ready\n",
                name.c_str());
        return true;
    };
    auto leave_queue = [this, &queued, &lk, &name, &rid]() {
        if (queued) {
            sched->leave(lk, name, rid);
            queued = false;
        }
    };
    int eff_queue_timeout = base_params.model_dupe_queue_timeout;
    {
        auto mit = mapping.find(name);
        if (mit != mapping.end() && mit->second.meta.dupe_queue_timeout >= 0) {
            eff_queue_timeout = mit->second.meta.dupe_queue_timeout;
        }
    }
    const int64_t queue_timeout_ms = eff_queue_timeout > 0
            ? (int64_t) eff_queue_timeout * 1000 : 0;
    const int64_t queue_start_ms = ggml_time_ms();
    const int64_t queue_deadline_ms = queue_timeout_ms > 0 ? queue_start_ms + queue_timeout_ms : 0;
    load_options load_opts;
    load_opts.queue_deadline_ms = queue_deadline_ms;

    try {
        while (true) {
            auto it = mapping.find(name);
            if (it == mapping.end()) {
                break; // removed by another code path, nothing to wait for
            }
            auto & inst = it->second;
            const auto * rep = pick_target_replica(inst, rid);
            if (!rep && rid >= 0) {
                break; // the explicit replica vanished, caller reports "not running"
            }
            // rid < 0 with no ready replica: stay in line for a load to bring one up
            int target_id = rep ? rep->id : -1;
            // with no ready replica a load in progress is only visible as LOADING: keep
            // waiting on it instead of falling through to the UNLOADED break below
            server_model_status status = SERVER_MODEL_STATUS_UNLOADED;
            if (rep) {
                status = rep->status;
            } else {
                for (const auto & r : inst.replicas) {
                    if (r.status == SERVER_MODEL_STATUS_LOADING) {
                        status = SERVER_MODEL_STATUS_LOADING;
                        break;
                    }
                }
            }
            if (rep && stopping_models.count(server_replica_key(name, target_id))) {
                // a stopping replica takes no new request, the next one serves it
                if (!queued) {
                    sched->join(lk, name, rid);
                    sched->tick(lk);
                    queued = true;
                }
                if (should_stop && should_stop()) {
                    throw std::runtime_error("request cancelled while waiting for model name=" + name);
                }
                cv.wait_for(lk, std::chrono::milliseconds(200));
                continue;
            }
            if (status == SERVER_MODEL_STATUS_LOADED || status == SERVER_MODEL_STATUS_SLEEPING) {
                // a waiter holding a reservation on a ready replica proceeds on it even when
                // the picked target is busy: its own spawn is the fresh slot
                if (reserved_id >= 0 && reserved_id != target_id) {
                    auto rres = mapping.find(name);
                    if (rres != mapping.end() && rres->second.replicas[reserved_id].is_ready_or_sleep()
                            && rres->second.replicas[reserved_id].req_count > 0) {
                        target_id = reserved_id;
                    }
                }
                if (status == SERVER_MODEL_STATUS_LOADED && rep->req_count > 0 && target_id != reserved_id) {
                    // busy: wait for it to go idle, on this replica when explicit
                    if (!queued) {
                        sched->join(lk, name, rid);
                        sched->tick(lk);
                        queued = true;
                    }
                } else {
                    ready_handoff = true;
                    if (out_replica) {
                        *out_replica = target_id;
                    }
                    // hold the slot before releasing the lock: a waiter woken by the same
                    // notify must not also observe the replica as ready and idle
                    auto rit = mapping.find(name);
                    if (rit != mapping.end() && reserved_id < 0
                            && rit->second.replicas[target_id].status == status
                            && rit->second.replicas[target_id].req_count == 0) {
                        rit->second.replicas[target_id].req_count++;
                        reserved_id = target_id;
                        if (out_reserved) {
                            *out_reserved = true;
                        }
                    }
                    // the reservation must sit on the replica the caller is handed back
                    if (rit != mapping.end() && reserved_id >= 0 && reserved_id != target_id) {
                        auto & src = rit->second.replicas[reserved_id];
                        if (src.req_count > 0) {
                            src.req_count--;
                        }
                        rit->second.replicas[target_id].req_count++;
                        reserved_id = target_id;
                    }
                    break;
                }
            }
            if (status == SERVER_MODEL_STATUS_DOWNLOADING || status == SERVER_MODEL_STATUS_DOWNLOADED) {
                break; // do not wait on a download child
            }
            if (status == SERVER_MODEL_STATUS_LOADING) {
                saw_loading = true;
            } else if (status == SERVER_MODEL_STATUS_UNLOADED) {
                if (did_load || saw_loading) {
                    // a spawn happened and the instance came back down: if the watchdog killed
                    // it, spawn a replacement instead of failing the request
                    if (retry_watchdog_load(rid)) {
                        continue;
                    }
                    if (rep && rep->is_failed()) {
                        throw std::runtime_error("model name=" + name + " failed to load");
                    }
                    break; // unloaded by another code path, caller reports "not running"
                }
                if (!queued) {
                    break; // not queued, and the load someone else started fell over
                }
            }

            if (should_stop && should_stop()) {
                // if a model was evicted for us, the free slot goes to the next waiter
                throw std::runtime_error("request cancelled while waiting for model name=" + name);
            }

            // generic requests may initiate another load only when an unloaded
            // replica slot exists. At the replica limit, wait for an existing
            // replica to become available instead of repeatedly claiming admission.
            const bool can_start_load = rid >= 0 || std::any_of(
                    inst.replicas.begin(), inst.replicas.end(),
                    [&](const replica_t & r) {
                        return r.status == SERVER_MODEL_STATUS_UNLOADED
                            && !stopping_models.count(server_replica_key(name, r.id));
                    });

            if ((status == SERVER_MODEL_STATUS_UNLOADED
                    || (status == SERVER_MODEL_STATUS_LOADING && !rep)
                    || (status == SERVER_MODEL_STATUS_LOADED && rep != nullptr && rep->req_count > 0 && rid < 0))
                    && !did_load && can_start_load && sched->try_claim(lk, name, rid)) {
                lk.unlock();
                bool ok = true;
                int placed_id = -1;
                std::exception_ptr denied; // permanent verdict: fail the request after the cleanup below
                try {
                    if (rid >= 0) {
                        load_replica(name, rid, load_opts);
                        // a lost race for the slot leaves the replica UNLOADED: not a load
                        placed_id = mapping[name].replicas[rid].status == SERVER_MODEL_STATUS_UNLOADED ? -1 : rid;
                        ok = placed_id >= 0;
                    } else {
                        placed_id = load(name, load_opts);
                        ok = placed_id >= 0;
                    }
                    if (ok) {
                        did_load = true;
                    }
                } catch (const server_admission_denied &) {
                    // admission is permanently denied: the claim is released below, then the
                    // request fails instead of re-arming the retry cycle
                    ok = false;
                    denied = std::current_exception();
                } catch (const std::exception & e) {
                    // lost a race for the slot, stay in line and retry; the retry cycle is fast,
                    // one WRN per (model, replica, reason) per 2 s keeps the log attributable
                    static std::map<std::string, int64_t> warn_ts;
                    static std::mutex warn_ts_mu;
                    std::lock_guard<std::mutex> warn_g(warn_ts_mu);
                    const int64_t warn_now = ggml_time_ms();
                    const std::string warn_key = name + "#" + std::to_string(rid) + server_throttle_key(e.what());
                    // e.what() is arbitrary text, so distinct keys can arrive without bound. Drop the
                    // entries that can no longer suppress anything, then cap what is left: an entry
                    // older than the window reads as absent, so dropping one changes no decision
                    for (auto wit = warn_ts.begin(); wit != warn_ts.end(); ) {
                        if (warn_now - wit->second > 2000) {
                            wit = warn_ts.erase(wit);
                        } else {
                            ++wit;
                        }
                    }
                    while (warn_ts.size() >= (size_t) 256) {
                        auto oldest = warn_ts.begin();
                        for (auto wit = warn_ts.begin(); wit != warn_ts.end(); ++wit) {
                            if (wit->second < oldest->second) {
                                oldest = wit;
                            }
                        }
                        warn_ts.erase(oldest);
                    }
                    const bool warn = warn_now - warn_ts[warn_key] > 2000;
                    if (warn) {
                        warn_ts[warn_key] = warn_now;
                    }
                    if (std::string(e.what()).find("eligible capacity temporarily unavailable") != std::string::npos) {
                        SRV_DBG("queued load of name=%s waits for pool capacity\n", name.c_str());
                    } else if (warn) {
                        SRV_WRN("queued load of name=%s did not go through: %s\n", name.c_str(), e.what());
                    }
                    ok = false;
                }
                lk.lock();
                sched->claim_done(lk, name, rid, ok);
                if (ok && reserved_id < 0) {
                    // hold the slot from the moment the load lands, even while the child is
                    // still LOADING: a waiter woken by the ready notify must not snatch it
                    auto rit = mapping.find(name);
                    if (rit != mapping.end()) {
                        for (auto & r : rit->second.replicas) {
                            if ((r.status == SERVER_MODEL_STATUS_LOADING || r.status == SERVER_MODEL_STATUS_LOADED)
                                    && r.req_count == 0 && (placed_id >= 0 ? r.id == placed_id
                                    : (rid < 0 || r.id == rid))) {
                                r.req_count++;
                                reserved_id = r.id;
                                if (out_replica) {
                                    *out_replica = r.id;
                                }
                                if (out_reserved) {
                                    *out_reserved = true;
                                }
                                break;
                            }
                        }
                    }
                }
                sched->tick(lk);
                if (denied) {
                    std::rethrow_exception(denied);
                }
                // a failed attempt keeps the timeout in force: it bounds this retry cycle too
                if (queue_timeout_ms > 0 && !did_load && ggml_time_ms() - queue_start_ms > queue_timeout_ms) {
                    throw server_queue_timeout_error();
                }
                continue;
            }

            // the timeout measures waiting for a turn; a load we already started is not cut off
            if (queue_timeout_ms > 0 && !did_load && ggml_time_ms() - queue_start_ms > queue_timeout_ms) {
                throw server_queue_timeout_error();
            }

            cv.wait_for(lk, std::chrono::milliseconds(200));
        }
    } catch (...) {
        if (reserved_id >= 0) {
            auto rit = mapping.find(name);
            if (rit != mapping.end() && rit->second.replicas[reserved_id].req_count > 0) {
                rit->second.replicas[reserved_id].req_count--;
            }
            reserved_id = -1;
        }
        leave_queue();
        sched->tick(lk); // a slot freed for this waiter goes to the next one
        throw;
    }
    leave_queue();

    if (out_replica) {
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            // the reserved replica is the authoritative assignment once a load landed
            const auto * rep = reserved_id >= 0 && it->second.replicas[reserved_id].is_ready_or_sleep()
                    ? &it->second.replicas[reserved_id] : pick_target_replica(it->second, rid);
            if (rep) {
                // the reservation must sit on the replica the caller is handed back
                if (reserved_id >= 0 && reserved_id != rep->id) {
                    auto & src = it->second.replicas[reserved_id];
                    if (src.req_count > 0) {
                        src.req_count--;
                    }
                    it->second.replicas[rep->id].req_count++;
                    reserved_id = rep->id;
                }
                *out_replica = rep->id;
            } else if (reserved_id >= 0) {
                *out_replica = reserved_id;
            }
        }
    }

    if (out_replica) {
        if (ready_handoff) {
            SRV_INF("served model=%s replica=%d reserved=%d\n", name.c_str(), *out_replica, reserved_id);
        } else {
            // a dead child or a vanished model: the caller reports not running
            SRV_INF("handing unready replica rid=%d to caller\n", *out_replica);
        }
    }

    if (out_reserved) {
        *out_reserved = reserved_id >= 0;
    }

    return true;
}

void server_models::release_device_reservation(const std::string & device, const std::string & key) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = device_reservations.find(device);
    if (it != device_reservations.end() && it->second == key) {
        device_reservations.erase(it);
    }
}

void server_models::release_admission_charge(const std::string & name, int replica_id) {
    std::unique_lock<std::mutex> lk(mutex);
    sched->release_admission(name, replica_id);
}

void server_models::release_reserved(const std::string & name, int replica_id) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end() && replica_id >= 0 && replica_id < (int) it->second.replicas.size()
            && it->second.replicas[replica_id].req_count > 0) {
        it->second.replicas[replica_id].req_count--;
    }
}

server_http_res_ptr server_models::proxy_request(const server_http_req & req, const std::string & method, const std::string & name, int replica_id, bool update_last_used, bool detached, bool reserved) {
    // resolve the target replica: explicit, else the first ready idle one
    int rid = replica_id;
    {
        std::unique_lock<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it == mapping.end()) {
            throw std::runtime_error("model name=" + name + " is not found");
        }
        const auto * rep = pick_target_replica(it->second, rid);
        if (admission_target_dead) {
            rep = nullptr; // test seam: the child died between the reservation and the handoff
        }
        if (!rep || !rep->is_running()) {
            if (reserved && replica_id >= 0 && replica_id < (int) it->second.replicas.size()
                    && it->second.replicas[replica_id].req_count > 0) {
                // the cleanup closure is installed only after the proxy construct: release here
                it->second.replicas[replica_id].req_count--;
            }
            throw std::invalid_argument("model name=" + name + " is not running");
        }
        rid = rep->id;
        if (update_last_used) {
            it->second.replicas[rid].last_used = ggml_time_ms();
        }
        if (!reserved) {
            it->second.replicas[rid].req_count++;
        }
    }
    if (debug_fake_timing) {
        // sleep after req_count++, so the model counts as busy while we wait here
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    int port = 0;
    {
        std::lock_guard<std::mutex> lk(mutex);
        port = mapping[name].replicas[rid].port;
    }
    if (admission_proxy_fail) {
        port = 1; // test seam: force a connection failure at the proxy handoff
    }
    SRV_TRC("proxying request to model %s replica %d on port %d\n", name.c_str(), rid, port);
    std::string proxy_path = req.path;
    if (!req.query_string.empty()) {
        proxy_path += '?' + req.query_string;
    }
    auto proxy = std::make_unique<server_http_proxy>(
            method,
            "http",
            CHILD_ADDR,
            port,
            proxy_path,
            child_request_headers(req.headers),
            req.body,
            req.files,
            // a detached request belongs to a replay session
            detached
                ? std::function<bool()>([]() { return false; })
                : req.should_stop,
            base_params.timeout_read,
            base_params.timeout_write
            );

    proxy->cleanup = [this, name, rid]() {
        std::unique_lock<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it != mapping.end() && it->second.replicas[rid].req_count > 0) {
            auto & rep = it->second.replicas[rid];
            rep.req_count--;
            rep.last_active = ggml_time_ms();
            if (rep.req_count == 0) {
                sched->tick(lk);
            }
            cv.notify_all(); // wake requests queued on this replica going idle
        }
    };

    return proxy;
}

void server_models::proxy_ws(const server_http_req & req, server_http_context::ws_conn & conn, const std::string & name, int replica_id, bool reserved) {
    auto send_error = [&conn](const std::string & message) {
        conn.send(safe_json_to_str(json {
            {"type", "error"},
            {"error", {{"type", "server_error"}, {"code", nullptr}, {"message", message}, {"param", nullptr}}},
        }));
        conn.close();
    };

    int rid = replica_id;
    int port = 0;
    {
        std::unique_lock<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it == mapping.end()) {
            send_error("model name=" + name + " is not running");
            return;
        }
        const auto * rep = pick_target_replica(it->second, rid);
        if (admission_target_dead) {
            rep = nullptr; // test seam: the child died between the reservation and the handoff
        }
        if (!rep || !rep->is_running()) {
            if (reserved && replica_id >= 0 && replica_id < (int) it->second.replicas.size()
                    && it->second.replicas[replica_id].req_count > 0) {
                // the teardown below releases the reservation on the success path only
                it->second.replicas[replica_id].req_count--;
            }
            send_error("model name=" + name + " is not running");
            return;
        }
        rid = rep->id;
        port = rep->port;
        it->second.replicas[rid].last_used = ggml_time_ms();
        if (!reserved) {
            it->second.replicas[rid].req_count++;
        }
    }
    SRV_TRC("proxying websocket to model %s replica %d on port %d\n", name.c_str(), rid, port);

    std::string url = std::string("ws://") + CHILD_ADDR + ":" + std::to_string(port) + req.path;
    if (!req.query_string.empty()) {
        url += '?' + req.query_string;
    }
    // the client library adds its own upgrade headers
    httplib::Headers headers;
    for (const auto & [key, value] : req.headers) {
        std::string lower = key;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower == "host" || lower == "connection" || lower == "upgrade" || lower.compare(0, 14, "sec-websocket-") == 0
                || is_browser_origin_header(key)) {
            continue;
        }
        headers.emplace(key, value);
    }

    {
        httplib::ws::WebSocketClient upstream(url, headers);
        if (!upstream.connect()) {
            send_error("failed to connect to model name=" + name);
        } else {
            // client to child
            std::thread pump([&]() {
                std::string msg;
                while (true) {
                    const int res = conn.read(msg);
                    if (res == 0 || !(res == 1 ? upstream.send(msg) : upstream.send(msg.data(), msg.size()))) {
                        break;
                    }
                }
                upstream.close();
            });
            // child to client
            std::string msg;
            while (true) {
                const auto res = upstream.read(msg);
                if (res == httplib::ws::Fail || !(res == httplib::ws::Text ? conn.send(msg) : conn.send_binary(msg))) {
                    break;
                }
            }
            conn.close();
            pump.join();
        }
    }

    std::unique_lock<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end() && it->second.replicas[rid].req_count > 0) {
        auto & rep = it->second.replicas[rid];
        rep.req_count--;
        rep.last_active = ggml_time_ms();
        if (rep.req_count == 0) {
            sched->tick(lk);
        }
        cv.notify_all();
    }
}

// apply one kv-resize report; need mutex NOT held
void server_models::handle_kv_resize_report(const std::string & name, int replica_id, int64_t generation,
        const std::string & status, int64_t cap_mib, int64_t occupancy) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it == mapping.end() || replica_id < 0 || replica_id >= (int) it->second.replicas.size()) {
        return;
    }
    auto & rep = it->second.replicas[replica_id];
    // a deferred report is liveness only: it extends the active admission wait once
    if (status == "deferred" && generation == rep.kv_gen_pending && rep.kv_gen_pending != -1) {
        rep.kv_deferred_ms = KV_RESIZE_DEFERRED_LIVENESS_MS;
        cv.notify_all();
        return;
    }
    rep.kv_occupancy_bytes = occupancy;
    // test seams: rewrite applied -> ignored_stale, or discard the report
    std::string seam_status = status;
    if (seam_status == "applied" && common_get_env("LLAMA_SERVER_DEBUG_KV_STALE") == name) {
        seam_status = "ignored_stale";
    }
    if (seam_status == "applied") {
        if (common_get_env("LLAMA_SERVER_DEBUG_KV_NO_ACK") == name ||
                common_get_env("LLAMA_SERVER_DEBUG_KV_DISCARD") == name) {
            SRV_INF("kv_seam: replica %s event=report_discarded gen=%lld cap_mib=%lld\n",
                    server_replica_key(name, replica_id).c_str(), (long long) generation, (long long) cap_mib);
            cv.notify_all();
            return;
        }
        // discard the first N applied reports of this generation, then let them
        // through; the budget is armed per generation and shared by resends
        if (rep.kv_noack_n_left > 0) {
            SRV_INF("kv_seam: replica %s event=report_noack_n_discarded gen=%lld remaining=%d\n",
                    server_replica_key(name, replica_id).c_str(), (long long) rep.kv_gen_pending, rep.kv_noack_n_left - 1);
            rep.kv_noack_n_left--;
            cv.notify_all();
            return;
        }
    }
    if (seam_status == "applied" && generation >= rep.kv_gen_pending && rep.kv_gen_pending != -1) {
        // a growth ack reserves the physical delta until the child's next
        // memory report; the entry is cleared wholesale on UNLOADED
        if (rep.kv_cap_reported && cap_mib > rep.kv_committed_mib) {
            sched->reserve_host_delta(server_replica_key(name, replica_id),
                    (cap_mib - (int64_t) rep.kv_committed_mib) * 1024 * 1024);
        }
        rep.kv_committed_mib = (int32_t) cap_mib;
        rep.kv_cap_reported  = true;
        rep.kv_gen_pending   = -1;
        rep.kv_deferred_ms   = 0;
        if (rep.kv_degraded) {
            rep.kv_degraded      = false;
            SRV_INF("kv_ack: replica %s recovered after ack (gen=%lld)\n",
                    server_replica_key(name, replica_id).c_str(), (long long) generation);
        }
    } else if (seam_status == "ignored_stale" && generation >= rep.kv_gen_pending) {
        // the child applied a newer generation: adopt its cap, drop the pending
        SRV_INF("kv_seam: replica %s event=ignored_stale gen=%lld cap_mib=%lld\n",
                server_replica_key(name, replica_id).c_str(), (long long) generation, (long long) cap_mib);
        rep.kv_committed_mib = (int32_t) cap_mib;
        rep.kv_cap_reported  = true;
        rep.kv_gen_pending   = -1;
        rep.kv_deferred_ms   = 0;
    } else {
        SRV_WRN("unexpected kv-resize report for %s: generation %lld status %s\n",
                server_replica_key(name, replica_id).c_str(), (long long) generation, status.c_str());
    }
    cv.notify_all(); // wake the admission protocol waiting for the ack
}

void server_models::handle_child_state(const std::string & name, server_role_type role, int replica_id, const std::string & raw_input) {
    server_state state;
    json payload;

    try {
        json data = json::parse(raw_input.substr(strlen(CMD_CHILD_TO_ROUTER_STATE)));
        state = server_state_from_str(json_value(data, "state", std::string()));
        payload = json_value(data, "payload", json{});
    } catch (const std::exception & e) {
        SRV_ERR("failed to parse child state update for name=%s: %s\n", name.c_str(), e.what());
        return;
    }

    switch (state) {
        case SERVER_STATE_DOWNLOADING:
            {
                std::string result = json_value(payload, "result", std::string());
                std::string url    = json_value(payload, "url",    std::string());
                auto request_exit = [&]() {
                    std::lock_guard<std::mutex> lk(mutex);
                    auto it = mapping.find(name);
                    if (it != mapping.end()) {
                        return it->second.replicas[0].request_exit();
                    }
                };
                if (result == "download_finished" || result == "download_failed") {
                    const bool ok = (result == "download_finished");
                    if (role == SERVER_ROLE_DOWNLOAD) {
                        // a download child only fetches files, an instance keeps loading the model
                        update_download_progress(name, {}, true, ok);
                        request_exit();
                    } else {
                        finish_instance_download(name, ok);
                    }
                } else if (!url.empty()) {
                    common_download_progress p;
                    p.url        = url;
                    p.downloaded = json_value(payload, "downloaded", (size_t)0);
                    p.total      = json_value(payload, "total", (size_t)0);
                    update_download_progress(name, p, false);
                }
            } break;
        case SERVER_STATE_LOADING:
            {
                update_status(name, replica_id, {
                    SERVER_MODEL_STATUS_LOADING,
                    0,
                    nullptr, // no loaded_info yet
                    payload,
                });
            } break;
        case SERVER_STATE_MEASURING:
            {
                sched->handle_measured(name, payload);
            } break;
        case SERVER_STATE_READY:
            {
                std::optional<server_model_memory> memory;
                json info = payload;
                if (info.contains("memory")) {
                    try {
                        memory = server_model_memory::from_json(info.at("memory"));
                    } catch (const std::exception & e) {
                        SRV_WRN("malformed memory report from model name=%s: %s\n", name.c_str(), e.what());
                    }
                    info.erase("memory");
                }
                update_status(name, replica_id, {
                    SERVER_MODEL_STATUS_LOADED,
                    0,
                    // note: payload can be empty if this is a wakeup from sleep
                    info.size() > 0 ? info : nullptr,
                    {}, // reset progress info
                    memory,
                });
            } break;
        case SERVER_STATE_SLEEPING:
            {
                update_status(name, replica_id, { SERVER_MODEL_STATUS_SLEEPING });
            } break;
        case SERVER_STATE_KV_RESIZE:
            {
                // exactly one report per consumed kv-resize command, see apply_kv_resize()
                const int64_t generation = json_value(payload, "generation", (int64_t) -1);
                const std::string status = json_value(payload, "status", std::string());
                const int64_t cap_mib    = json_value(payload, "cap_mib", (int64_t) 0);
                const int64_t occupancy  = json_value(payload, "occupancy_bytes", (int64_t) 0);
                // test seam: hold this report back so the next one is processed first
                const bool reorder = common_get_env("LLAMA_SERVER_DEBUG_KV_REORDER") == name;
                if (reorder && kv_reorder_gen_armed(generation)) {
                    std::lock_guard<std::mutex> lk(mutex);
                    auto sit = mapping.find(name);
                    if (sit != mapping.end() && replica_id >= 0 && replica_id < (int) sit->second.replicas.size()) {
                        sit->second.replicas[replica_id].kv_reorder_stash = { generation, status, cap_mib, occupancy };
                    }
                    break;
                }
                handle_kv_resize_report(name, replica_id, generation, status, cap_mib, occupancy);
                if (reorder) {
                    replica_t::kv_reorder_stash_t held;
                    {
                        std::lock_guard<std::mutex> lk(mutex);
                        auto sit = mapping.find(name);
                        if (sit != mapping.end() && replica_id >= 0 && replica_id < (int) sit->second.replicas.size()) {
                            auto & srep = sit->second.replicas[replica_id];
                            held = srep.kv_reorder_stash;
                            srep.kv_reorder_stash = {};
                        }
                    }
                    if (held.generation != -1) {
                        handle_kv_resize_report(name, replica_id, held.generation, held.status, held.cap_mib, held.occupancy);
                    }
                }
            } break;
        default:
            // should never happen, but just in case
            GGML_ASSERT(false && "unexpected state from child server");
    }
}

void server_models::bind_owner(const std::string & name, int replica_id, const std::string & key) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it != mapping.end()) {
        it->second.replicas[replica_id].owner_hash = key;
    }
}

void server_models::unbind_owner(const std::string & name, int replica_id, const std::string & key) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    // replica_id can be -1: a queued session with no replica yet, or an expired entry
    // recorded before placement resolved
    if (it != mapping.end() && replica_id >= 0 && replica_id < (int) it->second.replicas.size()
            && it->second.replicas[replica_id].owner_hash == key) {
        it->second.replicas[replica_id].owner_hash.clear();
    }
}

void server_models::release_session(const std::string & key) {
    if (key.empty()) {
        return;
    }
    auto entry = conv_models.lookup(key);
    conv_models.forget(key);
    if (!entry.has_value() || entry->replica_id < 0) {
        return;
    }
    std::lock_guard<std::mutex> lk(mutex);
    auto it = mapping.find(entry->model);
    if (it != mapping.end() && it->second.replicas[entry->replica_id].owner_hash == key) {
        it->second.replicas[entry->replica_id].owner_hash.clear();
    }
}

static void server_kv_warn_no_affinity(const common_params & params, const std::vector<kv_affinity_surface> & surfaces) {
    if (params.kv_cpu_range.empty()) { return; }
    for (const auto & sf : surfaces) { if (!sf.value.empty()) { return; } }
    SRV_WRN("%s", "KV_CPU_RANGE is set but no inference CPU affinity is configured anywhere: KV persistence workers will compete with inference threads\n");
}

int server_models::place_replica(const std::string & name, const std::string & key, bool * out_reserved) {
    if (out_reserved) {
        *out_reserved = false;
    }
    std::unique_lock<std::mutex> lk(mutex);
    auto it = mapping.find(name);
    if (it == mapping.end()) {
        return -1;
    }
    auto & inst = it->second;

    // devices held by live replicas of any model
    std::vector<std::string> occupied;
    size_t n_loaded = 0;
    for (const auto & [other_name, other] : mapping) {
        for (const auto & r : other.replicas) {
            if (r.is_running()) {
                if (!r.device.empty()) {
                    for (const auto & dev : string_split<std::string>(r.device, ',')) {
                        occupied.push_back(dev);
                    }
                }
                if (other_name == name) {
                    n_loaded++;
                }
            }
        }
    }
    for (const auto & [dev, key] : device_reservations) {
        occupied.push_back(dev);
    }

    // a replica with a queued waiter or an in-flight load is spoken for, even while it
    // still reads UNLOADED (the spawn happens under the load queue, not here)
    std::vector<int> excluded;
    for (const auto & r : inst.replicas) {
        if (sched->has_queue_entry(name, r.id)) {
            excluded.push_back(r.id);
        }
    }
    int rid = server_place_replica(inst.replicas, occupied, std::max(1, inst.meta.dupe_max), n_loaded, excluded, inst.meta.own_device);
    if (rid >= 0) {
        if (rid < (int) inst.replicas.size()) {
            auto & rep = inst.replicas[rid];
            // rule 1 returned a ready unowned replica: a concurrent place_replica would
            // otherwise claim it, hold it with a reservation until the caller binds
            if (rep.owner_hash.empty() && rep.req_count == 0 && rep.is_ready_or_sleep()) {
                rep.req_count++;
                if (out_reserved) {
                    *out_reserved = true;
                }
            }
        }
        return rid;
    }

    // ownership swap: hand an idle loaded replica of this model to the incoming session
    // instead of killing a process; the weights stay, the slot-reset command publishes the
    // outgoing session's state child-side and clears the slots for the incoming one
    int swap_id = -1;
    for (const auto & r : inst.replicas) {
        if (!r.is_ready() || r.req_count != 0 || stopping_models.count(server_replica_key(name, r.id))
                || std::find(excluded.begin(), excluded.end(), r.id) != excluded.end()) {
            continue;
        }
        if (swap_id < 0 || r.last_used < inst.replicas[swap_id].last_used) {
            swap_id = r.id;
        }
    }
    if (swap_id >= 0) {
        auto & rep = inst.replicas[swap_id];
        // the reservation stays held past the return: a concurrent place_replica would
        // otherwise claim the unowned replica through its rule 1, the caller releases it
        // after the incoming session is bound
        rep.req_count++;
        if (out_reserved) {
            *out_reserved = true;
        }
        const std::string outgoing = rep.owner_hash;
        if (session_store && !outgoing.empty()) {
            json state = json{};
            state["hook"] = "slot-reset";
            state["ts_ms"] = ggml_time_ms();
            session_store->persist(name, swap_id, outgoing, state);
        }
        rep.owner_hash.clear();
        conv_models.forget_replica(name, swap_id);
        metric_ownership_swap.fetch_add(1);
        SRV_INF("ownership swap model=%s replica=%d from_owner=[%s] to_owner=[%s] device=[%s]\n",
                name.c_str(), swap_id, outgoing.c_str(), key.c_str(), rep.device.c_str());
        monitor->slot_reset(name, swap_id);
        return swap_id;
    }

    // nothing free and nothing to hand over: evict the LRU idle replica of this model
    // (persist hook inside), it gets re-spawned over. an unrelated model's replica is never
    // a victim here: its eviction cannot resolve this requester's admission, the caller queues
    auto victim = sched->pick_victim_model(lk, name);
    if (victim.empty()) {
        return -1; // everything busy, the caller queues
    }
    evict_replica(victim.name, victim.replica_id, victim.owner_hash);

    // wait for the exit to be recorded before the caller binds its session on this replica:
    // the exit handler forgets the replica's tracker entries, which would erase the fresh
    // binding and fail the ticket check
    const std::string victim_key = server_replica_key(victim.name, victim.replica_id);
    const int64_t deadline = ggml_time_ms() + 30000;
    while (ggml_time_ms() < deadline) {
        auto vit = mapping.find(victim.name);
        if (vit != mapping.end()
                && !vit->second.replicas[victim.replica_id].is_running()
                && stopping_models.count(victim_key) == 0) {
            break;
        }
        cv.wait_for(lk, std::chrono::milliseconds(100));
    }
    return victim.replica_id;
}

void server_models::signal_session_restore(const std::string & name, int replica_id, const std::string & key) {
    if (!session_store || key.empty()) {
        return;
    }
    json state = json{};
    if (session_store->restore(name, replica_id, key, state)) {
        metric_session_restore.fetch_add(1);
        SRV_INF("session restore record for model=%s replica=%d owner=[%s]\n",
                name.c_str(), replica_id, key.c_str());
    }
}

void server_models::log_placement(const std::string & key, const std::string & name, int replica_id, const std::string & why) {
    std::string device;
    {
        std::lock_guard<std::mutex> lk(mutex);
        auto it = mapping.find(name);
        if (it != mapping.end()) {
            device = it->second.replicas[replica_id].device;
        }
    }
    SRV_INF("Session [%s] -> Model [%s] -> Replica [%d] -> Device [%s] at [%" PRId64 "] why=%s\n",
            key.c_str(), name.c_str(), replica_id, device.c_str(), ggml_time_ms(), why.c_str());
}

void server_models::command_replica_sleep(const std::string & name, const replica_t & rep) {
    // persist before the context goes away, ownership is kept across sleep
    if (session_store && !rep.owner_hash.empty()) {
        json state = json{};
        state["hook"] = "sleep";
        state["ts_ms"] = ggml_time_ms();
        session_store->persist(name, rep.id, rep.owner_hash, state);
    }
    metric_replica_sleep.fetch_add(1);
    monitor->sleep(name, rep.id);
}

// retry cadence and cap for a sleep command whose completion ack never arrives: an episode
// sends at most SLEEP_MAX_RETRIES commands, then waits for a new idle period
static constexpr int64_t SLEEP_RETRY_MS    = 10 * 1000;
static constexpr int     SLEEP_MAX_RETRIES = 3;

// one router-forced sleep episode per replica: the command is sent once per idle period,
// identified by rep.last_active. Completion is the child's SLEEPING status, not the
// command receipt. A new idle period replaces a stale episode, so a late ack of an old
// episode cannot suppress or overwrite the newer one.
struct sleep_episode_t {
    int64_t active      = -1; // the rep.last_active this episode was opened for
    int     retries     = 0;  // commands sent so far
    int64_t next_try_ms = 0;  // earliest time of the next retry
    bool    closed      = false; // completed, given up, or cancelled: no more sends in this episode
};

// guarded by server_models::mutex, only dupe_sleep_loop() touches this
static std::map<std::string, sleep_episode_t> s_sleep_episodes;

void server_models::dupe_sleep_loop() {
    while (!dupe_sleep_stop.load()) {
        std::unique_lock<std::mutex> lk(mutex);
        cv.wait_for(lk, std::chrono::milliseconds(500));
        const int64_t now = ggml_time_ms();
        for (auto & [name, inst] : mapping) {
            // the per-model key overrides the router-global --model-dupe-sleep-idle-seconds
            const int64_t idle_ms = (int64_t) inst.meta.dupe_sleep_idle_seconds * 1000;
            if (idle_ms <= 0) {
                continue;
            }
            // replicas at or below the warm floor are never slept
            size_t n_running = 0;
            for (const auto & rep : inst.replicas) {
                if (rep.is_running()) {
                    n_running++;
                }
            }
            if ((int) n_running <= inst.effective_dupe_min(base_params.model_dupe_min)) {
                continue;
            }
            for (auto & rep : inst.replicas) {
                const std::string rep_key = server_replica_key(name, rep.id);
                sleep_episode_t & ep = s_sleep_episodes[rep_key];
                if (ep.active != rep.last_active) {
                    // a new idle period or a respawn: open a fresh episode, a pending one is stale
                    ep = sleep_episode_t{ rep.last_active, 0, 0, false };
                }
                if (rep.status == SERVER_MODEL_STATUS_SLEEPING) {
                    ep.closed = true; // the child reported the completed transition
                    continue;
                }
                if (rep.status != SERVER_MODEL_STATUS_LOADED) {
                    s_sleep_episodes.erase(rep_key); // the replica is gone, drop its episode state
                    continue;
                }
                if (rep.req_count != 0) {
                    continue;
                }
                if (stopping_models.count(rep_key)) {
                    ep.closed = true;
                    continue;
                }
                if (sched->find_any(name)) {
                    continue; // a queued request wants this model
                }
                if (now - rep.last_active <= idle_ms) {
                    continue;
                }
                if (ep.closed || ep.retries >= SLEEP_MAX_RETRIES || now < ep.next_try_ms) {
                    continue;
                }
                command_replica_sleep(name, rep);
                ep.retries++;
                ep.next_try_ms = now + SLEEP_RETRY_MS;
                if (ep.retries >= SLEEP_MAX_RETRIES) {
                    ep.closed = true; // the command or its ack was lost, give up on this episode
                }
            }
        }
    }
}

//
// server_models_sse
//


// RAII wrapper similar to server_response_reader, but doesn't use server_queue
static std::atomic<int> sse_client_id_counter = 0;
struct server_models_sse_client {
    server_response & queue_results;
    int client_id;
    server_models_sse_client(server_response & q)
            : queue_results(q), client_id(sse_client_id_counter.fetch_add(1, std::memory_order_relaxed)) {
        SRV_DBG("new SSE client connected, assigned client_id=%d\n", client_id);
        queue_results.add_waiting_task_id(client_id);
    }
    ~server_models_sse_client() {
        SRV_DBG("SSE client disconnected, removing client_id=%d\n", client_id);
        queue_results.remove_waiting_task_id(client_id);
    }

    // return nullptr if should_stop() is true before receiving a result
    // note: if one error is received, it will stop further processing and return error result
    server_task_result_ptr next(const std::function<bool()> & should_stop) {
        while (true) {
            static const int http_polling_seconds = 1; // check should_stop every 1 second
            server_task_result_ptr result = queue_results.recv_with_timeout({client_id}, http_polling_seconds);
            if (result == nullptr) {
                // timeout, check stop condition
                if (should_stop()) {
                    return nullptr;
                }
                // continue waiting otherwise
            } else {
                SRV_DBG("recv result for client_id=%d: %s\n", client_id, safe_json_to_str(result->to_json()).c_str());
                return result;
            }
        }
        // should not reach here
    }
};

void server_models_sse::notify(const std::string & event, const std::string & model_id, const json & data) {
    std::unique_ptr<server_task_result_router> result = std::make_unique<server_task_result_router>();
    result->data = {
        {"model", model_id},
        {"event", event},
    };
    if (!data.is_null()) {
        result->data["data"] = data;
    }
    SRV_DBG("notifying SSE clients about event '%s' for model '%s': %s\n", event.c_str(), model_id.c_str(), safe_json_to_str(result->data).c_str());
    // under the lock, so that a client connecting meanwhile gets this event either replayed or queued, not both
    std::lock_guard<std::mutex> lk(mutex);
    if (replay_last) {
        last_event = result->data;
    }
    queue.broadcast(std::move(result));
}

server_http_context::handler_t server_models_sse::make_handler(std::function<bool()> should_stop) {
    return [this, should_stop = std::move(should_stop)](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();
        res->status = 200;
        res->content_type = "text/event-stream";
        std::shared_ptr<server_models_sse_client> sse_client;
        std::string pending; // the replayed event, sent first
        {
            std::lock_guard<std::mutex> lk(mutex);
            sse_client = std::make_shared<server_models_sse_client>(queue);
            if (replay_last && !last_event.is_null()) {
                pending = "data: " + safe_json_to_str(last_event) + "\n\n";
            }
        }
        res->next = [should_stop, sse_client, pending = std::move(pending), &req](std::string & output) mutable -> bool {
            if (!pending.empty()) {
                output = std::move(pending);
                pending.clear();
                return true;
            }
            auto result = sse_client->next([&]() {
                return should_stop() || req.should_stop();
            });
            if (result == nullptr) {
                return false; // client disconnected or should_stop
            }
            output = "data: " + safe_json_to_str(result->to_json()) + "\n\n";
            return true; // listen for the next event
        };
        return res;
    };
}

//
// server_models_routes
//

static void res_ok(std::unique_ptr<server_http_res> & res, const json & response_data) {
    res->status = 200;
    res->data = safe_json_to_str(response_data);
}

static void res_err(std::unique_ptr<server_http_res> & res, const json & error_data) {
    res->status = json_value(error_data, "code", 500);
    res->data = safe_json_to_str({{ "error", error_data }});
}

static bool router_validate_model(std::string & name, server_models & models, bool models_autoload, std::unique_ptr<server_http_res> & res) {
    if (name.empty()) {
        res_err(res, format_error_response("model name is missing from the request", ERROR_TYPE_INVALID_REQUEST));
        return false;
    }
    auto view = models.get_view(name);
    if (!view.has_value()) {
        res_err(res, format_error_response(string_format("model '%s' not found", name.c_str()), ERROR_TYPE_INVALID_REQUEST));
        return false;
    }
    // resolve alias to canonical model name
    name = view->meta.name;
    if (!models_autoload && !view->running) {
        res_err(res, format_error_response("model is not loaded", ERROR_TYPE_INVALID_REQUEST));
        return false;
    }
    return true;
}

// case-insensitive scan for one header name, same contract as
// server_stream_conv_id_from_headers but with a configurable name
static std::string conv_id_from_headers_named(const std::map<std::string, std::string> & headers, const std::string & target) {
    std::string lower_target = target;
    for (auto & c : lower_target) {
        c = (char) std::tolower((unsigned char) c);
    }
    for (const auto & [hk, hv] : headers) {
        if (hk.size() != lower_target.size()) {
            continue;
        }
        bool match = true;
        for (size_t i = 0; i < hk.size(); ++i) {
            char c = hk[i];
            if (c >= 'A' && c <= 'Z') {
                c = char(c + 32);
            }
            if (c != lower_target[i]) {
                match = false;
                break;
            }
        }
        if (match) {
            return hv;
        }
    }
    return std::string();
}

static bool is_autoload(const common_params & params, const server_http_req & req) {
    std::string autoload = req.get_param("autoload");
    if (autoload.empty()) {
        return params.models_autoload;
    } else {
        return autoload == "true" || autoload == "1";
    }
}

// percent encode one query or path component, covers reserved chars without pulling in
// httplib::detail. used by the stream routes to forward conversation_id to children safely
static std::string encode_qs(const std::string & in) {
    std::string out;
    out.reserve(in.size() * 3);
    for (unsigned char c : in) {
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                 || c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            out.push_back(char(c));
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out.append(buf, 3);
        }
    }
    return out;
}

// resolve the child that owns a conversation's stream session via the conv_id -> model map
// populated when the POST was routed. single map lookup on the hashed session key, then the
// owning replica's port, no polling and no parsing of the conv id. returns nullopt when nothing
// maps, the caller answers not found and the client recovers
struct conv_owner_t {
    std::string name;
    int         replica_id;
    int         port;
};

static std::optional<conv_owner_t> resolve_child_for_conv(
        server_models & models, const std::string & conversation_id) {
    if (conversation_id.empty()) {
        return std::nullopt;
    }
    auto tracked = models.conv_models.lookup(server_session_key_of(conversation_id));
    if (!tracked.has_value()) {
        return std::nullopt;
    }
    auto view = models.get_view(tracked->model);
    if (!view.has_value() || tracked->replica_id < 0 || tracked->replica_id >= (int) view->replicas.size()) {
        return std::nullopt; // legacy -1 entries have no fixed owner child
    }
    const auto & rep = view->replicas[tracked->replica_id];
    if (!rep.is_ready_or_sleep()) {
        return std::nullopt;
    }
    return conv_owner_t { view->meta.name, tracked->replica_id, rep.port };
}


// parse an integer preset option, rejecting negative or out-of-range values and trailing characters that std::stoi would silently accept
static bool parse_preset_int(const std::string & str, int64_t min_value, int64_t max_value, int64_t & value) {
    try {
        size_t pos = 0;
        const int64_t parsed = std::stoll(str, &pos);
        if (pos != str.size() || parsed < min_value || parsed > max_value) {
            return false;
        }
        value = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

// read an integer option from the model preset (the per-model values with the router's explicit CLI args applied on top); returns false when the option is set but invalid, and leaves value untouched when it is not set
static bool read_preset_int(const common_preset & preset, const char * key, int64_t min_value, int64_t max_value, int64_t & value) {
    std::string str;
    if (!preset.get_option(key, str)) {
        return true;
    }
    return parse_preset_int(str, min_value, max_value, value);
}

// the slot context a model will report once loaded, computed from its resolved configuration with the same steps the child applies when it starts (see server_context::n_ctx_slot): an auto --parallel becomes 4 slots over a unified KV cache, --kv-unified-per-slot sizes the KV pool when no ctx size is pinned, a ctx size of 0 allocates the trained maximum, the total is padded to a multiple of 256 and split by --parallel, and the result is capped by --kv-unified-per-slot and by the trained maximum
static uint32_t resolve_slot_context_length(const server_model_meta & meta, const common_params & params) {
    if (meta.n_ctx_train == 0) {
        return 0;
    }

    int64_t n_ctx = params.n_ctx;
    int64_t n_parallel = params.n_parallel;
    int64_t kv_unified_per_slot = params.kv_unified_per_slot;
    // the child parses these with std::stoi, so an invalid preset value makes it load with a different size or fail: report nothing rather than guess
    if (!read_preset_int(meta.preset, "LLAMA_ARG_CTX_SIZE", 0, INT32_MAX, n_ctx) ||
        !read_preset_int(meta.preset, "LLAMA_ARG_N_PARALLEL", -1, INT32_MAX, n_parallel) || n_parallel == 0 ||
        !read_preset_int(meta.preset, "LLAMA_ARG_KV_UNIFIED_PER_SLOT", 0, INT32_MAX, kv_unified_per_slot)) {
        return 0;
    }
    // a ctx size set in the merged preset (per-model, or the router's CLI value applied on top) wins over the router params, including 0 (the trained maximum)
    std::string ctx_size;
    const bool ctx_size_resolved = meta.preset.get_option("LLAMA_ARG_CTX_SIZE", ctx_size);
    if (n_ctx < 0) {
        n_ctx = 0;
    }

    std::string kv_unified_str;
    bool kv_unified = meta.preset.get_option("LLAMA_ARG_KV_UNIFIED", kv_unified_str)
        ? common_arg_utils::is_truthy(kv_unified_str)
        : params.kv_unified;

    if (n_parallel < 0) {
        // --parallel auto: the child starts 4 slots over a unified KV cache
        n_parallel = 4;
        kv_unified = true;
    }
    if (kv_unified_per_slot > 0 && n_ctx == 0 && !ctx_size_resolved) {
        // no ctx size pinned: the child sizes the KV pool from the per-slot limit
        n_ctx = n_parallel * kv_unified_per_slot;
    }
    if (n_ctx > INT32_MAX) {
        return 0;
    }

    uint32_t total = n_ctx == 0 ? meta.n_ctx_train : uint32_t(n_ctx);
    total = GGML_PAD(total, 256);

    uint32_t slot = kv_unified
        ? total
        : GGML_PAD(total / uint32_t(std::max<int64_t>(1, n_parallel)), 256);

    if (kv_unified_per_slot > 0) {
        slot = std::min(slot, uint32_t(kv_unified_per_slot));
    }
    return std::min(slot, meta.n_ctx_train);
}

void server_models_routes::init_routes() {
    if (!common_subproc::is_supported()) {
        throw std::runtime_error("subprocess is not enabled on this build");
    }

    this->get_router_props = [this](const server_http_req & req) {
        std::string name = req.get_param("model");
        if (name.empty()) {
            // main instance
            auto res = std::make_unique<server_http_res>();
            json props = {
                // TODO: add support for this in Llama Chat
                {"role",                 "router"},
                {"max_instances",        params.models_max},
                {"models_autoload",      params.models_autoload},
                {"model_dupe_min",       params.model_dupe_min},
                // this is a dummy response to make sure the UI doesn't break
                {"model_alias", "llama-server"},
                {"model_path",  "none"},
                {"default_generation_settings", {
                    {"params", json{}},
                    {"n_ctx",  0},
                }},
                // New key
                {"ui_settings",          ui_settings},
                {"build_info",           std::string(llama_build_info())},
                {"cors_proxy_enabled",   params.ui_mcp_proxy},
            };
            if (!params.server_connect_code.empty()) {
                props["connect_code"] = params.server_connect_code;
            }
            res_ok(res, props);
            return res;
        }
        return proxy_get(req);
    };

    this->proxy_get = [this](const server_http_req & req) {
        std::string method = "GET";
        std::string name = req.get_param("model");
        bool autoload = is_autoload(params, req);
        auto error_res = std::make_unique<server_http_res>();
        if (!router_validate_model(name, models, autoload, error_res)) {
            return error_res;
        }
        int rid = -1;
        bool reserved = false;
        if (autoload) {
            models.ensure_model_ready(name, req.should_stop, &rid, &reserved);
        }
        return models.proxy_request(req, method, name, rid, false, false, reserved);
    };

    this->proxy_ws = [this](const server_http_req & req, server_http_context::ws_conn & conn) {
        std::string name = req.get_param("model");
        bool autoload = is_autoload(params, req);
        auto error_res = std::make_unique<server_http_res>();
        if (!router_validate_model(name, models, autoload, error_res)) {
            // error_res holds {"error": {...}}, send it as a websocket error event
            json err = json::parse(error_res->data);
            err["type"] = "error";
            conn.send(safe_json_to_str(err));
            conn.close();
            return;
        }
        int rid = -1;
        bool reserved = false;
        if (autoload) {
            models.ensure_model_ready(name, req.should_stop, &rid, &reserved);
        }
        models.proxy_ws(req, conn, name, rid, reserved);
    };

    this->proxy_post = [this](const server_http_req & req) {
        std::string method = "POST";
        json body = json::parse(req.body);
        std::string name = json_value(body, "model", std::string());
        bool autoload = is_autoload(params, req);
        auto error_res = std::make_unique<server_http_res>();
        if (!router_validate_model(name, models, autoload, error_res)) {
            return error_res;
        }

        // the session key is the hashed, length-limited header value; the raw value is
        // never stored or logged
        const std::string conv_id = conv_id_from_headers_named(req.headers, params.model_dupe_session_header);
        // presence only, never the value: tells a missing header apart from other causes
        SRV_DBG("proxy_post model=%s session header '%s' present=%s\n",
                name.c_str(), params.model_dupe_session_header.c_str(), conv_id.empty() ? "no" : "yes");
        std::string key = models.session_key_of(conv_id);

        if (params.model_dupe_affinity && !key.empty()) {
            // ttl expiry releases the entry and the owner binding it held
            if (auto stale = models.conv_models.take_if_expired(key, ggml_time_ms())) {
                SRV_DBG("session %s expired, unbinding owner of model=%s replica=%d\n",
                        key.c_str(), stale->model.c_str(), stale->replica_id);
                models.unbind_owner(stale->model, stale->replica_id, key);
            }
            // affinity hit: the owning replica serves the session again
            auto entry = models.conv_models.lookup(key);
            if (entry.has_value() && entry->model == name && entry->replica_id >= 0) {
                auto view = models.get_view(name);
                if (view.has_value() && entry->replica_id < (int) view->replicas.size()
                        && view->replicas[entry->replica_id].is_ready_or_sleep()) {
                    uint64_t ticket = models.conv_models.remember(key, name, entry->replica_id);
                    auto should_stop = ticket == 0 ? req.should_stop : nullptr;
                    int rid = entry->replica_id;
                    bool reserved = false;
                    bool waited = autoload && models.ensure_model_ready(name, should_stop, &rid, &reserved);
                    if (ticket != 0) {
                        auto cause = server_models::conv_model_tracker::ticket_death::stopped;
                        if (!models.conv_models.alive(key, ticket, &cause)) {
                            models.release_reserved(name, rid);
                            auto status = ticket_death_status(cause);
                            res_err(error_res, format_error_response(status.first, status.second));
                            return error_res;
                        }
                    }
                    // the session rejoins a slept replica: surface its persisted record,
                    // the child's cache tiers decide what is actually reused on the next prompt
                    if (view->replicas[entry->replica_id].status == SERVER_MODEL_STATUS_SLEEPING) {
                        models.signal_session_restore(name, entry->replica_id, key);
                    }
                    models.log_placement(key, name, rid, "affinity-hit");
                    models.metric_affinity_hits.fetch_add(1);
                    return models.proxy_request(req, method, name, rid, true, waited && ticket != 0, reserved);
                }
                // owner dead or unloaded: fall through to placement
            }

            // new or orphaned session: place, bind, then load if needed
            bool placed_reserved = false;
            int rid = models.place_replica(name, key, &placed_reserved);
            uint64_t ticket = models.conv_models.remember(key, name, rid);
            if (rid >= 0) {
                models.bind_owner(name, rid, key);
                // the reservation is held across the bind, not released here: the proxy
                // handoff consumes it, so the freshly bound replica is never reclaimable
            }
            auto should_stop = ticket == 0 ? req.should_stop : nullptr;
            bool reserved = placed_reserved;
            bool waited = false;
            try {
                waited = autoload && models.ensure_model_ready(name, should_stop, &rid, &reserved, placed_reserved ? rid : -1);
            } catch (...) {
                // abandoned before it was served: ensure_model_ready already released the
                // reservation it held, no child-side session to preserve
                models.unbind_owner(name, rid, key);
                models.conv_models.forget(key);
                throw;
            }
            // place may have queued the request (rid -1): record the replica ensure resolved
            if (rid >= 0) {
                ticket = models.conv_models.remember(key, name, rid);
                models.bind_owner(name, rid, key);
            }
            if (!models.admission_seam_key.empty()) {
                // test seam: a competing arrival steals the freshly bound replica in the
                // re-bind->handoff window; only a held reservation keeps it off the swap list
                bool comp_reserved = false;
                int comp_rid = models.place_replica(name, models.admission_seam_key, &comp_reserved);
                if (comp_rid >= 0 && comp_reserved) {
                    models.release_reserved(name, comp_rid);
                }
            }
            if (models.admission_seam_cancel) {
                // test seam: an explicit client cancel (DELETE /v1/stream) lands in the
                // bind->handoff window while the reservation is held
                models.conv_models.forget(key);
            }
            if (ticket != 0) {
                auto cause = server_models::conv_model_tracker::ticket_death::stopped;
                if (!models.conv_models.alive(key, ticket, &cause)) {
                    models.release_reserved(name, rid);
                    auto status = ticket_death_status(cause);
                    res_err(error_res, format_error_response(status.first, status.second));
                    return error_res;
                }
            }
            models.log_placement(key, name, rid, "affinity-miss");
            models.metric_affinity_misses.fetch_add(1);
            return models.proxy_request(req, method, name, rid, true, waited && ticket != 0, reserved);
        }

        // legacy path: no session header, byte-identical to the pre-dupe behavior
        uint64_t ticket = models.conv_models.remember(key, name, -1);
        auto should_stop = ticket == 0 ? req.should_stop : nullptr;
        int rid = -1;
        bool reserved = false;
        bool waited = autoload && models.ensure_model_ready(name, should_stop, &rid, &reserved);
        if (ticket != 0) {
            auto cause = server_models::conv_model_tracker::ticket_death::stopped;
            if (!models.conv_models.alive(key, ticket, &cause)) {
                models.release_reserved(name, rid);
                auto status = ticket_death_status(cause);
                res_err(error_res, format_error_response(status.first, status.second));
                return error_res;
            }
        }
        return models.proxy_request(req, method, name, rid, true, waited && ticket != 0, reserved); // update last usage for POST request only
    };

    this->post_router_models_load = [this](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();
        json body = json::parse(req.body);
        std::string name = json_value(body, "model", std::string());
        auto view = models.get_view(name);
        if (!view.has_value()) {
            res_err(res, format_error_response("model is not found", ERROR_TYPE_NOT_FOUND));
            return res;
        }
        if (view->running) {
            res_err(res, format_error_response("model is already running", ERROR_TYPE_INVALID_REQUEST));
            return res;
        }
        models.load(view->meta.name);
        res_ok(res, {{"success", true}});
        return res;
    };

    this->get_router_models = [this](const server_http_req & req) {
        bool reload = !req.get_param("reload", "").empty();
        if (reload) {
            models.load_models();
        }
        auto res = std::make_unique<server_http_res>();
        json models_json = json::array();
        auto all_views = models.get_all_views();
        std::time_t t = std::time(0);
        // a download on its way has no files to resolve yet, only the kinds it pulls
        const auto unfinished = models.unfinished_downloads_get();

        for (const auto & view : all_views) {
            const auto & meta = view.meta;
            if (meta.hidden) {
                continue; // cache model deduplicated by a preset
            }
            json status {
                {"value",  server_model_status_to_string(view.status)},
                {"args",   view.args},
            };
            if (!meta.preset.name.empty()) {
                common_preset preset_copy = meta.preset;
                unset_reserved_args(preset_copy, false);
                preset_copy.unset_option("LLAMA_ARG_HOST");
                preset_copy.unset_option("LLAMA_ARG_PORT");
                preset_copy.unset_option("LLAMA_ARG_ALIAS");
                preset_copy.unset_option("LLAMA_ARG_TAGS");
                status["preset"] = preset_copy.to_ini();
            }
            if (view.failed) {
                status["exit_code"] = view.exit_code;
                status["failed"]    = true;
            }
            bool evicted = false;
            for (const auto & rep : view.replicas) {
                evicted = evicted || rep.evicted;
            }
            if (evicted) {
                status["evicted"] = true; // unloaded to make room, the next request starts it again
            }

            json model_info = json {
                {"id",            meta.name},
                {"aliases",       meta.aliases},
                {"tags",          meta.tags},
                {"object",        "model"},    // for OAI-compat
                {"owned_by",      "llamacpp"}, // for OAI-compat
                {"created",       t},          // for OAI-compat
                {"status",        status},
                {"architecture",  meta.architecture},
                {"source",        server_model_source_to_string(meta.source)},
                {"can_remove",    meta.source == SERVER_MODEL_SOURCE_CACHE},
                // {"need_download", meta.need_download},
                // TODO: add other fields from the GGUF metadata
            };

            // context_length is the per-request usable context window, i.e. the value clients size their requests with
            uint32_t context_length = 0;
            if (view.running && view.loaded_info.is_object()) {
                // a running instance reports its slot context: the allocated ctx size split by --parallel
                const json child_meta = json_value(view.loaded_info, "meta", json::object());
                context_length = json_value(child_meta, "n_ctx", uint32_t(0));
            }
            if (context_length == 0) {
                // not loaded (or the child has not reported yet): compute the slot context the model will run with from its resolved configuration, so the value is the same in every load state
                context_length = resolve_slot_context_length(meta, params);
            }
            if (context_length > 0) {
                model_info["context_length"] = context_length;
            }

            if (models.sched->memory_enabled()) {
                model_info["memory"] = view.memory.to_json();
            }

            // the sidecars a model has on disk, resolved as -hf would load them, for a
            // model that resolves from a HF repo. A download on its way reports the
            // kinds it pulls, as an unfinished one does
            const auto it_unfinished = std::find_if(unfinished.begin(), unfinished.end(),
                [&](const server_unfinished_download & d) { return d.model == meta.name; });
            const std::string hf_repo = model_hf_repo(meta);

            if (it_unfinished != unfinished.end() && replicas_download_status(view.replicas) == SERVER_MODEL_STATUS_DOWNLOADING) {
                model_info["sidecars"] = it_unfinished->sidecars;
            } else if (!hf_repo.empty()) {
                const json cached = cached_sidecars(hf_repo);
                model_info["sidecars"] = cached;

                // the sidecars of an unfinished download of this model that are not on
                // disk yet: a POST with the kind resumes one, a DELETE with it drops it
                if (it_unfinished != unfinished.end()) {
                    std::vector<std::string> incomplete;
                    for (const auto & p : it_unfinished->partials) {
                        if (!p.kind.empty() && !has_sidecar(incomplete, p.kind) &&
                            std::find(cached.begin(), cached.end(), p.kind) == cached.end()) {
                            incomplete.push_back(p.kind);
                        }
                    }
                    if (!incomplete.empty()) {
                        model_info["incomplete_sidecars"] = incomplete;
                    }
                }
            }

            // merge with loaded_info from the child process if available
            if (view.running) {
                for (auto it = view.loaded_info.begin(); it != view.loaded_info.end(); ++it) {
                    if (!model_info.contains(it.key())) {
                        model_info[it.key()] = it.value();
                    }
                }
            }
            models_json.push_back(model_info);
        }

        const json architecture_default = json {
            {"input_modalities",  json::array({"text"})},
            {"output_modalities", json::array({"text"})},
        };

        // a download that never finished has no instance: report it as incomplete so
        // the UI can offer to resume it, without starting anything
        for (const auto & d : unfinished) {
            if (models.has_model(d.model)) {
                continue; // complete, or downloading right now
            }
            models_json.push_back(json {
                {"id",           d.model},
                {"aliases",      json::array()},
                {"tags",         json::array()},
                {"object",       "model"},
                {"owned_by",     "llamacpp"},
                {"created",      t},
                {"status",       json { {"value", server_model_status_to_string(SERVER_MODEL_STATUS_INCOMPLETE)}, {"args", json::array()} }},
                {"architecture", architecture_default},
                {"source",       server_model_source_to_string(SERVER_MODEL_SOURCE_CACHE)},
                {"can_remove",   true},
                {"sidecars",     d.sidecars},
            });
        }

        res_ok(res, {
            {"data", models_json},
            {"object", "list"},
        });
        return res;
    };

    this->post_router_models_unload = [this](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();
        json body = json::parse(req.body);
        std::string name = json_value(body, "model", std::string());
        auto view = models.get_view(name);
        if (!view.has_value()) {
            res_err(res, format_error_response("model is not found", ERROR_TYPE_INVALID_REQUEST));
            return res;
        }
        if (!view->running && replicas_download_status(view->replicas) != SERVER_MODEL_STATUS_DOWNLOADING) {
            res_err(res, format_error_response("model is not running", ERROR_TYPE_INVALID_REQUEST));
            return res;
        }
        models.unload(view->meta.name);
        const std::string wait = req.get_param("wait");
        if (wait == "1" || wait == "true") {
            // a new port means another request already started the model again
            const int port = view->replicas.empty() ? 0 : view->replicas[0].port;
            models.wait(view->meta.name, [port](const server_models::instance_t & inst) {
                return !server_models::instance_running(inst) || inst.replicas[0].port != port;
            });
        }
        res_ok(res, {{"success", true}});
        return res;
    };

    this->get_router_models_sse = models.sse.make_handler([this]() {
        return stopping.load(std::memory_order_relaxed);
    });

    this->post_router_models = [this](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();

        json body = json::parse(req.body);
        std::string name = json_value(body, "model", std::string());
        if (name.empty()) {
            throw std::invalid_argument("model must be a non-empty string");
        }
        const auto sidecars = parse_sidecars(body);

        common_params_model model;
        model.hf_repo = name;

        // validate by fetching metadata, through the plan the download follows
        common_download_hf_plan plan;
        try {
            plan = common_download_get_hf_plan(model, sidecar_download_opts(params, sidecars));
        } catch (...) {
            SRV_ERR("unknown error while validating model '%s'\n", name.c_str());
            // other exceptions will be handled by the outer ex_wrapper()
            throw;
        }

        // a tag that resolves no file has nothing to download
        if (plan.preset.path.empty() && plan.primary.path.empty() && common_download_plan_sidecars(plan).empty()) {
            throw std::invalid_argument("model '" + name + "' resolves no file to download");
        }

        // then, proceed with the actual download; load() decides over an existing entry
        SRV_INF("starting download for model '%s'\n", name.c_str());
        {
            server_models::load_options load_opts;
            load_opts.role = SERVER_ROLE_DOWNLOAD;
            load_opts.custom_meta = server_model_meta{};
            load_opts.custom_meta->source = SERVER_MODEL_SOURCE_CACHE;
            load_opts.custom_meta->name   = name;
            load_opts.sidecars            = sidecars;
            load_opts.partials            = common_download_plan_partials(plan);
            models.load(name, load_opts);
        }

        res_ok(res, {{"success", true}});
        return res;
    };

    this->del_router_models = [this](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();

        std::string name = req.get_param("model");
        if (name.empty()) {
            throw std::invalid_argument("model must be a non-empty string");
        }

        // a sidecar alone goes, the model keeps its files
        std::string sidecar = req.get_param("sidecar");
        if (!sidecar.empty()) {
            check_sidecar(sidecar);
            res_ok(res, {{"success", models.remove_sidecar(name, sidecar)}});
            return res;
        }

        // a download listed from an earlier run has no instance, only its tag and
        // its partial files
        if (!models.has_model(name)) {
            models.unfinished_downloads_remove(name);
            res_ok(res, {{"success", true}});
            return res;
        }

        models.remove(name); // throws on error

        res_ok(res, {{"success", true}});
        return res;
    };

    this->router_stream_get = [this](const server_http_req & req) {
        // GET /v1/stream?conv_id=<id>&from=N. resolve the owning child from the conv_id -> model
        // map, 404 when nothing maps
        auto res = std::make_unique<server_http_res>();
        std::string conv_id = req.get_param("conv_id");
        if (conv_id.empty()) {
            res_err(res, format_error_response("Missing conversation id in path", ERROR_TYPE_INVALID_REQUEST));
            return res;
        }
        std::optional<conv_owner_t> owner = resolve_child_for_conv(models, conv_id);
        if (!owner.has_value()) {
            // a registered conv whose model is still loading earns a retry: the session appears
            // once the load ends and the pending request reaches the child
            auto tracked = models.conv_models.lookup(models.session_key_of(conv_id));
            auto view = tracked.has_value() ? models.get_view(tracked->model) : std::nullopt;
            bool transient = view.has_value() && (view->status == SERVER_MODEL_STATUS_LOADING ||
                                                  view->status == SERVER_MODEL_STATUS_DOWNLOADING ||
                                                  view->status == SERVER_MODEL_STATUS_DOWNLOADED);
            if (transient) {
                res_err(res, format_error_response("Stream owner model is loading, retry later", ERROR_TYPE_UNAVAILABLE));
            } else {
                res_err(res, format_error_response("Stream not found or expired", ERROR_TYPE_NOT_FOUND));
            }
            return res;
        }
        std::string from = req.get_param("from");
        std::string child_path = "/v1/stream?conv_id=" + encode_qs(conv_id);
        if (!from.empty()) {
            child_path += "&from=" + from;
        }
        SRV_TRC("proxying stream resume to model %s on port %d, path=%s\n",
                owner->name.c_str(), owner->port, child_path.c_str());
        auto proxy = std::make_unique<server_http_proxy>(
                "GET",
                "http",
                CHILD_ADDR,
                owner->port,
                child_path,
                child_request_headers(req.headers),
                req.body,
                req.files,
                req.should_stop,
                params.timeout_read,
                params.timeout_write);
        return std::unique_ptr<server_http_res>(std::move(proxy));
    };

    this->router_streams_lookup = [this](const server_http_req & req) {
        // POST /v1/streams/lookup. resolve each requested conv id to its owning child via the
        // map, group the ids per child, and query only the children that actually own some of
        // them instead of fanning out to every ready child. a child only answers for the ids
        // it owns, never lists anything else
        auto res = std::make_unique<server_http_res>();
        std::vector<std::string> requested;
        try {
            json body = json::parse(req.body);
            if (body.contains("conversation_ids") && body["conversation_ids"].is_array()) {
                for (const auto & v : body["conversation_ids"]) {
                    if (v.is_string() && !v.get<std::string>().empty()) {
                        requested.push_back(v.get<std::string>());
                    }
                }
            }
        } catch (const std::exception &) {
            res_ok(res, json::array());
            return res;
        }

        // group requested ids by the child port that owns them, drop ids that map to nothing
        std::unordered_map<int, json> per_child;
        for (const auto & cid : requested) {
            auto owner = resolve_child_for_conv(models, cid);
            if (!owner.has_value()) {
                continue;
            }
            per_child[owner->port].push_back(cid);
        }

        json aggregated = json::array();
        for (auto & [port, ids] : per_child) {
            json child_body = {{"conversation_ids", ids}};
            httplib::Client cli(CHILD_ADDR, port);
            cli.set_connection_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            cli.set_read_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            cli.set_write_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            auto resp = cli.Post("/v1/streams/lookup", child_body.dump(), "application/json");
            if (!resp || resp->status != 200) {
                continue;
            }
            try {
                json child_arr = json::parse(resp->body);
                if (!child_arr.is_array()) {
                    continue;
                }
                for (auto & entry : child_arr) {
                    if (entry.is_object()) {
                        aggregated.push_back(entry);
                    }
                }
            } catch (const std::exception &) {
                continue;
            }
        }
        res_ok(res, aggregated);
        return res;
    };

    this->router_stream_delete = [this](const server_http_req & req) {
        // DELETE /v1/stream?conv_id=<id>. resolve the owning child via the map and forward only to
        // it, evict_and_cancel is idempotent on the child
        auto res = std::make_unique<server_http_res>();
        std::string conv_id = req.get_param("conv_id");
        if (conv_id.empty()) {
            res_err(res, format_error_response("Missing conversation id in path", ERROR_TYPE_INVALID_REQUEST));
            return res;
        }
        std::string child_path = "/v1/stream?conv_id=" + encode_qs(conv_id);
        auto owner = resolve_child_for_conv(models, conv_id);
        // the raw conv id is untrusted: only the hashed key is stored or logged
        std::string key = models.session_key_of(conv_id);
        if (owner.has_value()) {
            httplib::Client cli(CHILD_ADDR, owner->port);
            cli.set_connection_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            cli.set_read_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            cli.set_write_timeout(0, STREAM_LOOKUP_TIMEOUT_MS * 1000);
            auto resp = cli.Delete(child_path.c_str());
            (void) resp; // the child logs its own miss when the session is unknown there
        } else if (auto tracked = models.conv_models.lookup(key); tracked.has_value()) {
            // the entry exists but its model is still loading: the release below erases it,
            // which cancels the request parked in proxy_post before the generation starts
            SRV_INF("router stop for session [%s] while model name=%s is loading, cancelling the pending request\n",
                    key.c_str(), tracked->model.c_str());
        } else {
            SRV_WRN("router stop for unknown session [%s], no owning child in the conv map\n",
                    key.c_str());
        }
        // drop the tracking entry, the session is being torn down
        models.release_session(key);
        res->status = 204;
        res->content_type = "application/json";
        return res;
    };

    this->get_router_metrics = [this](const server_http_req & req) {
        auto res = std::make_unique<server_http_res>();
        std::stringstream out;

        // with ?model= the child's own /metrics output is appended; its series names do not
        // overlap the router_* ones, so no dedup is needed
        std::string name = req.get_param("model");
        std::optional<int> child_metrics_port;
        if (!name.empty()) {
            auto view = models.get_view(name);
            if (!view.has_value()) {
                res_err(res, format_error_response(string_format("model '%s' not found", name.c_str()), ERROR_TYPE_INVALID_REQUEST));
                return res;
            }
            for (const auto & rep : view->replicas) {
                if (rep.is_ready_or_sleep()) {
                    child_metrics_port = rep.port;
                    break;
                }
            }
        }

        auto add = [&out](const char * type, const char * name, const char * desc, double value) {
            out << "# HELP llamacpp:" << name << " " << desc << "\n"
                << "# TYPE llamacpp:" << name << " " << type << "\n"
                << "llamacpp:" << name << " " << (int64_t) value << "\n";
        };

        add("counter", "router_session_affinity_hits_total",   "Requests routed to their owning replica", (double) models.metric_affinity_hits.load());
        add("counter", "router_session_affinity_misses_total", "Requests placed on a new replica",        (double) models.metric_affinity_misses.load());
        add("counter", "router_replica_spawned_total",          "Replica children spawned",                (double) models.metric_replica_spawned.load());
        add("counter", "router_replica_evicted_total",          "Replicas evicted for queued requests",    (double) models.metric_replica_evicted.load());
        add("counter", "router_replica_ownership_swap_total",   "Session ownership handed over on a loaded replica", (double) models.metric_ownership_swap.load());
        add("counter", "router_session_restore_total",          "Rejoining sessions with a persisted state record",  (double) models.metric_session_restore.load());
        add("counter", "router_replica_sleep_forced_total",     "Replicas put to sleep by the router",     (double) models.metric_replica_sleep.load());

        // labeled gauges: one time series per replica
        std::string labels;
        for (const auto & view : models.get_all_views()) {
            for (const auto & rep : view.replicas) {
                if (!rep.is_running()) {
                    continue;
                }
                labels = "{model=\"" + view.meta.name + "\", replica=\"" + std::to_string(rep.id)
                       + "\", device=\"" + rep.device + "\"}";
                out << "llamacpp:router_replica_req_count"    << labels << " " << rep.req_count    << "\n"
                    << "llamacpp:router_replica_last_used_ms" << labels << " " << rep.last_used    << "\n"
                    << "llamacpp:router_replica_state"        << labels << " " << (int) rep.status << "\n";
            }
        }

        if (child_metrics_port.has_value()) {
            httplib::Client cli(CHILD_ADDR, *child_metrics_port);
            cli.set_connection_timeout(0, METRICS_PROXY_TIMEOUT_MS * 1000);
            cli.set_read_timeout(0, METRICS_PROXY_TIMEOUT_MS * 1000);
            // children enforce their own --api-key: forward the client credentials, same as the other proxies
            const auto child_headers = child_request_headers(req.headers);
            httplib::Headers headers(child_headers.begin(), child_headers.end());
            auto resp = cli.Get("/metrics", headers);
            // unreachable or metrics-disabled child: keep the router-only output
            if (resp && resp->status == 200) {
                if (!resp->body.empty() && resp->body.back() != '\n') {
                    out << '\n';
                }
                out << resp->body;
            }
        }

        res->status = 200;
        res->content_type = "text/plain; version=0.0.4";
        res->data = out.str();
        return res;
    };
}



//
// server_http_proxy
//

static std::string to_lower_copy(const std::string & value) {
    std::string lowered(value.size(), '\0');
    std::transform(value.begin(), value.end(), lowered.begin(), [](unsigned char c) { return std::tolower(c); });
    return lowered;
}

static bool should_strip_proxy_header(const std::string & header_name) {
    // Headers that get duplicated when router forwards child responses
    if (header_name == "server" ||
        header_name == "transfer-encoding" ||
        header_name == "content-length" || // quick fix for https://github.com/ggml-org/llama.cpp/issues/17710
        header_name == "keep-alive") {
        return true;
    }

    // Router injects CORS, child also sends them: duplicate
    if (header_name.rfind("access-control-", 0) == 0) {
        return true;
    }

    return false;
}

static std::string generate_multipart_boundary() {
    thread_local std::mt19937 gen(std::random_device{}());
    static const char chars[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    std::uniform_int_distribution<> dis(0, sizeof(chars) - 2);
    std::string boundary = "----llama-cpp-proxy-";
    for (int i = 0; i < 16; i++) {
        boundary += chars[dis(gen)];
    }
    return boundary;
}

static std::string build_multipart_body(
        const json & form_fields,
        const std::map<std::string, uploaded_file> & files,
        const std::string & boundary) {
    static auto sanitize_field = [](const std::string & text) {
        std::string result;
        result.reserve(text.size());
        for (char c : text) {
            if (c != '\n' && c != '\r' && c != '"') {
                result += c;
            }
        }
        return result;
    };

    std::ostringstream body;

    for (const auto & [key, value] : form_fields.items()) {
        if (value.is_array()) {
            for (const auto & item : value) {
                body << "--" << boundary << "\r\n";
                body << "Content-Disposition: form-data; name=\"" << sanitize_field(key) << "\"\r\n";
                body << "\r\n";
                if (!item.is_string()) {
                    throw std::invalid_argument("expected string");
                }
                body << item.get<std::string>() << "\r\n";
            }
        } else {
            body << "--" << boundary << "\r\n";
            body << "Content-Disposition: form-data; name=\"" << sanitize_field(key) << "\"\r\n";
            body << "\r\n";
            if (!value.is_string()) {
                throw std::invalid_argument("expected string");
            }
            body << value.get<std::string>() << "\r\n";
        }
    }

    for (const auto & [key, file] : files) {
        body << "--" << boundary << "\r\n";
        body << "Content-Disposition: form-data; name=\"" << sanitize_field(key) << "\"";
        if (!file.filename.empty()) {
            body << "; filename=\"" << sanitize_field(file.filename) << "\"";
        }
        body << "\r\n";
        if (!file.content_type.empty()) {
            body << "Content-Type: " << sanitize_field(file.content_type) << "\r\n";
        } else {
            body << "Content-Type: application/octet-stream\r\n";
        }
        body << "\r\n";
        body.write(reinterpret_cast<const char*>(file.data.data()), file.data.size());
        body << "\r\n";
    }

    body << "--" << boundary << "--\r\n";
    return body.str();
}

server_http_proxy::server_http_proxy(
        const std::string & method,
        const std::string & scheme,
        const std::string & host,
        int port,
        const std::string & path,
        const std::map<std::string, std::string> & headers,
        const std::string & body,
        const std::map<std::string, uploaded_file> & files,
        const std::function<bool()> should_stop,
        int32_t timeout_read,
        int32_t timeout_write,
        const std::string & resolved_addr
        ) {
    // shared between reader and writer threads
    auto cli  = std::make_shared<httplib::ClientImpl>(host, port);
    auto pipe = std::make_shared<server_pipe<msg_t>>();

    if (scheme == "https") {
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
        cli.reset(new httplib::SSLClient(host, port));
#else
        throw std::runtime_error("HTTPS requested but CPPHTTPLIB_OPENSSL_SUPPORT is not defined");
#endif
    }

    // setup Client
    if (!resolved_addr.empty()) {
        // pin the checked address; a redirect could lead to an unchecked one
        cli->set_direct_hostname_addr_map({{host, resolved_addr}});
    }
    cli->set_follow_location(resolved_addr.empty());
    cli->set_connection_timeout(timeout_read, 0); // use --timeout value instead of hardcoded 5 s
    cli->set_write_timeout(timeout_read, 0); // reversed for cli (client) vs srv (server)
    cli->set_read_timeout(timeout_write, 0);
    this->status = 500; // to be overwritten upon response
    this->cleanup_pipes = [pipe, cli]() {
        pipe->close_read();
        pipe->close_write();
        cli->stop();
    };

    // a response that started streaming and then goes quiet has a stuck generator. end it here
    // instead of holding the replica for the whole read timeout: the proxy destructor releases
    // req_count, which is what unblocks every request queued behind it. a response that never
    // streamed cannot be judged this way and stays on the read timeout
    auto last_chunk_ms = std::make_shared<std::atomic<int64_t>>(0);
    std::function<bool()> stop = [should_stop, last_chunk_ms]() {
        if (should_stop && should_stop()) {
            return true;
        }
        const int64_t last = last_chunk_ms->load();
        return last > 0 && ggml_time_ms() - last > SERVER_STREAM_SILENT_MS;
    };

    // wire up the receive end of the pipe
    this->next = [pipe, stop](std::string & out) -> bool {
        msg_t msg;
        bool has_next = pipe->read(msg, stop);
        if (!msg.data.empty()) {
            out = std::move(msg.data);
        }
        return has_next; // false if EOF or pipe broken
    };

    // build the header message forwarded to the reader thread, stripping internal proxy headers
    auto make_header_msg = [](const httplib::Response & response) {
        msg_t msg;
        msg.status = response.status;
        for (const auto & [key, value] : response.headers) {
            const auto lowered = to_lower_copy(key);
            if (should_strip_proxy_header(lowered)) {
                continue;
            }
            if (lowered == "content-type") {
                msg.content_type = value;
                continue;
            }
            msg.headers[key] = value;
        }
        return msg;
    };

    // true once response_handler has already forwarded the headers
    auto headers_sent = std::make_shared<std::atomic<bool>>(false);

    // wire up the HTTP client
    // note: do NOT capture `this` pointer, as it may be destroyed before the thread ends
    httplib::ResponseHandler response_handler = [pipe, headers_sent, make_header_msg](const httplib::Response & response) {
        headers_sent->store(true);
        return pipe->write(make_header_msg(response)); // send headers first
    };
    httplib::ContentReceiverWithProgress content_receiver = [pipe, last_chunk_ms](const char * data, size_t data_length, size_t, size_t) {
        last_chunk_ms->store(ggml_time_ms());
        // send data chunks
        // returns false if pipe is closed / broken (signal to stop receiving)
        return pipe->write({{}, 0, std::string(data, data_length), ""});
    };

    // when files are present, the body was converted from multipart form data to JSON
    // we need to reconstruct the multipart body for the downstream server
    std::string effective_body = body;
    std::string override_content_type;
    bool has_files = !files.empty();

    if (has_files) {
        json form_fields = json::parse_no_throw(body);
        if (!form_fields.is_discarded()) {
            auto boundary = generate_multipart_boundary();
            effective_body = build_multipart_body(form_fields, files, boundary);
            override_content_type = "multipart/form-data; boundary=" + boundary;
        } else {
            throw std::runtime_error("failed to parse multipart form fields JSON");
        }
    }

    // prepare the request to destination server
    httplib::Request req;
    {
        req.method = method;
        req.path = path;
        for (const auto & [key, value] : headers) {
            const auto lowered = to_lower_copy(key);
            if (lowered == "accept-encoding") {
                // disable Accept-Encoding to avoid compressed responses
                continue;
            }
            if (lowered == "transfer-encoding") {
                // the body is already decoded
                continue;
            }
            if (lowered == "content-length") {
                // let httplib calculate Content-Length from the actual body
                continue;
            }
            if (lowered == "content-type") {
                if (has_files) {
                    // we set our own Content-Type with the new boundary
                    continue;
                }
                // when no files but the original request was multipart,
                // the body is now JSON, so correct the Content-Type
                if (value.find("multipart/form-data") != std::string::npos) {
                    override_content_type = "application/json; charset=utf-8";
                    continue;
                }
            }
            if (lowered == "host") {
                bool is_default_port = (scheme == "https" && port == 443) || (scheme == "http" && port == 80);
                const std::string url_host = common_http_format_host(host);
                req.set_header(key, is_default_port ? url_host : url_host + ":" + std::to_string(port));
            } else {
                req.set_header(key, value);
            }
        }
        req.body = effective_body;
        if (!override_content_type.empty()) {
            req.set_header("Content-Type", override_content_type);
        }
        req.response_handler = response_handler;
        req.content_receiver = content_receiver;
    }

    // start the proxy thread
    SRV_DBG("start proxy thread %s %s\n", req.method.c_str(), req.path.c_str());
    this->thread = std::thread([cli, pipe, req, headers_sent, make_header_msg]() {
        auto result = cli->send(std::move(req));
        if (result.error() != httplib::Error::Success) {
            auto err_str = httplib::to_string(result.error());
            SRV_ERR("http client error: %s\n", err_str.c_str());
            pipe->write({{}, 500, "", ""}); // header
            pipe->write({{}, 0, "proxy error: " + err_str, ""}); // body
        } else if (!headers_sent->load()) {
            // httplib skips response_handler for bodyless statuses like 204, send headers here instead
            pipe->write(make_header_msg(*result));
        }
        pipe->close_write(); // signal EOF to reader
        SRV_DBG("%s", "client request thread ended\n");
    });
    this->thread.detach();

    // wait for the first chunk (headers)
    {
        msg_t header;
        if (pipe->read(header, stop)) {
            SRV_DBG("%s", "received response headers\n");
            this->status  = header.status;
            this->headers = std::move(header.headers);
            if (!header.content_type.empty()) {
                this->content_type = std::move(header.content_type);
            }
        } else {
            SRV_DBG("%s", "no response headers received (request cancelled?)\n");
        }
    }
}
