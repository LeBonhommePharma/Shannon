// handrail.hpp — Failsafe handrail engine for Shannon 2.0
//
// Evaluates entropy events (collapse, expansion, oscillation) and executes
// configured failsafe actions: alert, throttle, kill, coredump, webhook,
// or user callback.
//
// Supports escalation:
//   first collapse → on_first_collapse action
//   N consecutive collapses → on_sustained_collapse action (with cooldown)
//   expansion → on_expansion action (with cooldown)
//   oscillation → on_oscillation action (with cooldown)
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/types.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>

namespace shannon {

// One quarantined mode. last_known_weight is the Boltzmann weight before
// the live ensemble is renormalized.
struct DeadModeNotice {
    std::size_t complex_index = 0;
    std::size_t pose_index = 0;
    double last_known_weight = 0.0;
    double entropy_contribution_bits = 0.0;
    double collapse_z_score = 0.0;
    const char* reason = "unknown";
};

class HandrailEngine {
public:
    explicit HandrailEngine(HandrailConfig cfg);

    void evaluate(const CollapseResult& result);
    // Quarantine notice. Does not execute KILL/ALERT and does not increment
    // the collapse counters. Existing evaluate() consumers are unchanged.
    void note_dead_mode(const DeadModeNotice& notice);
    void set_dead_mode_callback(std::function<void(const DeadModeNotice&)> callback);
    void reset();

    int total_collapses()    const;
    int total_expansions()   const;
    int total_oscillations() const;
    int escalated_actions()  const;
    int total_dead_modes()   const;
    HandrailVerdict last_verdict() const noexcept;

private:
    HandrailConfig cfg_;
    std::atomic<int> consecutive_collapses_{0};
    std::atomic<int> total_collapses_{0};
    std::atomic<int> total_expansions_{0};
    std::atomic<int> total_oscillations_{0};
    std::atomic<int> escalated_{0};
    std::atomic<int> total_dead_modes_{0};
    HandrailVerdict last_verdict_ = HandrailVerdict::PASS;
    std::function<void(const DeadModeNotice&)> dead_mode_callback_{};
    mutable std::mutex action_mutex_;
    std::chrono::steady_clock::time_point last_action_time_;

    void execute_action(HandrailAction action, const CollapseResult& result);
    bool cooldown_ok() const;
    void log_event(const char* event_type, const CollapseResult& result);
    void send_signal(int sig, std::optional<pid_t> pid);
    void fire_webhook(const std::string& url, const CollapseResult& result);
};

}  // namespace shannon
