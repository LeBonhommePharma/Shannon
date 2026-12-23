// handrail.cpp — Failsafe handrail engine for Shannon 2.0
//
// Evaluates collapse, expansion, and oscillation events with
// escalation and cooldown logic.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/handrail.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#if defined(__cpp_lib_print)
#include <print>
#endif
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#include <csignal>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>

namespace shannon {

HandrailEngine::HandrailEngine(HandrailConfig cfg)
    : cfg_(std::move(cfg)) {
    // Every kind starts one cooldown period in the past, so the first action of
    // each kind is never suppressed.
    const auto ready = std::chrono::steady_clock::now() -
                       std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                           std::chrono::duration<double>(cfg_.cooldown_seconds + 1.0));
    last_action_time_by_kind_.fill(ready);
}

void HandrailEngine::set_callback(Callback cb) {
    std::lock_guard<std::mutex> lock(action_mutex_);
    callback_ = std::move(cb);
}

void HandrailEngine::evaluate(const CollapseResult& result) {
    // The flags are NOT mutually exclusive. collapse_detector.cpp:265-277
    // deliberately latches `.collapsed` from the threshold verdict *before*
    // `.event` is relabelled to OSCILLATION, and documents `.collapsed` as the
    // verdict consumers should read. Testing `oscillating` first in an
    // if/else-if chain therefore dropped every collapse inside an alternating
    // stretch from total_collapses_ and reset the run length to 0 — exactly the
    // pattern the sustained ladder exists to catch. Measured on 9440eb8: four
    // results with both flags set gave total_collapses=0, escalated=1.
    //
    // So the collapse arm runs first and on its own flag, and the oscillation
    // label is additive rather than exclusive.
    if (result.collapsed) {
        total_collapses_.fetch_add(1, std::memory_order_relaxed);
        const int cc =
            consecutive_collapses_.fetch_add(1, std::memory_order_relaxed) + 1;

        log_event("COLLAPSE", result);

        if (cc == 1) {
            execute_action(cfg_.on_first_collapse, result);
        } else if (cc >= cfg_.sustained_threshold) {
            execute_action(cfg_.on_sustained_collapse, result);
        }
    }

    if (result.oscillating) {
        total_oscillations_.fetch_add(1, std::memory_order_relaxed);
        log_event("OSCILLATION", result);
        execute_action(cfg_.on_oscillation, result);
        // No reset here: an oscillating stretch is made of real collapses, and
        // zeroing the run length on each one is what made the sustained rung
        // unreachable for the alternating pattern.
    }

    if (result.expanded) {
        total_expansions_.fetch_add(1, std::memory_order_relaxed);
        consecutive_collapses_.store(0, std::memory_order_relaxed);
        log_event("EXPANSION", result);
        execute_action(cfg_.on_expansion, result);
    }

    if (!result.collapsed && !result.oscillating && !result.expanded) {
        consecutive_collapses_.store(0, std::memory_order_relaxed);
    }
    // Documented, not changed: the only production caller is
    // TerminalAgent::on_collapse (src/shannon/terminal_agent.cpp:232), wired to
    // the detector's event callback, which fires only on an event. So no
    // event-free token reaches the reset above in the shipped agent, and
    // "consecutive" there means "every collapse since the last expansion", not
    // "in an unbroken run of tokens". A host that wants the stricter reading
    // calls evaluate() on every token, including the quiet ones.
}

void HandrailEngine::reset() {
    consecutive_collapses_.store(0, std::memory_order_relaxed);
    total_collapses_.store(0, std::memory_order_relaxed);
    total_expansions_.store(0, std::memory_order_relaxed);
    total_oscillations_.store(0, std::memory_order_relaxed);
    escalated_.store(0, std::memory_order_relaxed);
}

int HandrailEngine::total_collapses() const {
    return total_collapses_.load(std::memory_order_relaxed);
}

int HandrailEngine::total_expansions() const {
    return total_expansions_.load(std::memory_order_relaxed);
}

int HandrailEngine::total_oscillations() const {
    return total_oscillations_.load(std::memory_order_relaxed);
}

int HandrailEngine::escalated_actions() const {
    return escalated_.load(std::memory_order_relaxed);
}

bool HandrailEngine::claim_cooldown(HandrailAction action) {
    const auto kind = static_cast<std::size_t>(enum_code(action));
    if (kind >= kActionKinds) return false;

    std::lock_guard<std::mutex> lock(action_mutex_);
    const auto now = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double>(now - last_action_time_by_kind_[kind]).count();
    if (elapsed < cfg_.cooldown_seconds) return false;
    // Stamp inside the same lock hold: test-then-stamp let two threads both
    // pass the check and both fire the action.
    last_action_time_by_kind_[kind] = now;
    return true;
}

