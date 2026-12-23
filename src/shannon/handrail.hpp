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

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>

namespace shannon {

class HandrailEngine {
public:
    explicit HandrailEngine(HandrailConfig cfg);

    void evaluate(const CollapseResult& result);
    void reset();

    // Install the function HandrailAction::CALLBACK invokes. Without one, a
    // configured CALLBACK action was a silent no-op: the switch arm was a bare
    // `break` with nothing to call, so a failsafe the operator had configured
    // did nothing while still consuming the cooldown window.
    using Callback = std::function<void(const CollapseResult&)>;
    void set_callback(Callback cb);

    int total_collapses()    const;
    int total_expansions()   const;
    int total_oscillations() const;
    int escalated_actions()  const;

private:
    HandrailConfig cfg_;
    std::atomic<int> consecutive_collapses_{0};
    std::atomic<int> total_collapses_{0};
    std::atomic<int> total_expansions_{0};
    std::atomic<int> total_oscillations_{0};
    std::atomic<int> escalated_{0};
    mutable std::mutex action_mutex_;
    // One cooldown stamp per action kind, not one global stamp. With a single
    // stamp the first-collapse ALERT consumed the window and the
    // sustained-collapse KILL it was meant to precede hit !cooldown_ok() and
    // returned, so at any token rate above 1/cooldown the escalation ladder
    // could not reach its second rung.
    static constexpr std::size_t kActionKinds = 7;
    // An eighth action would otherwise be silently suppressed: claim_cooldown
    // returns false for kind >= kActionKinds, so the action would never fire
    // and nothing would fail to compile.
    static_assert(static_cast<std::size_t>(HandrailAction::CALLBACK) + 1 == kActionKinds,
                  "kActionKinds must equal the number of HandrailAction enumerators");
    std::array<std::chrono::steady_clock::time_point, kActionKinds>
        last_action_time_by_kind_;
    Callback callback_;

    void execute_action(HandrailAction action, const CollapseResult& result);
    // Tests and stamps under one lock hold. Split test-then-stamp let two
    // threads both pass the check and both fire a KILL.
    bool claim_cooldown(HandrailAction action);
    void log_event(const char* event_type, const CollapseResult& result);
    void send_signal(int sig, std::optional<pid_t> pid);
    void fire_webhook(const std::string& url, const CollapseResult& result);
};

}  // namespace shannon