void HandrailEngine::log_event(const char* event_type, const CollapseResult& result) {
    std::FILE* fp = nullptr;
    const bool is_stderr = (cfg_.log_path.empty() || cfg_.log_path == "/dev/stderr");

    if (is_stderr) {
        fp = stderr;
    } else {
        fp = std::fopen(cfg_.log_path.c_str(), "a");
    }

    if (!fp) return;

#if defined(__cpp_lib_print)
    std::print(fp,
        "[SHANNON HANDRAIL] {} at token {}: "
        "entropy={:.4f} bits, delta={:.4f}, z={}, backend={}\n",
        event_type,
        result.token_index,
        result.entropy,
        result.delta,
        format_z_score(result.z_score),
        enum_code(result.used_backend));
#else
    std::fprintf(fp,
        "[SHANNON HANDRAIL] %s at token %zu: "
        "entropy=%.4f bits, delta=%.4f, z=%s, backend=%d\n",
        event_type,
        result.token_index,
        result.entropy,
        result.delta,
        format_z_score(result.z_score).c_str(),
        static_cast<int>(enum_code(result.used_backend)));
#endif

    if (!is_stderr) std::fclose(fp);
}

void HandrailEngine::send_signal(int sig, std::optional<pid_t> pid) {
    if (!pid.has_value()) return;
    ::kill(pid.value(), sig);
}

void HandrailEngine::execute_action(HandrailAction action, const CollapseResult& result) {
    // A CALLBACK with no handler registered does nothing, so it must not claim
    // the window either -- otherwise a misconfigured engine silently rate-limits
    // an action it never performs, and a handler installed a moment later waits
    // out a cooldown it never earned. Resolved before claim_cooldown for that
    // reason.
    Callback callback;
    if (action == HandrailAction::CALLBACK) {
        std::lock_guard<std::mutex> lock(action_mutex_);
        callback = callback_;
        if (!callback) return;
    }

    if (action != HandrailAction::LOG_ONLY && !claim_cooldown(action)) return;

    switch (action) {
    case HandrailAction::LOG_ONLY:
        break;

    case HandrailAction::ALERT:
        send_signal(SIGUSR1, cfg_.monitored_pid);
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;

    case HandrailAction::THROTTLE:
        if (!cfg_.shmem_path.empty()) {
            std::ofstream ofs(cfg_.shmem_path, std::ios::trunc);
            if (ofs) ofs << "THROTTLE\n";
        }
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;

    case HandrailAction::KILL:
        send_signal(SIGTERM, cfg_.monitored_pid);
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;

    case HandrailAction::COREDUMP:
        send_signal(SIGABRT, cfg_.monitored_pid);
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;

    case HandrailAction::WEBHOOK:
        if (!cfg_.webhook_url.empty()) {
            fire_webhook(cfg_.webhook_url, result);
        }
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;

    case HandrailAction::CALLBACK:
        // Already copied under the lock above, and invoked outside it, so a
        // handler that calls back into the engine cannot deadlock.
        callback(result);
        escalated_.fetch_add(1, std::memory_order_relaxed);
        break;
    default:
        // Corrupt HandrailAction: no-op. assume_unreachable() is UB if
        // storage is out of range, and a default: arm also kills -Wswitch.
        return;
    }

}

[[nodiscard]] static bool webhook_url_is_http(std::string_view url) noexcept {
    return url.starts_with("https://") || url.starts_with("http://");
}

void HandrailEngine::fire_webhook(const std::string& url, const CollapseResult& result) {
    // Scheme allow-list + `--url` so a configured string that looks like a
    // curl flag (`-o/tmp/x`, `--config …`) cannot be option-injected.
    if (!webhook_url_is_http(url)) return;
    const char* event_str = "none";
    if (result.collapsed) event_str = "collapse";
    else if (result.expanded) event_str = "expansion";
    else if (result.oscillating) event_str = "oscillation";

    std::string json = "{\"event\":\"";
    json += event_str;
    json += "\",\"entropy\":";
    json += std::to_string(result.entropy);
    json += ",\"token_index\":";
    json += std::to_string(result.token_index);
    json += ",\"delta\":";
    json += std::to_string(result.delta);
    json += ",\"z_score\":";
    // null, not a number: a zero-variance baseline leaves z undefined, and a
    // consumer parsing this must not read that as a score.
    json += result.z_score.has_value() ? std::to_string(*result.z_score)
                                       : std::string("null");
    json += "}";

    // Documented, not changed: this installs a process-wide SIGCHLD disposition
    // (SIG_IGN | SA_NOCLDWAIT) and never restores it, so after the first webhook
    // the host process can no longer reap any child with wait()/waitpid() --
    // those return ECHILD. It is what keeps the forked curl from becoming a
    // zombie, and changing it would need the engine to reap its own children
    // instead. A host that waits on its own subprocesses should know.
    static std::atomic<bool> sigchld_installed{false};
    if (!sigchld_installed.exchange(true)) {
        struct ::sigaction sa{};
        sa.sa_handler = SIG_IGN;
        sa.sa_flags = SA_NOCLDWAIT;
        ::sigaction(SIGCHLD, &sa, nullptr);
        sigchld_installed = true;
    }

    pid_t pid = ::fork();
    if (pid < 0) return;
    if (pid == 0) {
        ::close(STDIN_FILENO);
        ::close(STDOUT_FILENO);
        ::close(STDERR_FILENO);
        const char* argv[] = {
            "curl", "-s", "-X", "POST",
            "-H", "Content-Type: application/json",
            "-d", json.c_str(),
            "--url", url.c_str(),
            nullptr
        };
        ::execvp("curl", const_cast<char* const*>(argv));
        ::_exit(127);
    }
}

}  // namespace shannon
