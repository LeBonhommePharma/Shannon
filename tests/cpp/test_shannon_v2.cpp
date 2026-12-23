// test_shannon_v2.cpp — GoogleTest suite for Shannon 2.0
//
// Tests: scalar kernels, unified dispatch, collapse detector, handrail,
// TurboQuant, and stream ingestion.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include <gtest/gtest.h>

#include "shannon/config.hpp"
#include "shannon/entropy.hpp"
#include "shannon/unified_dispatch.hpp"
#include "shannon/collapse_detector.hpp"
#include "shannon/handrail.hpp"
#include "shannon/turbo_quant.hpp"
#include "shannon/types.hpp"
#include "shannon/terminal_agent.hpp"
#include "shannon/stream_ingest.hpp"
#include "shannon/cxx26.hpp"
#include "shannon/enum_reflect.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#include <unistd.h>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#endif
#endif

using namespace shannon;

// ─── Scalar entropy kernel tests ────────────────────────────────────────────

TEST(ScalarEntropy, UniformDistribution) {
    std::vector<double> logits(16, 0.0);
    double h = kernels::configurational_entropy_scalar(logits.data(), 16);
    EXPECT_NEAR(h, std::log2(16.0), 1e-10);
}

TEST(ScalarEntropy, SingleElement) {
    double val = 1.0;
    double h = kernels::configurational_entropy_scalar(&val, 1);
    EXPECT_DOUBLE_EQ(h, 0.0);
}

TEST(ScalarEntropy, EmptyInput) {
    double h = kernels::configurational_entropy_scalar(nullptr, 0);
    EXPECT_DOUBLE_EQ(h, 0.0);
}

TEST(ScalarEntropy, NullptrNonzeroIsZero) {
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_scalar(nullptr, 8), 0.0);
    EXPECT_DOUBLE_EQ(kernels::entropy_from_probs_scalar(nullptr, 8), 0.0);
    EXPECT_DOUBLE_EQ(kernels::entropy_from_logprobs_scalar(nullptr, 4), 0.0);
}

TEST(ScalarEntropy, SpanOverload) {
    std::vector<double> logits(16, 0.0);
    std::span<const double> view{logits};
    double h = kernels::configurational_entropy_scalar(view);
    EXPECT_NEAR(h, std::log2(16.0), 1e-10);
}

TEST(ScalarEntropy, TwoElements) {
    double logits[] = {0.0, 0.0};
    double h = kernels::configurational_entropy_scalar(logits, 2);
    EXPECT_NEAR(h, 1.0, 1e-10);
}

TEST(ScalarEntropy, DeterministicPeak) {
    std::vector<double> logits(100, -100.0);
    logits[0] = 0.0;
    double h = kernels::configurational_entropy_scalar(logits.data(), 100);
    EXPECT_LT(h, 0.1);
}

TEST(ScalarEntropyFromProbs, UniformProbs) {
    std::vector<double> probs(8, 1.0 / 8.0);
    double h = kernels::entropy_from_probs_scalar(probs.data(), 8);
    EXPECT_NEAR(h, 3.0, 1e-10);
}

TEST(ScalarEntropyFromLogprobs, UniformLogprobs) {
    double lp = std::log(1.0 / 4.0);
    std::vector<double> logprobs(4, lp);
    double h = kernels::entropy_from_logprobs_scalar(logprobs.data(), 4);
    EXPECT_NEAR(h, 2.0, 1e-10);
}

// ─── Entropy cross-check tests ──────────────────────────────────────────────

TEST(EntropyCrossCheck, ProbsMatchLogprobs) {
    double probs[] = {0.1, 0.2, 0.3, 0.4};
    double logprobs[] = {std::log(0.1), std::log(0.2), std::log(0.3), std::log(0.4)};

    double h_probs = kernels::entropy_from_probs_scalar(probs, 4);
    double h_logprobs = kernels::entropy_from_logprobs_scalar(logprobs, 4);

    EXPECT_NEAR(h_probs, h_logprobs, 1e-12);
}

TEST(EntropyCrossCheck, ConfigurationalMatchesProbs) {
    double probs[] = {0.1, 0.2, 0.3, 0.4};
    double logits[] = {std::log(0.1), std::log(0.2), std::log(0.3), std::log(0.4)};

    double h_config = kernels::configurational_entropy_scalar(logits, 4);
    double h_probs = kernels::entropy_from_probs_scalar(probs, 4);

    EXPECT_NEAR(h_config, h_probs, 1e-10);
}

TEST(EntropyCrossCheck, BinaryEntropy) {
    double probs[] = {0.5, 0.5};
    double h = kernels::entropy_from_probs_scalar(probs, 2);
    EXPECT_NEAR(h, 1.0, 1e-14);
}

TEST(EntropyCrossCheck, DeterministicPeak) {
    double probs[] = {1.0, 0.0, 0.0, 0.0};
    double h = kernels::entropy_from_probs_scalar(probs, 4);
    EXPECT_NEAR(h, 0.0, 1e-14);
}

// ─── Entropy ground truth ───────────────────────────────────────────────────
//
// Every other entropy assertion in this file lands on the uniform (log2 n) or
// the degenerate (0 / 1) manifold, where Shannon, Renyi-2, Renyi-1/2 and
// min-entropy all take the same value — so the suite could not tell them
// apart. Measured on 9fcd0b6: substituting Renyi-2 for Shannon in all three
// templates of entropy_algorithm.hpp left 197/197 tests passing. Nothing here
// pinned the formula; the SIMD suites pin each kernel against the scalar one,
// and all of them instantiate the same shared template, so a wrong formula is
// wrong everywhere and agrees with itself.
//
// These references are non-uniform and non-degenerate, so their value is
// different for every Renyi order:
//
//   H(.1,.2,.3,.4)    = 1.8464393446710154  (Renyi-2 1.736965594166, Hmin 1.321928094887)
//   H(.7,.3)          = 0.8812908992306927  (Renyi-2 0.785875194647, Hmin 0.514573172830)
//   H((i+1)/91, i<13) = 3.4698451067186610  (Renyi-2 3.337869638756, Hmin 2.807354922058)
//
// The 13-element case is deliberately an odd length above 8, so every vector
// backend runs full-width bodies and a scalar tail against a pinned number.

namespace {

inline std::vector<double> ground_truth_probs_4() { return {0.1, 0.2, 0.3, 0.4}; }
inline std::vector<double> ground_truth_probs_2() { return {0.7, 0.3}; }

inline std::vector<double> ground_truth_probs_13() {
    std::vector<double> p(13);
    for (std::size_t i = 0; i < p.size(); ++i) {
        p[i] = static_cast<double>(i + 1) / 91.0;
    }
    return p;
}

inline constexpr double kGroundTruthBits4  = 1.8464393446710154;
inline constexpr double kGroundTruthBits2  = 0.8812908992306927;
inline constexpr double kGroundTruthBits13 = 3.4698451067186610;

inline std::vector<double> ground_truth_logs(const std::vector<double>& p) {
    std::vector<double> lp(p.size());
    for (std::size_t i = 0; i < p.size(); ++i) lp[i] = std::log(p[i]);
    return lp;
}

}  // namespace

TEST(EntropyGroundTruth, ProbsPinnedToReference) {
    const auto p4 = ground_truth_probs_4();
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(p4.data(), p4.size()),
                kGroundTruthBits4, 1e-14);
    const auto p2 = ground_truth_probs_2();
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(p2.data(), p2.size()),
                kGroundTruthBits2, 1e-14);
    const auto p13 = ground_truth_probs_13();
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-14);
}

TEST(EntropyGroundTruth, LogitsPinnedToReference) {
    const auto l4 = ground_truth_logs(ground_truth_probs_4());
    EXPECT_NEAR(kernels::configurational_entropy_scalar(l4.data(), l4.size()),
                kGroundTruthBits4, 1e-13);
    const auto l13 = ground_truth_logs(ground_truth_probs_13());
    EXPECT_NEAR(kernels::configurational_entropy_scalar(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-13);
}

TEST(EntropyGroundTruth, LogprobsPinnedToReference) {
    const auto l4 = ground_truth_logs(ground_truth_probs_4());
    EXPECT_NEAR(kernels::entropy_from_logprobs_scalar(l4.data(), l4.size()),
                kGroundTruthBits4, 1e-13);
    const auto l13 = ground_truth_logs(ground_truth_probs_13());
    EXPECT_NEAR(kernels::entropy_from_logprobs_scalar(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-13);
}


// ─── Expansion detection tests ─────────────────────────────────────────────

TEST(ExpansionDetection, DetectsSuddenExpansion) {
    CollapseDetector det(8, -3.2, +3.2);

    std::vector<double> low_entropy(1024, -1000.0);
    low_entropy[0] = 0.0;

    for (int i = 0; i < 8; ++i) {
        det.add_logits(low_entropy);
    }

    std::vector<double> high_entropy(1024);
    for (std::size_t i = 0; i < 1024; ++i) {
        high_entropy[i] = static_cast<double>(i) * 0.01;
    }

    auto r = det.add_logits(high_entropy);
    EXPECT_TRUE(r.expanded);
    EXPECT_GT(r.entropy, 1.0);
    EXPECT_EQ(r.event, EntropyEvent::EXPANSION);
}

TEST(ExpansionDetection, ExpansionCallbackFires) {
    bool expansion_fired = false;
    CollapseDetector det(4, -2.0, +2.0);
    det.set_callback([&](const CollapseResult& r) {
        if (r.expanded) expansion_fired = true;
    });

    std::vector<double> peak(16, -100.0);
    peak[0] = 0.0;
    for (int i = 0; i < 4; ++i) det.add_logits(peak);

    std::vector<double> broad(16, 0.0);
    det.add_logits(broad);

    EXPECT_TRUE(expansion_fired);
}

TEST(ExpansionDetection, NoExpansionOnStableInput) {
    CollapseDetector det(8, -3.2, +3.2);

    std::vector<double> logits(16, 0.0);
    for (int i = 0; i < 20; ++i) {
        auto r = det.add_logits(logits);
        if (i >= 8) {
            EXPECT_FALSE(r.expanded);
        }
    }
}

TEST(ExpansionDetection, SymmetricThresholds) {
    CollapseDetector det(4, -2.0, +2.0);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);

    auto r_collapse = det.push_entropy(2.0);
    EXPECT_TRUE(r_collapse.collapsed);
    EXPECT_FALSE(r_collapse.expanded);

    det.reset();
    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);

    auto r_expand = det.push_entropy(18.0);
    EXPECT_TRUE(r_expand.expanded);
    EXPECT_FALSE(r_expand.collapsed);
}

// ─── Oscillation detection tests ────────────────────────────────────────────

TEST(OscillationDetection, DetectsRapidAlternation) {
    CollapseDetector det(4, -2.0, +2.0, 6);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);

    det.push_entropy(2.0);
    det.push_entropy(18.0);
    det.push_entropy(2.0);
    det.push_entropy(18.0);

    auto r = det.push_entropy(2.0);
    EXPECT_TRUE(r.oscillating);
    EXPECT_EQ(r.event, EntropyEvent::OSCILLATION);
}

TEST(OscillationDetection, NoOscillationOnStableInput) {
    CollapseDetector det(8, -3.2, +3.2, 5);

    for (int i = 0; i < 20; ++i) {
        auto r = det.push_entropy(10.0);
        EXPECT_FALSE(r.oscillating);
    }
}

TEST(OscillationDetection, NoOscillationOnSingleCollapse) {
    CollapseDetector det(4, -2.0, +2.0, 5);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);
    auto r = det.push_entropy(2.0);

    EXPECT_TRUE(r.collapsed);
    EXPECT_FALSE(r.oscillating);
}

// ─── EntropyEvent enum tests ────────────────────────────────────────────────

TEST(EntropyEvent, EnumValues) {
    EXPECT_EQ(static_cast<int>(EntropyEvent::NONE), 0);
    EXPECT_EQ(static_cast<int>(EntropyEvent::COLLAPSE), 1);
    EXPECT_EQ(static_cast<int>(EntropyEvent::EXPANSION), 2);
    EXPECT_EQ(static_cast<int>(EntropyEvent::OSCILLATION), 3);
}

TEST(EntropyEvent, ClassifyCorrectly) {
    CollapseDetector det(4, -2.0, +2.0);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);

    auto r_normal = det.push_entropy(10.5);
    EXPECT_EQ(r_normal.event, EntropyEvent::NONE);

    auto r_collapse = det.push_entropy(2.0);
    EXPECT_EQ(r_collapse.event, EntropyEvent::COLLAPSE);
}

// ─── Handrail expansion/oscillation tests ────────────────────────────────────

TEST(Handrail, CountsExpansions) {
    HandrailConfig cfg;
    cfg.on_expansion = HandrailAction::LOG_ONLY;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 15.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 7.0, .z_score = 7.0, .collapsed = false,
        .expanded = true, .oscillating = false,
        .event = EntropyEvent::EXPANSION,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_expansions(), 1);
    EXPECT_EQ(engine.total_collapses(), 0);
}

TEST(Handrail, CountsOscillations) {
    HandrailConfig cfg;
    cfg.on_oscillation = HandrailAction::LOG_ONLY;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 5.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -3.0, .z_score = -3.0, .collapsed = false,
        .expanded = false, .oscillating = true,
        .event = EntropyEvent::OSCILLATION,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_oscillations(), 1);
    EXPECT_EQ(engine.total_collapses(), 0);
}

TEST(Handrail, ExpansionActionFires) {
    HandrailConfig cfg;
    cfg.on_expansion = HandrailAction::KILL;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 15.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 7.0, .z_score = 7.0, .collapsed = false,
        .expanded = true, .oscillating = false,
        .event = EntropyEvent::EXPANSION,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_expansions(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

TEST(Handrail, ExpansionResetsConsecutiveCollapses) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    cfg.on_expansion = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 2;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult collapsed{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };
    CollapseResult expanded{
        .entropy = 15.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 7.0, .z_score = 7.0, .collapsed = false,
        .expanded = true, .oscillating = false,
        .event = EntropyEvent::EXPANSION,
        .token_index = 1, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(collapsed);
    engine.evaluate(expanded);
    engine.evaluate(collapsed);

    EXPECT_EQ(engine.total_collapses(), 2);
    EXPECT_EQ(engine.escalated_actions(), 0);
}

// ─── Config expansion tests ─────────────────────────────────────────────────

TEST(Config, ExpansionConstants) {
    EXPECT_DOUBLE_EQ(kDefaultExpansionThreshold, +3.2);
    EXPECT_EQ(kDefaultOscillationWindow, 5u);
}

TEST(EntropyCrossCheck, LargeVocabulary) {
    std::vector<double> logits(1000, 0.0);
    double h = kernels::configurational_entropy_scalar(logits.data(), 1000);
    EXPECT_NEAR(h, std::log2(1000.0), 1e-8);
}

// ─── Entropy edge case tests ────────────────────────────────────────────────

TEST(Entropy, NaNInfInput) {
    std::vector<double> with_nan = {1.0, std::numeric_limits<double>::quiet_NaN(), 2.0};
    double h = kernels::configurational_entropy_scalar(with_nan.data(), 3);
    EXPECT_FALSE(std::isnan(h));

    std::vector<double> with_inf = {1.0, std::numeric_limits<double>::infinity(), 2.0};
    h = kernels::configurational_entropy_scalar(with_inf.data(), 3);
    EXPECT_FALSE(std::isnan(h));
    EXPECT_DOUBLE_EQ(h, 0.0);  // +inf is a certain token, not a mask

    std::vector<double> all_neg_inf(4, -std::numeric_limits<double>::infinity());
    h = kernels::configurational_entropy_scalar(all_neg_inf.data(), 4);
    EXPECT_FALSE(std::isnan(h));
    EXPECT_GE(h, 0.0);
}

TEST(Entropy, AllNanLogitsAreZero) {
    std::vector<double> all_nan(8, std::numeric_limits<double>::quiet_NaN());
    const double h = kernels::configurational_entropy_scalar(all_nan);
    EXPECT_FALSE(std::isnan(h));
    EXPECT_DOUBLE_EQ(h, 0.0);
}

TEST(Entropy, NegInfMaskedLogitsUseFiniteSupport) {
    // Masked-vocab -inf must not 0*-inf NaN the weighted sum into H=0
    // (false collapse). Three equal finite logits → log2(3).
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits = {0.0, 0.0, 0.0, ninf};
    const double h = kernels::configurational_entropy_scalar(logits);
    EXPECT_FALSE(std::isnan(h));
    EXPECT_NEAR(h, std::log2(3.0), 1e-10);
}

TEST(Entropy, PosInfLogitIsCertain) {
    const double pinf = std::numeric_limits<double>::infinity();
    const double ninf = -std::numeric_limits<double>::infinity();
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_scalar(
                         std::vector<double>{1.0, pinf, 2.0}),
                     0.0);
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_scalar(
                         std::vector<double>{pinf, ninf, 0.0}),
                     0.0);
}

// ─── Config tests ───────────────────────────────────────────────────────────

TEST(Config, Constants) {
    EXPECT_NEAR(kLn2, 0.693147180559945, 1e-10);
    EXPECT_NEAR(kLog2E, 1.44269504088896, 1e-10);
    EXPECT_DOUBLE_EQ(kDefaultCollapseThreshold, -3.2);
    EXPECT_EQ(kDefaultWindowSize, 8u);
    EXPECT_EQ(kVersionMajor, 2);
}

// ─── Unified dispatch tests ─────────────────────────────────────────────────

TEST(UnifiedDispatch, SingletonAndDetect) {
    auto& d1 = dispatch::UnifiedDispatch::instance();
    auto& d2 = dispatch::UnifiedDispatch::instance();
    EXPECT_EQ(&d1, &d2);

    d1.detect();
    auto& hw = d1.capabilities();
    EXPECT_TRUE(d1.is_available(Backend::SCALAR));
}

TEST(UnifiedDispatch, ComputeEntropy) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();

    std::vector<double> logits(16, 0.0);
    double h = 0.0;
    auto result = d.compute_configurational_entropy(logits, h);
    EXPECT_TRUE(result);
    EXPECT_NEAR(h, 4.0, 1e-8);
}

TEST(UnifiedDispatch, BackendNames) {
    for (Backend b : kAllBackends) {
        const char* name = backend_name(b);
        ASSERT_NE(name, nullptr);
        EXPECT_STRNE(name, "UNKNOWN") << "enumerant " << static_cast<int>(b);
        EXPECT_STREQ(dispatch::UnifiedDispatch::backend_name(b), name);
    }
    EXPECT_STREQ(backend_name(Backend::SCALAR), "SCALAR");
    EXPECT_STREQ(backend_name(Backend::OPENMP), "OPENMP");
    EXPECT_STREQ(backend_name(Backend::SSE42), "SSE42");
    EXPECT_STREQ(backend_name(Backend::AVX2), "AVX2");
    EXPECT_STREQ(backend_name(Backend::AVX512), "AVX512");
    EXPECT_STREQ(backend_name(Backend::NEON), "NEON");
    EXPECT_STREQ(backend_name(Backend::STD_SIMD), "STD_SIMD");
    EXPECT_STREQ(backend_name(Backend::AUTO), "AUTO");
    EXPECT_STREQ(backend_name(static_cast<Backend>(99)), "UNKNOWN");
}

#if defined(__x86_64__) || defined(_M_X64)
namespace {

#if defined(__GNUC__) || defined(__clang__)
inline bool cpu_has_sse42() {
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    return (ecx & (1u << 20)) != 0;  // SSE4.2
}
inline bool cpu_has_avx2() {
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) return false;
    return (ebx & (1u << 5)) != 0;  // AVX2
}
inline bool cpu_has_avx512f() {
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) return false;
    return (ebx & (1u << 16)) != 0;  // AVX512F
}
#else
inline bool cpu_has_sse42() { return true; }
inline bool cpu_has_avx2() { return true; }
inline bool cpu_has_avx512f() { return true; }
#endif

std::vector<double> sine_logits(std::size_t n) {
    std::vector<double> logits(n);
    for (std::size_t i = 0; i < n; ++i) {
        logits[i] = std::sin(static_cast<double>(i) * 0.17) * 3.0;
    }
    return logits;
}

}  // namespace
#endif  // x86_64

#if defined(SHANNON_USE_SSE42) && (defined(__x86_64__) || defined(_M_X64))
TEST(Sse42Kernels, MatchesScalarConfigurational) {
    if (!cpu_has_sse42()) GTEST_SKIP() << "host CPU lacks SSE4.2";
    auto logits = sine_logits(64);
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_sse42(logits), 1e-10);
}

TEST(Sse42Kernels, OddLengthTail) {
    if (!cpu_has_sse42()) GTEST_SKIP() << "host CPU lacks SSE4.2";
    std::vector<double> logits(17, 0.0);
    logits[3] = 1.5;
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_sse42(logits), 1e-10);
}

TEST(Sse42Kernels, NegInfMaskedLogits) {
    if (!cpu_has_sse42()) GTEST_SKIP() << "host CPU lacks SSE4.2";
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits = {0.0, 0.0, 0.0, ninf};
    EXPECT_NEAR(kernels::configurational_entropy_sse42(logits), std::log2(3.0), 1e-10);
}

TEST(Sse42Kernels, PosInfLogitIsCertain) {
    if (!cpu_has_sse42()) GTEST_SKIP() << "host CPU lacks SSE4.2";
    const double pinf = std::numeric_limits<double>::infinity();
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_sse42(
                         std::vector<double>{0.0, pinf, 0.0, 0.0}),
                     0.0);
}
#endif

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
TEST(Avx2Kernels, MatchesScalarConfigurational) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    auto logits = sine_logits(64);
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_avx2(logits), 1e-10);
}

TEST(Avx2Kernels, VectorWidthNoTail) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    std::vector<double> logits(4, 0.0);
    const double h_avx2 = kernels::configurational_entropy_avx2(logits);
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits), h_avx2, 1e-10);
    EXPECT_NEAR(h_avx2, 2.0, 1e-10);  // log2(4)
}

TEST(Avx2Kernels, OddLengthTail) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    std::vector<double> logits(17, 0.0);
    logits[3] = 1.5;
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_avx2(logits), 1e-10);
}

TEST(Avx2Kernels, EmptyAndSingleton) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_avx2(std::span<const double>{}), 0.0);
    const double one = 1.0;
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_avx2(&one, 1), 0.0);
}

TEST(Avx2Kernels, MatchesScalarProbs) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    std::vector<double> probs = {0.05, 0.10, 0.15, 0.20, 0.25, 0.25};
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(probs),
                kernels::entropy_from_probs_avx2(probs), 1e-12);
}

TEST(Avx2Kernels, MatchesScalarLogprobs) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    std::vector<double> logprobs;
    for (double p : {0.1, 0.2, 0.3, 0.4}) {
        logprobs.push_back(std::log(p));
    }
    EXPECT_NEAR(kernels::entropy_from_logprobs_scalar(logprobs),
                kernels::entropy_from_logprobs_avx2(logprobs), 1e-12);
}

TEST(Avx2Kernels, NegInfMaskedLogits) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits(8, 0.0);
    logits[7] = ninf;
    EXPECT_NEAR(kernels::configurational_entropy_avx2(logits), std::log2(7.0), 1e-10);
}

TEST(Avx2Kernels, PosInfLogitIsCertain) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    const double pinf = std::numeric_limits<double>::infinity();
    std::vector<double> logits(8, 0.0);
    logits[3] = pinf;
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_avx2(logits), 0.0);
}
#endif  // SHANNON_USE_AVX2 && x86_64

TEST(StdSimdKernels, BuiltOrStub) {
    const auto flavor = kernels::std_simd_flavor();
    if (kernels::std_simd_kernels_built()) {
        EXPECT_TRUE(flavor == kernels::StdSimdFlavor::ExperimentalTs ||
                    flavor == kernels::StdSimdFlavor::P1928);
    } else {
        EXPECT_EQ(flavor, kernels::StdSimdFlavor::Stub);
    }
#if defined(__cpp_lib_simd)
    EXPECT_EQ(flavor, kernels::StdSimdFlavor::P1928);
#endif
}

TEST(StdSimdKernels, MatchesScalarConfigurational) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    std::vector<double> logits(64);
    for (std::size_t i = 0; i < logits.size(); ++i) {
        logits[i] = std::sin(static_cast<double>(i) * 0.17) * 3.0;
    }
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_std_simd(logits), 1e-10);
}

TEST(StdSimdKernels, OddLengthTail) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    std::vector<double> logits(17, 0.0);
    logits[3] = 1.5;
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_std_simd(logits), 1e-10);
}

TEST(StdSimdKernels, MatchesScalarProbs) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    std::vector<double> probs = {0.05, 0.10, 0.15, 0.20, 0.25, 0.25};
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(probs),
                kernels::entropy_from_probs_std_simd(probs), 1e-12);
}

TEST(StdSimdKernels, MatchesScalarLogprobs) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    std::vector<double> logprobs;
    for (double p : {0.1, 0.2, 0.3, 0.4}) {
        logprobs.push_back(std::log(p));
    }
    EXPECT_NEAR(kernels::entropy_from_logprobs_scalar(logprobs),
                kernels::entropy_from_logprobs_std_simd(logprobs), 1e-12);
}

TEST(StdSimdKernels, NegInfMaskedLogits) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits(8, 0.0);
    logits[7] = ninf;
    EXPECT_NEAR(kernels::configurational_entropy_std_simd(logits), std::log2(7.0), 1e-10);
}

TEST(StdSimdKernels, PosInfLogitIsCertain) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    const double pinf = std::numeric_limits<double>::infinity();
    std::vector<double> logits(8, 0.0);
    logits[3] = pinf;
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_std_simd(logits), 0.0);
}

TEST(StdSimdKernels, AllNanLogitsAreZero) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    std::vector<double> all_nan(8, std::numeric_limits<double>::quiet_NaN());
    const double h = kernels::configurational_entropy_std_simd(all_nan);
    EXPECT_FALSE(std::isnan(h));
    EXPECT_DOUBLE_EQ(h, 0.0);
}

TEST(UnifiedDispatch, StdSimdOverrideNotAuto) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();
    d.clear_override();
    const Backend auto_b = d.best_backend(KernelType::CONFIGURATIONAL_ENTROPY, 256);
    EXPECT_NE(auto_b, Backend::STD_SIMD);

    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "experimental/simd kernel not built";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    EXPECT_TRUE(d.is_available(Backend::STD_SIMD));
    EXPECT_TRUE(d.has_kernel(Backend::STD_SIMD, KernelType::CONFIGURATIONAL_ENTROPY));

    std::vector<double> logits(32, 0.0);
    double h = 0.0;
    auto result = d.compute_configurational_entropy(logits, h, Backend::STD_SIMD);
    EXPECT_TRUE(result);
    EXPECT_EQ(result.used_backend, Backend::STD_SIMD);
    EXPECT_NEAR(h, 5.0, 1e-8);
}

#if defined(SHANNON_USE_AVX512) && (defined(__x86_64__) || defined(_M_X64))
TEST(Avx512Kernels, MatchesScalarConfigurational) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    auto logits = sine_logits(64);
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_avx512(logits), 1e-10);
}

TEST(Avx512Kernels, OddLengthTail) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    std::vector<double> logits(17, 0.0);
    logits[3] = 1.5;
    EXPECT_NEAR(kernels::configurational_entropy_scalar(logits),
                kernels::configurational_entropy_avx512(logits), 1e-10);
}

TEST(Avx512Kernels, MatchesScalarProbs) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    std::vector<double> probs = {0.05, 0.10, 0.15, 0.20, 0.25, 0.25};
    EXPECT_NEAR(kernels::entropy_from_probs_scalar(probs),
                kernels::entropy_from_probs_avx512(probs), 1e-12);
}

TEST(Avx512Kernels, MatchesScalarLogprobs) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    std::vector<double> logprobs;
    for (double p : {0.1, 0.2, 0.3, 0.4}) {
        logprobs.push_back(std::log(p));
    }
    EXPECT_NEAR(kernels::entropy_from_logprobs_scalar(logprobs),
                kernels::entropy_from_logprobs_avx512(logprobs), 1e-12);
}

TEST(Avx512Kernels, NegInfMaskedLogits) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits(16, 0.0);
    logits[15] = ninf;
    EXPECT_NEAR(kernels::configurational_entropy_avx512(logits), std::log2(15.0), 1e-10);
}

TEST(Avx512Kernels, PosInfLogitIsCertain) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512";
    const double pinf = std::numeric_limits<double>::infinity();
    std::vector<double> logits(16, 0.0);
    logits[8] = pinf;
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_avx512(logits), 0.0);
}
#endif

// ─── A corrupt token is excluded from the window, not scored ────────────────
//
// Two corruptions used to produce a plausible number instead. A NaN had its
// lane dropped by the `p > kEpsilon` guard, so the token read exactly as a
// properly masked one -- no alarm, no trace, and the window mean moved as
// though the token had been fine. A positive logprob claims a probability
// above 1; exp() poisoned the sum and fmax clamped it, so the token read as
// 0 bits, i.e. as a total collapse, which then depressed the mean and raised
// the bar for the next genuine drop. Opposite directions, both wrong, and
// only the second was ever tested.
//
// Two readings here are correct and must keep working: a -inf logit is a
// masked token, and a +inf logit is a certain one whose entropy really is
// 0 bits.

TEST(CollapseDetector, NaNLogitsAreExcludedAndCounted) {
    CollapseDetector det(8, -3.2, 1.0);
    std::vector<double> uniform(8, 0.0);                  // 3 bits
    for (int i = 0; i < 4; ++i) det.add_logits(uniform);
    const CollapseResult before = det.add_logits(uniform);
    const std::size_t tokens_before = det.token_count();

    std::vector<double> corrupt(8, 0.0);
    corrupt[3] = std::numeric_limits<double>::quiet_NaN();
    const CollapseResult r = det.add_logits(corrupt);

    EXPECT_TRUE(r.malformed);
    EXPECT_FALSE(r.collapsed);
    EXPECT_FALSE(r.expanded);
    EXPECT_FALSE(r.z_score.has_value());
    EXPECT_DOUBLE_EQ(r.delta, 0.0);
    EXPECT_EQ(det.malformed_count(), 1u);

    // The window is untouched: same baseline, and the token never counted.
    EXPECT_DOUBLE_EQ(r.window_mean, before.window_mean);
    EXPECT_DOUBLE_EQ(r.window_std, before.window_std);
    EXPECT_EQ(det.token_count(), tokens_before);

    // The next healthy token is judged against that untouched baseline.
    const CollapseResult after = det.add_logits(uniform);
    EXPECT_FALSE(after.malformed);
    EXPECT_DOUBLE_EQ(after.window_mean, before.window_mean);
}

TEST(CollapseDetector, PositiveLogprobIsExcludedRatherThanReadAsCollapse) {
    CollapseDetector det(8, -3.2, 1.0);
    std::vector<double> lp(8, std::log(1.0 / 8.0));
    for (int i = 0; i < 4; ++i) det.add_logprobs(lp);
    const CollapseResult before = det.add_logprobs(lp);

    for (double bad : {1500.0, 2148.5, 1e300,
                       std::numeric_limits<double>::infinity()}) {
        std::vector<double> corrupt(8, std::log(1.0 / 8.0));
        corrupt[3] = bad;
        const CollapseResult r = det.add_logprobs(corrupt);
        EXPECT_TRUE(r.malformed) << "bad=" << bad;
        EXPECT_FALSE(r.collapsed) << "bad=" << bad;
        EXPECT_DOUBLE_EQ(r.window_mean, before.window_mean) << "bad=" << bad;
    }
    EXPECT_EQ(det.malformed_count(), 4u);
}

TEST(CollapseDetector, MaskedAndCertainTokensAreComputedNotExcluded) {
    CollapseDetector det(8, -3.2, 1.0);
    const double inf = std::numeric_limits<double>::infinity();

    // -inf is a masked token: entropy over the three live ones.
    std::vector<double> masked = {0.0, 0.0, 0.0, -inf};
    const CollapseResult m = det.add_logits(masked);
    EXPECT_FALSE(m.malformed);
    EXPECT_NEAR(m.entropy, std::log2(3.0), 1e-12);

    // +inf is a certain token: the distribution is a delta, so 0 bits is true.
    std::vector<double> certain = {0.0, 0.0, 0.0, inf};
    const CollapseResult c = det.add_logits(certain);
    EXPECT_FALSE(c.malformed);
    EXPECT_DOUBLE_EQ(c.entropy, 0.0);

    EXPECT_EQ(det.malformed_count(), 0u);
    EXPECT_EQ(det.token_count(), 2u);
}

TEST(CollapseDetector, ResetClearsTheMalformedCount) {
    CollapseDetector det(8, -3.2, 1.0);
    std::vector<double> corrupt(8, 0.0);
    corrupt[3] = std::numeric_limits<double>::quiet_NaN();
    det.add_logits(corrupt);
    det.add_logits(corrupt);
    EXPECT_EQ(det.malformed_count(), 2u);
    det.reset();
    EXPECT_EQ(det.malformed_count(), 0u);
}

// ─── Cross-backend agreement on malformed and saturating input ──────────────
//
// The MatchesScalar* suites feed well-formed input. These two inputs are the
// ones that used to make the answer depend on which CPU the kernel ran on.

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
TEST(Avx2Kernels, MalformedPositiveLogprobAgreesWithScalar) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    // A logprob above ~1419.56 overflowed the exponent-bit trick in the vector
    // exp and came back finite, so select_gt kept the lane and the remaining
    // seven uniform lanes reported 2.625 bits, while scalar and OpenMP took
    // exp(+inf) and fail-closed to 0.0. Same input, two answers, chosen by CPU.
    for (double bad : {1500.0, 2148.5, 1e300,
                       std::numeric_limits<double>::infinity()}) {
        std::vector<double> lp(8, std::log(1.0 / 8.0));
        lp[3] = bad;
        const double h_scalar = kernels::entropy_from_logprobs_scalar(lp.data(), lp.size());
        const double h_avx2 = kernels::entropy_from_logprobs_avx2(lp.data(), lp.size());
        EXPECT_DOUBLE_EQ(h_avx2, h_scalar) << "bad=" << bad;
        EXPECT_DOUBLE_EQ(h_scalar, 0.0) << "bad=" << bad;
    }
}

TEST(Avx2Kernels, UnderflowFlushAgreesWithScalar) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    // kExpFlush lived only in the vector body, so on nine logits {0, -709 x8}
    // the four-wide body flushed eight terms and the scalar tail kept one:
    // scalar 9.957e-305 against AVX2 1.245e-305, a factor of exactly 8. The
    // absolute size is far below any verdict, but it meant the saturation
    // semantics were a property of the lane count rather than the algorithm.
    std::vector<double> logits(9, -709.0);
    logits[0] = 0.0;
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_avx2(logits.data(), logits.size()),
                     kernels::configurational_entropy_scalar(logits.data(), logits.size()));
}
#endif

#if defined(SHANNON_USE_OPENMP)
TEST(OmpKernels, NegInfMaskedLogits) {
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits = {0.0, 0.0, 0.0, ninf};
    EXPECT_NEAR(kernels::configurational_entropy_omp(logits), std::log2(3.0), 1e-10);
    EXPECT_NEAR(kernels::configurational_entropy_omp(logits),
                kernels::configurational_entropy_scalar(logits), 1e-12);
}

TEST(OmpKernels, PosInfLogitIsCertain) {
    const double pinf = std::numeric_limits<double>::infinity();
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_omp(
                         std::vector<double>{1.0, pinf, 2.0}),
                     0.0);
}
#endif

// ─── Entropy ground truth, per backend ──────────────────────────────────────
//
// The MatchesScalar* suites above compare a vector kernel with the scalar one.
// That catches divergence between backends and cannot catch a formula they
// share. These pin each backend to the same independently-derived numbers as
// EntropyGroundTruth, so a wrong formula fails on every ISA rather than
// agreeing with itself.

#if defined(SHANNON_USE_SSE42) && (defined(__x86_64__) || defined(_M_X64))
TEST(Sse42Kernels, GroundTruthConfigurational) {
    if (!cpu_has_sse42()) GTEST_SKIP() << "host CPU lacks SSE4.2";
    const auto l13 = ground_truth_logs(ground_truth_probs_13());
    EXPECT_NEAR(kernels::configurational_entropy_sse42(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}
#endif

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
TEST(Avx2Kernels, GroundTruthEntropies) {
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
    const auto p13 = ground_truth_probs_13();
    const auto l13 = ground_truth_logs(p13);
    EXPECT_NEAR(kernels::entropy_from_probs_avx2(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::configurational_entropy_avx2(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::entropy_from_logprobs_avx2(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}
#endif

#if defined(SHANNON_USE_AVX512) && (defined(__x86_64__) || defined(_M_X64))
TEST(Avx512Kernels, GroundTruthEntropies) {
    if (!cpu_has_avx512f()) GTEST_SKIP() << "host CPU lacks AVX-512F";
    const auto p13 = ground_truth_probs_13();
    const auto l13 = ground_truth_logs(p13);
    EXPECT_NEAR(kernels::entropy_from_probs_avx512(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::configurational_entropy_avx512(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::entropy_from_logprobs_avx512(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}
#endif

TEST(StdSimdKernels, GroundTruthEntropies) {
    if (!kernels::std_simd_kernels_built()) {
        GTEST_SKIP() << "std::simd kernels not built (stub flavor)";
    }
#if defined(SHANNON_STD_SIMD_REQUIRES_AVX2) && (defined(__x86_64__) || defined(_M_X64))
    if (!cpu_has_avx2()) GTEST_SKIP() << "host CPU lacks AVX2";
#endif
    const auto p13 = ground_truth_probs_13();
    const auto l13 = ground_truth_logs(p13);
    EXPECT_NEAR(kernels::entropy_from_probs_std_simd(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::configurational_entropy_std_simd(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::entropy_from_logprobs_std_simd(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}

#if defined(SHANNON_USE_OPENMP)
// The OpenMP path is the one kernel that re-implements the reduction instead of
// instantiating the shared template, so it is the most likely to diverge and
// the only one with no non-uniform test before this one.
TEST(OmpKernels, GroundTruthEntropies) {
    const auto p13 = ground_truth_probs_13();
    const auto l13 = ground_truth_logs(p13);
    EXPECT_NEAR(kernels::entropy_from_probs_omp(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::configurational_entropy_omp(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::entropy_from_logprobs_omp(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}

TEST(OmpKernels, MatchesScalarOnNonUniformInput) {
    // sine_logits() lives in the x86-only helper namespace, so generate here
    // instead: this test must build and run on every platform that has OpenMP.
    std::vector<double> logits(4096);
    for (std::size_t i = 0; i < logits.size(); ++i) {
        logits[i] = std::sin(static_cast<double>(i) * 0.17) * 3.0;
    }
    EXPECT_NEAR(kernels::configurational_entropy_omp(logits.data(), logits.size()),
                kernels::configurational_entropy_scalar(logits.data(), logits.size()),
                1e-10);
}
#endif


TEST(UnifiedDispatch, NullptrNonzeroIsInvalidArgs) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();
    double h = 42.0;
    auto result = d.compute_configurational_entropy(nullptr, 16, h);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.error, DispatchError::INVALID_ARGS);
    EXPECT_DOUBLE_EQ(h, 0.0);

    h = 42.0;
    result = d.compute_entropy_from_probs(nullptr, 8, h);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.error, DispatchError::INVALID_ARGS);

    h = 42.0;
    result = d.compute_entropy_from_logprobs(nullptr, 8, h);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.error, DispatchError::INVALID_ARGS);
}

#if defined(SHANNON_USE_NEON) && (defined(__ARM_NEON) || defined(__aarch64__))
TEST(NeonKernels, MatchesScalarConfigurational) {
    std::vector<double> logits(64);
    for (std::size_t i = 0; i < logits.size(); ++i) {
        logits[i] = std::sin(static_cast<double>(i) * 0.17) * 3.0;
    }
    double h_scalar = kernels::configurational_entropy_scalar(logits.data(), logits.size());
    double h_neon   = kernels::configurational_entropy_neon(logits.data(), logits.size());
    EXPECT_NEAR(h_scalar, h_neon, 1e-10);
}

TEST(NeonKernels, MatchesScalarProbs) {
    std::vector<double> probs = {0.05, 0.10, 0.15, 0.20, 0.25, 0.25};
    double h_scalar = kernels::entropy_from_probs_scalar(probs.data(), probs.size());
    double h_neon   = kernels::entropy_from_probs_neon(probs.data(), probs.size());
    EXPECT_NEAR(h_scalar, h_neon, 1e-12);
}

TEST(NeonKernels, MatchesScalarLogprobs) {
    std::vector<double> logprobs;
    for (double p : {0.1, 0.2, 0.3, 0.4}) {
        logprobs.push_back(std::log(p));
    }
    double h_scalar = kernels::entropy_from_logprobs_scalar(logprobs.data(), logprobs.size());
    double h_neon   = kernels::entropy_from_logprobs_neon(logprobs.data(), logprobs.size());
    EXPECT_NEAR(h_scalar, h_neon, 1e-12);
}

TEST(NeonKernels, OddLengthTail) {
    // Force scalar tail path (n not multiple of 2/4)
    std::vector<double> logits(17, 0.0);
    logits[3] = 1.5;
    double h_scalar = kernels::configurational_entropy_scalar(logits.data(), logits.size());
    double h_neon   = kernels::configurational_entropy_neon(logits.data(), logits.size());
    EXPECT_NEAR(h_scalar, h_neon, 1e-10);
}

TEST(NeonKernels, NegInfMaskedLogits) {
    const double ninf = -std::numeric_limits<double>::infinity();
    std::vector<double> logits = {0.0, 0.0, 0.0, ninf};
    EXPECT_NEAR(kernels::configurational_entropy_neon(logits), std::log2(3.0), 1e-10);
}

TEST(NeonKernels, PosInfLogitIsCertain) {
    const double pinf = std::numeric_limits<double>::infinity();
    EXPECT_DOUBLE_EQ(kernels::configurational_entropy_neon(
                         std::vector<double>{1.0, pinf, 2.0}),
                     0.0);
}

TEST(UnifiedDispatch, SelectsNeonOnArm) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();
    d.clear_override();

    EXPECT_TRUE(d.capabilities().has_neon);
    EXPECT_TRUE(d.is_available(Backend::NEON));
    EXPECT_TRUE(d.has_kernel(Backend::NEON, KernelType::CONFIGURATIONAL_ENTROPY));
    EXPECT_TRUE(d.has_kernel(Backend::NEON, KernelType::SHANNON_ENTROPY));
    EXPECT_TRUE(d.has_kernel(Backend::NEON, KernelType::LOGPROB_ENTROPY));

    Backend best = d.best_backend(KernelType::CONFIGURATIONAL_ENTROPY, /*n=*/256);
    // Prefer NEON over OpenMP for moderate n
    EXPECT_EQ(best, Backend::NEON);

    std::vector<double> logits(32, 0.0);
    double h = 0.0;
    auto result = d.compute_configurational_entropy(logits, h, Backend::NEON);
    EXPECT_TRUE(result);
    EXPECT_EQ(result.used_backend, Backend::NEON);
    EXPECT_NEAR(h, 5.0, 1e-8);  // log2(32)
}

TEST(UnifiedDispatch, NeonOverrideProbsAndLogprobs) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();

    std::vector<double> probs(8, 1.0 / 8.0);
    double h = 0.0;
    auto r = d.compute_entropy_from_probs(probs.data(), probs.size(), h, Backend::NEON);
    EXPECT_TRUE(r);
    EXPECT_EQ(r.used_backend, Backend::NEON);
    EXPECT_NEAR(h, 3.0, 1e-10);

    std::vector<double> lp(4, std::log(0.25));
    r = d.compute_entropy_from_logprobs(lp.data(), lp.size(), h, Backend::NEON);
    EXPECT_TRUE(r);
    EXPECT_EQ(r.used_backend, Backend::NEON);
    EXPECT_NEAR(h, 2.0, 1e-10);
}

TEST(NeonKernels, GroundTruthEntropies) {
    const auto p13 = ground_truth_probs_13();
    const auto l13 = ground_truth_logs(p13);
    EXPECT_NEAR(kernels::entropy_from_probs_neon(p13.data(), p13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::configurational_entropy_neon(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
    EXPECT_NEAR(kernels::entropy_from_logprobs_neon(l13.data(), l13.size()),
                kGroundTruthBits13, 1e-12);
}

#endif  // SHANNON_USE_NEON

TEST(HardwareDetect, NeonReportedOnArm) {
    auto& hw = hw::detect_hardware();
    auto summary = hw.summary();
#if defined(__aarch64__) || defined(__ARM_NEON)
    EXPECT_TRUE(hw.has_neon);
    EXPECT_NE(summary.find("NEON"), std::string::npos);
#endif
}

TEST(UnifiedDispatch, Override) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.clear_override();
    EXPECT_EQ(d.current_override(), Backend::AUTO);

    d.set_override(Backend::SCALAR);
    EXPECT_EQ(d.current_override(), Backend::SCALAR);

    d.clear_override();
}

// ─── Hardware detect tests ──────────────────────────────────────────────────

TEST(HardwareDetect, SummaryNotEmpty) {
    auto& hw = hw::detect_hardware();
    auto summary = hw.summary();
    EXPECT_FALSE(summary.empty());
    EXPECT_NE(summary.find("shannon::hw"), std::string::npos);
}

// ─── Collapse detector tests ────────────────────────────────────────────────

// The configured threshold is a drop in bits, and docs/validation.md specifies it
// that way. It must therefore mean that drop, and the same drop, at every window
// size. It did not: h was folded into the mean it was compared against, diluting
// delta by (W-1)/W, so -3.2 bits fired only on a raw drop of 3.2*W/(W-1) -- 4.267
// at W=4, 3.657 at W=8, 3.413 at W=16, 3.303 at W=32. Nothing pinned that, in
// either tier. This test fails on the diluted kernel at every window above.
TEST(CollapseDetector, ThresholdMeansItsOwnDropAtEveryWindowSize) {
    constexpr double kBaseline  = 6.0;
    constexpr double kThreshold = -3.2;
    constexpr double kMargin    = 1e-6;  // clear of 3.2's binary representation

    for (const std::size_t window : {std::size_t{4}, std::size_t{8},
                                     std::size_t{16}, std::size_t{32}}) {
        CollapseDetector firing(window, kThreshold);
        for (std::size_t i = 0; i < window; ++i) {
            const auto flat = firing.push_entropy(kBaseline);
            EXPECT_FALSE(flat.collapsed) << "flat baseline fired at window " << window;
        }
        const auto tripped = firing.push_entropy(kBaseline + kThreshold - kMargin);
        EXPECT_TRUE(tripped.collapsed)
            << "a drop past the threshold did not fire at window " << window;
        EXPECT_NEAR(tripped.delta, kThreshold - kMargin, 1e-12)
            << "delta was diluted at window " << window;

        CollapseDetector quiet(window, kThreshold);
        for (std::size_t i = 0; i < window; ++i) quiet.push_entropy(kBaseline);
        const auto held = quiet.push_entropy(kBaseline + kThreshold + kMargin);
        EXPECT_FALSE(held.collapsed)
            << "a drop short of the threshold fired at window " << window;
    }
}

// window_mean is documented as the baseline BEFORE this token. Pin that reading,
// since delta is defined as entropy - window_mean and consumers rely on the two
// agreeing.
TEST(CollapseDetector, WindowMeanIsTheBaselineExcludingTheCurrentToken) {
    CollapseDetector det(4, -3.2);
    det.push_entropy(2.0);
    det.push_entropy(4.0);
    det.push_entropy(6.0);
    const auto r = det.push_entropy(100.0);
    EXPECT_NEAR(r.window_mean, 4.0, 1e-12);   // mean(2, 4, 6), not mean(2, 4, 6, 100)
    EXPECT_NEAR(r.delta, 96.0, 1e-12);
    EXPECT_NEAR(r.entropy - r.window_mean, r.delta, 1e-12);
}

TEST(CollapseDetector, NoCollapseOnStableEntropy) {
    CollapseDetector det(8, -3.2);

    std::vector<double> logits(16, 0.0);
    for (int i = 0; i < 20; ++i) {
        auto r = det.add_logits(logits);
        if (i >= 8) {
            EXPECT_FALSE(r.collapsed);
        }
    }
}

TEST(CollapseDetector, DetectsSuddenCollapse) {
    CollapseDetector det(8, -3.2);

    std::vector<double> high_entropy(1024);
    for (std::size_t i = 0; i < 1024; ++i) {
        high_entropy[i] = static_cast<double>(i) * 0.01;
    }

    for (int i = 0; i < 8; ++i) {
        det.add_logits(high_entropy);
    }

    std::vector<double> collapsed(1024, -1000.0);
    collapsed[0] = 0.0;

    auto r = det.add_logits(collapsed);
    EXPECT_TRUE(r.collapsed);
    EXPECT_LT(r.entropy, 1.0);
}

TEST(CollapseDetector, CallbackFires) {
    bool callback_fired = false;
    CollapseDetector det(4, -2.0);
    det.set_callback([&](const CollapseResult&) {
        callback_fired = true;
    });

    std::vector<double> logits(16, 0.0);
    for (int i = 0; i < 4; ++i) det.add_logits(logits);

    std::vector<double> peak(16, -100.0);
    peak[0] = 0.0;
    det.add_logits(peak);

    EXPECT_TRUE(callback_fired);
}

TEST(CollapseDetector, ResetClearsState) {
    CollapseDetector det(4, -2.0);
    std::vector<double> logits(16, 0.0);
    for (int i = 0; i < 10; ++i) det.add_logits(logits);

    EXPECT_EQ(det.token_count(), 10u);
    det.reset();
    EXPECT_EQ(det.token_count(), 0u);
    EXPECT_TRUE(det.entropy_trace().empty());
}

TEST(CollapseDetector, SetWindowAndThreshold) {
    CollapseDetector det(8, -3.2);
    EXPECT_EQ(det.token_count(), 0u);

    std::vector<double> logits(16, 0.0);
    det.add_logits(logits);
    det.add_logits(logits);
    EXPECT_EQ(det.token_count(), 2u);

    det.set_window_size(4);
    det.set_threshold(-1.0);

    for (int i = 0; i < 4; ++i) det.add_logits(logits);

    std::vector<double> peak(16, -100.0);
    peak[0] = 0.0;
    auto r = det.add_logits(peak);
    EXPECT_TRUE(r.collapsed);

    det.reset();
    EXPECT_EQ(det.token_count(), 0u);
    EXPECT_TRUE(det.entropy_trace().empty());
}

TEST(CollapseDetector, StableVarianceSmallSpread) {
    CollapseDetector det(8, -3.2);

    double values[] = {10.0, 10.01, 9.99, 10.0, 10.01, 9.99, 10.0, 10.0};
    for (double v : values) {
        auto r = det.push_entropy(v);
        EXPECT_FALSE(std::isnan(r.window_std)) << "stddev is NaN at token " << r.token_index;
        EXPECT_GE(r.window_std, 0.0) << "stddev negative at token " << r.token_index;
    }

    // After 8 pushes the window contains {10.0, 10.01, 9.99, 10.0, 10.01, 9.99, 10.0, 10.0}
    // The 9th push(10.0) replaces position 0, window becomes {10.0, 10.01, 9.99, 10.0, 10.01, 9.99, 10.0, 10.0}
    // mean ≈ 10.0, stddev ≈ 0.007
    auto r = det.push_entropy(10.0);
    EXPECT_NEAR(r.window_mean, 10.0, 0.02);
    EXPECT_GT(r.window_std, 0.0);
    EXPECT_LT(r.window_std, 0.1);
}

TEST(CollapseDetector, VarianceZeroOnConstantInput) {
    CollapseDetector det(4, -3.2);

    for (int i = 0; i < 4; ++i) {
        auto r = det.push_entropy(5.0);
        if (i >= 3) {
            EXPECT_NEAR(r.window_std, 0.0, 1e-15);
            // Constant input leaves the baseline with no spread, so z is absent
            // rather than 0.0. This is the case the sentinel exists for.
            EXPECT_FALSE(r.z_score.has_value());
        }
    }
}

TEST(CollapseDetector, VarianceMatchesReference) {
    CollapseDetector det(4, -100.0);

    // window_mean and window_std cover the baseline BEFORE the token being
    // judged, so these three are the reference and 5.0 is excluded from its own.
    // Values chosen so the sample (n-1) denominator this test exists to pin is
    // plainly visible: over {2, 4, 6} the sum of squared deviations is 8, so the
    // sample variance is 8/2 = 4 and the std 2.0, where the population form would
    // give 8/3 and 1.633. The previous stream put the variance at 0.25 against
    // 0.1875, a far narrower gap, and pinned the inclusive mean besides.
    det.push_entropy(2.0);
    det.push_entropy(4.0);
    det.push_entropy(6.0);

    auto r = det.push_entropy(5.0);
    EXPECT_NEAR(r.window_mean, 4.0, 1e-10);
    EXPECT_NEAR(r.window_std, 2.0, 1e-10);
    EXPECT_NEAR(r.delta, 1.0, 1e-10);
}

TEST(CollapseDetector, NoFalsePositiveOnGradualDrift) {
    CollapseDetector det(8, -3.2);

    for (int i = 0; i < 20; ++i) {
        double h = 10.0 - 0.01 * static_cast<double>(i);
        auto r = det.push_entropy(h);
        if (i >= 8) {
            EXPECT_FALSE(r.collapsed) << "False positive at token " << i;
        }
    }
}

TEST(CollapseDetector, CollapseOnAbruptDrop) {
    CollapseDetector det(4, -2.0);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);

    auto r = det.push_entropy(2.0);
    EXPECT_TRUE(r.collapsed);
    EXPECT_LT(r.delta, -2.0);

    // z_score is ABSENT here, and this test asserted < -1.0 before the baseline
    // stopped including the token being judged. On a PERFECTLY FLAT baseline the
    // prior variance is zero, so how unusual h is has no finite answer. The old
    // reading was not a z-score either -- the variance was non-zero only because
    // the collapsing sample had been folded into the distribution it was being
    // measured against.
    //
    // An empty optional will not compare against a threshold and will not average
    // into a window, so a caller cannot read "undefined" as "ordinary" the way it
    // could read 0.0 that way. `.collapsed` and `.delta` are unaffected; they are
    // what fires the handrail.
    EXPECT_FALSE(r.z_score.has_value());
}

// The z-score path on a baseline that actually has variance, which is every real
// entropy stream. Kept separate so the flat-baseline case above cannot quietly
// become the only coverage z_score has.
TEST(CollapseDetector, ZScoreMeasuresTheDropAgainstAVaryingBaseline) {
    CollapseDetector det(4, -2.0);

    for (const double h : {10.0, 9.0, 11.0, 10.0}) det.push_entropy(h);

    const auto r = det.push_entropy(2.0);
    EXPECT_TRUE(r.collapsed);
    EXPECT_NEAR(r.window_mean, 10.0, 1e-12);  // mean(9, 11, 10)
    EXPECT_NEAR(r.window_std, 1.0, 1e-12);    // sample std of the same three
    EXPECT_NEAR(r.delta, -8.0, 1e-12);
    ASSERT_TRUE(r.z_score.has_value());
    EXPECT_NEAR(*r.z_score, -8.0, 1e-12);
    EXPECT_LT(*r.z_score, -1.0);
}

TEST(CollapseDetector, ResetClearsCollapses) {
    CollapseDetector det(4, -2.0);

    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);
    auto r = det.push_entropy(2.0);
    EXPECT_TRUE(r.collapsed);

    det.reset();
    for (int i = 0; i < 4; ++i) det.push_entropy(10.0);
    r = det.push_entropy(10.0);
    EXPECT_FALSE(r.collapsed);
}

TEST(CollapseDetector, TraceCapped) {
    CollapseDetector det(4, -3.2);
    det.set_max_trace_size(10);

    for (int i = 0; i < 50; ++i) {
        det.push_entropy(static_cast<double>(i));
    }

    EXPECT_EQ(det.entropy_trace().size(), 10u);
    EXPECT_NEAR(det.entropy_trace().back(), 49.0, 1e-10);
}

TEST(CollapseDetector, TraceUnboundedByDefault) {
    CollapseDetector det(4, -3.2);

    for (int i = 0; i < 100; ++i) {
        det.push_entropy(static_cast<double>(i));
    }

    EXPECT_EQ(det.entropy_trace().size(), 100u);
}

// ─── Handrail tests ─────────────────────────────────────────────────────────

TEST(Handrail, LogsCollapses) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 10, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 1);
}

TEST(Handrail, EscalationCount) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 2;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    engine.evaluate(r);
    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 3);
}

TEST(Handrail, ThrottleAction) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::THROTTLE;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.shmem_path = "/tmp/shannon_test_throttle_" + std::to_string(::getpid());
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);

    ::unlink(("/tmp/shannon_test_throttle_" + std::to_string(::getpid())).c_str());
}

TEST(Handrail, KillActionNoCrash) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::KILL;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 100.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

TEST(Handrail, SustainedThresholdOne) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::ALERT;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    cfg.sustained_threshold = 1;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 100.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

// ─── Handrail escalation-ladder regressions ─────────────────────────────────
//
// These four fail on 9440eb8 and earlier. Each pins one measured defect.

// One global cooldown stamp meant the first-collapse ALERT consumed the window
// and the sustained KILL it precedes returned early. With the repo's own
// default cooldown of 5 s, no token stream faster than one token per 5 s could
// ever reach the second rung. Measured on 9440eb8: escalated_actions() == 1.
TEST(Handrail, SustainedKillFiresDespiteTheFirstCollapseAlert) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::ALERT;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 5.0;  // the shipped default

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    engine.evaluate(r);
    engine.evaluate(r);

    EXPECT_EQ(engine.total_collapses(), 3);
    // ALERT on the first, KILL on the third. Two different action kinds, so
    // two different cooldown windows.
    EXPECT_EQ(engine.escalated_actions(), 2);
}

// The same kind is still rate-limited: a second ALERT inside the window must
// not fire. This is the half of the old behaviour that was correct.
TEST(Handrail, SameActionKindStaysRateLimited) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::ALERT;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.on_expansion = HandrailAction::ALERT;
    cfg.sustained_threshold = 99;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 60.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult collapsed{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };
    CollapseResult expanded{
        .entropy = 15.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 7.0, .z_score = 7.0, .collapsed = false,
        .expanded = true, .oscillating = false,
        .event = EntropyEvent::EXPANSION,
        .token_index = 1, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(collapsed);  // ALERT fires, claims the ALERT window
    engine.evaluate(expanded);   // also ALERT, inside the window: suppressed
    engine.evaluate(collapsed);  // run reset by the expansion, ALERT again:
                                 // still inside the window, suppressed

    EXPECT_EQ(engine.escalated_actions(), 1);
}

// collapse_detector.cpp latches .collapsed from the threshold verdict before
// relabelling .event to OSCILLATION, so both flags can be set at once. The old
// if/else-if chain tested .oscillating first, so every collapse inside an
// alternating stretch was dropped from the count and reset the run length.
// Measured on 9440eb8 with four such results: total_collapses() == 0.
TEST(Handrail, CollapseInsideAnOscillatingStretchStillCounts) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.on_oscillation = HandrailAction::LOG_ONLY;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult both{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = true,
        .event = EntropyEvent::OSCILLATION,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    for (int i = 0; i < 4; ++i) engine.evaluate(both);

    EXPECT_EQ(engine.total_collapses(), 4);
    EXPECT_EQ(engine.total_oscillations(), 4);
}

// And the run length survives the oscillation label, so the sustained rung is
// reachable for exactly the alternating pattern the ladder exists to catch.
TEST(Handrail, OscillationLabelDoesNotResetTheCollapseRun) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::ALERT;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    cfg.on_oscillation = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult both{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = true,
        .event = EntropyEvent::OSCILLATION,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(both);
    engine.evaluate(both);
    engine.evaluate(both);

    EXPECT_EQ(engine.total_collapses(), 3);
    EXPECT_EQ(engine.escalated_actions(), 2);  // ALERT then KILL
}

// HandrailAction::CALLBACK was a bare `break`: a configured callback failsafe
// did nothing, silently, while still consuming its cooldown window. Measured on
// 9440eb8: escalated_actions() == 0 and no way to register a handler at all.
TEST(Handrail, CallbackActionInvokesTheRegisteredCallback) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::CALLBACK;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 99;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    int calls = 0;
    double seen_entropy = -1.0;
    engine.set_callback([&](const CollapseResult& r) {
        ++calls;
        seen_entropy = r.entropy;
    });

    CollapseResult r{
        .entropy = 1.25, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 7, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);

    EXPECT_EQ(calls, 1);
    EXPECT_DOUBLE_EQ(seen_entropy, 1.25);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

// With no handler registered, CALLBACK is a no-op and must not be counted as an
// escalation, so a misconfigured engine does not read as a firing failsafe.
TEST(Handrail, CallbackWithoutAHandlerDoesNotCountAsEscalation) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::CALLBACK;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 99;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);

    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 0);
}

// A CALLBACK with no handler does nothing, so it must not claim the cooldown
// window either. On 3e16357 claim_cooldown ran before the handler was resolved,
// so the first no-op burned the window and a handler installed a moment later
// waited out a cooldown it never earned. Both arms here are CALLBACK, so they
// share one window.
TEST(Handrail, CallbackWithoutAHandlerDoesNotBurnTheCooldown) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::CALLBACK;
    cfg.on_expansion = HandrailAction::CALLBACK;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 99;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 60.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult collapsed{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .expanded = false, .oscillating = false,
        .event = EntropyEvent::COLLAPSE,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };
    CollapseResult expanded{
        .entropy = 15.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 7.0, .z_score = 7.0, .collapsed = false,
        .expanded = true, .oscillating = false,
        .event = EntropyEvent::EXPANSION,
        .token_index = 1, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(collapsed);              // no handler: a no-op
    EXPECT_EQ(engine.escalated_actions(), 0);

    int calls = 0;
    engine.set_callback([&](const CollapseResult&) { ++calls; });

    engine.evaluate(expanded);               // the window was never claimed
    EXPECT_EQ(calls, 1) << "the no-op burned the cooldown window";
    EXPECT_EQ(engine.escalated_actions(), 1);
}

TEST(Handrail, SustainedThresholdTwo) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    cfg.sustained_threshold = 2;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.escalated_actions(), 0);

    engine.evaluate(r);
    EXPECT_EQ(engine.escalated_actions(), 1);
    EXPECT_EQ(engine.total_collapses(), 2);
}

TEST(Handrail, ResetClearsState) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 2);

    engine.reset();
    EXPECT_EQ(engine.total_collapses(), 0);
    EXPECT_EQ(engine.escalated_actions(), 0);
}

TEST(Handrail, NonCollapseResetsConsecutive) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::LOG_ONLY;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 2;
    cfg.log_path = "/dev/null";

    HandrailEngine engine(std::move(cfg));

    CollapseResult collapsed{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };
    CollapseResult normal{
        .entropy = 8.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = 0.0, .z_score = 0.0, .collapsed = false,
        .token_index = 1, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(collapsed);
    engine.evaluate(normal);
    engine.evaluate(collapsed);

    EXPECT_EQ(engine.total_collapses(), 2);
}

TEST(Handrail, NoPidNoCrash) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::KILL;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    EXPECT_NO_THROW(engine.evaluate(r));
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

TEST(Handrail, CoreDumpAction) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::COREDUMP;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.monitored_pid = static_cast<pid_t>(999999999);
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    engine.evaluate(r);
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 1);
}

TEST(Handrail, WebhookNoUrlNoCrash) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::WEBHOOK;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.sustained_threshold = 3;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    EXPECT_NO_THROW(engine.evaluate(r));
    EXPECT_EQ(engine.total_collapses(), 1);
}

TEST(Handrail, UnknownActionIsFailClosed) {
    HandrailConfig cfg;
    cfg.on_first_collapse = static_cast<HandrailAction>(99);
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    EXPECT_NO_THROW(engine.evaluate(r));
    EXPECT_EQ(engine.total_collapses(), 1);
    EXPECT_EQ(engine.escalated_actions(), 0);
}

TEST(Handrail, WebhookRejectsNonHttpUrl) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::WEBHOOK;
    cfg.on_sustained_collapse = HandrailAction::LOG_ONLY;
    cfg.webhook_url = "-o/tmp/shannon-curl-injection";
    cfg.log_path = "/dev/null";
    cfg.cooldown_seconds = 0.0;

    HandrailEngine engine(std::move(cfg));

    CollapseResult r{
        .entropy = 1.0, .window_mean = 8.0, .window_std = 1.0,
        .delta = -7.0, .z_score = -7.0, .collapsed = true,
        .token_index = 0, .used_backend = Backend::SCALAR,
    };

    EXPECT_NO_THROW(engine.evaluate(r));
    EXPECT_EQ(engine.total_collapses(), 1);
}

// ─── Types tests ────────────────────────────────────────────────────────────

TEST(Types, BackendEnum) {
    EXPECT_EQ(static_cast<int>(Backend::SCALAR), 0);
    EXPECT_EQ(static_cast<int>(Backend::OPENMP), 1);
    EXPECT_EQ(static_cast<int>(Backend::SSE42), 2);
    EXPECT_EQ(static_cast<int>(Backend::AVX2), 3);
    EXPECT_EQ(static_cast<int>(Backend::AVX512), 4);
    EXPECT_EQ(static_cast<int>(Backend::NEON), 5);
    EXPECT_EQ(static_cast<int>(Backend::STD_SIMD), 6);
    EXPECT_EQ(static_cast<int>(Backend::AUTO), 255);
}

TEST(Types, HandrailActions) {
    HandrailConfig cfg;
    cfg.on_first_collapse = HandrailAction::ALERT;
    cfg.on_sustained_collapse = HandrailAction::KILL;
    EXPECT_EQ(cfg.on_first_collapse, HandrailAction::ALERT);
    EXPECT_EQ(cfg.on_sustained_collapse, HandrailAction::KILL);
}

TEST(Types, DispatchTelemetrySummary) {
    DispatchTelemetry tel;
    tel.backend = Backend::AVX2;
    tel.wall_time_ms = 1.5;
    tel.elements = 1000;
    tel.throughput_meps = 0.667;

    auto s = tel.summary();
    EXPECT_FALSE(s.empty());
    EXPECT_NE(s.find("AVX2"), std::string::npos);
    EXPECT_NE(s.find("1.5"), std::string::npos);
}

TEST(Types, DispatchResultBoolConversion) {
    DispatchResult ok;
    ok.error = DispatchError::OK;
    EXPECT_TRUE(static_cast<bool>(ok));

    DispatchResult fail;
    fail.error = DispatchError::NO_BACKEND;
    EXPECT_FALSE(static_cast<bool>(fail));
}

TEST(Types, EnumCodeFrozenBackendIntegers) {
    EXPECT_EQ(enum_code(Backend::SCALAR), 0);
    EXPECT_EQ(enum_code(Backend::OPENMP), 1);
    EXPECT_EQ(enum_code(Backend::SSE42), 2);
    EXPECT_EQ(enum_code(Backend::AVX2), 3);
    EXPECT_EQ(enum_code(Backend::AVX512), 4);
    EXPECT_EQ(enum_code(Backend::NEON), 5);
    EXPECT_EQ(enum_code(Backend::STD_SIMD), 6);
    EXPECT_EQ(enum_code(Backend::AUTO), 255);
}

#if defined(__cpp_lib_expected)
TEST(Types, DispatchResultExpectedFacade) {
    DispatchResult ok;
    ok.error = DispatchError::OK;
    auto good = ok.as_expected(2.0);
    ASSERT_TRUE(good.has_value());
    EXPECT_DOUBLE_EQ(*good, 2.0);

    DispatchResult fail;
    fail.error = DispatchError::INVALID_ARGS;
    auto bad = fail.as_expected(99.0);
    ASSERT_FALSE(bad.has_value());
    EXPECT_EQ(bad.error(), DispatchError::INVALID_ARGS);

    auto from_ok = DispatchResult::from_expected(EntropyExpected{1.0}, Backend::AVX2, 0.5);
    EXPECT_TRUE(from_ok);
    EXPECT_EQ(from_ok.used_backend, Backend::AVX2);
    EXPECT_DOUBLE_EQ(from_ok.elapsed_ms, 0.5);

    auto from_err = DispatchResult::from_expected(
        std::unexpected(DispatchError::NO_BACKEND), Backend::SCALAR);
    EXPECT_FALSE(from_err);
    EXPECT_EQ(from_err.error, DispatchError::NO_BACKEND);
}

TEST(UnifiedDispatch, ExpectedEntropyOverloads) {
    auto& d = dispatch::UnifiedDispatch::instance();
    d.detect();
    std::vector<double> uniform = {0.25, 0.25, 0.25, 0.25};
    auto h = d.entropy_from_probs(uniform);
    ASSERT_TRUE(h.has_value());
    EXPECT_NEAR(*h, 2.0, 1e-10);

    double out = 42.0;
    auto invalid = d.compute_configurational_entropy(nullptr, 8, out);
    EXPECT_FALSE(invalid);
    auto mapped = invalid.as_expected(out);
    ASSERT_FALSE(mapped.has_value());
    EXPECT_EQ(mapped.error(), DispatchError::INVALID_ARGS);
}
#endif

TEST(Cxx26, CapabilityReportMatchesDialect) {
    // Extra library features (P1928 simd, contracts, reflection, mdspan, …)
    // are optional. Asserting they are absent would fail on a newer GCC even
    // when cxx26.hpp is honest. Only the dialect vs __cplusplus is required.
#if __cplusplus >= 202400L
    EXPECT_TRUE(cxx26::dialect_26);
#else
    EXPECT_FALSE(cxx26::dialect_26);
#endif
#if defined(SHANNON_CXX26_HAS_INCLUDE_EXPERIMENTAL_SIMD)
    EXPECT_TRUE(cxx26::has_experimental_simd_header);
#endif
#if defined(__cpp_lib_simd)
    EXPECT_TRUE(cxx26::has_std_simd);
    EXPECT_EQ(kernels::std_simd_flavor(), kernels::StdSimdFlavor::P1928);
#else
    EXPECT_FALSE(cxx26::has_std_simd);
#endif
#if defined(__cpp_lib_mdspan)
    EXPECT_TRUE(cxx26::has_mdspan);
#else
    EXPECT_FALSE(cxx26::has_mdspan);
#endif
#if defined(__cpp_lib_function_ref)
    EXPECT_TRUE(cxx26::has_function_ref);
#else
    EXPECT_FALSE(cxx26::has_function_ref);
#endif
#if defined(__cpp_contracts)
    EXPECT_TRUE(cxx26::has_contracts);
#else
    EXPECT_FALSE(cxx26::has_contracts);
#endif
#if defined(__cpp_embed)
    EXPECT_TRUE(cxx26::has_embed);
#else
    EXPECT_FALSE(cxx26::has_embed);
#endif
#if defined(__has_embed)
    EXPECT_TRUE(cxx26::has_embed_operator);
#else
    EXPECT_FALSE(cxx26::has_embed_operator);
#endif
#if defined(__cpp_pack_indexing)
    EXPECT_TRUE(cxx26::has_pack_indexing);
#else
    EXPECT_FALSE(cxx26::has_pack_indexing);
#endif
}

TEST(Cxx26, PackIndexingNthType) {
    using T0 = cxx26::nth_type_t<0, int, double, char>;
    using T2 = cxx26::nth_type_t<2, int, double, char>;
    static_assert(std::is_same_v<T0, int>);
    static_assert(std::is_same_v<T2, char>);
    EXPECT_EQ((cxx26::nth_value<0, Backend::SCALAR, Backend::AVX2, Backend::STD_SIMD>),
              Backend::SCALAR);
    EXPECT_EQ((cxx26::nth_value<2, Backend::SCALAR, Backend::AVX2, Backend::STD_SIMD>),
              Backend::STD_SIMD);
}

TEST(Cxx26, EnumNameMatchesTable) {
    for (Backend b : kAllBackends) {
        EXPECT_STREQ(enum_name(b), backend_name(b));
    }
    EXPECT_STREQ(enum_name(static_cast<Backend>(99)), "UNKNOWN");
#if defined(__cpp_impl_reflection) && defined(SHANNON_CXX26_HAS_INCLUDE_META)
    for (Backend b : kAllBackends) {
        EXPECT_EQ(cxx26::reflected_enumerator_name(b), std::string_view(backend_name(b)));
    }
#endif
}

TEST(Cxx26, PlaceholderVariables) {
#if defined(__cpp_placeholder_variables)
    {
        auto _ = 0;
        auto _ = 1;
    }
    EXPECT_TRUE(cxx26::has_placeholder_variables);
#else
    EXPECT_FALSE(cxx26::has_placeholder_variables);
#endif
}

TEST(Cxx26, FunctionRefTokenCallback) {
#if defined(__cpp_lib_function_ref)
    ingest::TokenData seen;
    bool fired = false;
    auto fn = [&](const ingest::TokenData& t) {
        seen = t;
        fired = true;
    };
    ingest::TokenCallbackRef ref = fn;
    ingest::TokenData in;
    in.token_index = 7;
    in.logits = {0.0, 1.0};
    ref(in);
    EXPECT_TRUE(fired);
    EXPECT_EQ(seen.token_index, 7u);
    EXPECT_EQ(seen.logits.size(), 2u);
#else
    GTEST_SKIP() << "std::function_ref not on this toolchain";
#endif
}

TEST(Cxx26, FunctionRefReadOneAcceptsLambda) {
#if defined(__cpp_lib_function_ref)
    ingest::StdinIngester ingester("logits", InputFormat::LOGITS);
    std::istringstream jsonl(R"({"logits":[0.0,1.0,0.0,0.0]})" "\n");
    auto* prev = std::cin.rdbuf(jsonl.rdbuf());
    std::size_t n = 0;
    const bool ok = ingester.read_one([&](const ingest::TokenData& t) {
        n = t.logits.size();
    });
    std::cin.rdbuf(prev);
    EXPECT_TRUE(ok);
    EXPECT_EQ(n, 4u);
#else
    GTEST_SKIP() << "std::function_ref not on this toolchain";
#endif
}

// ─── TerminalAgent tests ────────────────────────────────────────────────────

TEST(TerminalAgent, ProcessLogits) {
    AgentConfig config;
    config.quiet = true;
    TerminalAgent agent(std::move(config));

    std::vector<double> uniform(16, 0.0);
    auto r = agent.process_logits(uniform);
    EXPECT_GT(r.entropy, 0.0);
    EXPECT_EQ(agent.tokens_processed(), 1u);

    for (int i = 0; i < 5; ++i) {
        agent.process_logits(uniform);
    }
    EXPECT_EQ(agent.tokens_processed(), 6u);
}

TEST(TerminalAgent, StopBreaksStdin) {
    AgentConfig config;
    config.quiet = true;
    TerminalAgent agent(std::move(config));

    agent.stop();
    EXPECT_FALSE(agent.detector().token_count() > 0);
}

TEST(TerminalAgent, ResetClears) {
    AgentConfig config;
    config.quiet = true;
    TerminalAgent agent(std::move(config));

    std::vector<double> logits(16, 0.0);
    agent.process_logits(logits);
    agent.process_logits(logits);
    EXPECT_EQ(agent.tokens_processed(), 2u);

    agent.reset();
    EXPECT_EQ(agent.tokens_processed(), 0u);
}

TEST(TerminalAgent, UnknownStreamModeIsFailClosed) {
    AgentConfig config;
    config.quiet = true;
    config.stream_mode = static_cast<StreamMode>(99);
    TerminalAgent agent(std::move(config));
    EXPECT_EQ(agent.run(), 1);
    EXPECT_EQ(agent.tokens_processed(), 0u);
}

// ─── StdinIngester tests ────────────────────────────────────────────────────

TEST(StdinIngester, ParseValidAndInvalid) {
    shannon::ingest::StdinIngester parser("logits", InputFormat::LOGITS);

    shannon::ingest::TokenData data;
    EXPECT_TRUE(parser.parse_jsonl_line(
        R"({"logits": [0.1, 0.2, 0.3, 0.4]})", data));
    EXPECT_EQ(data.logits.size(), 4u);
    EXPECT_NEAR(data.logits[0], 0.1, 1e-10);

    EXPECT_FALSE(parser.parse_jsonl_line("", data));
    EXPECT_FALSE(parser.parse_jsonl_line("# comment", data));
    EXPECT_FALSE(parser.parse_jsonl_line("{}", data));
    EXPECT_FALSE(parser.parse_jsonl_line(
        R"({"other_field": [1.0, 2.0]})", data));
}

TEST(StdinIngester, RejectsNonFiniteTokens) {
    shannon::ingest::StdinIngester parser("logits", InputFormat::LOGITS);
    shannon::ingest::TokenData data;

    // NaN / Inf / -Inf anywhere in the array → token skipped (returns false),
    // never fed to the kernels (H=0.0 would be a false collapse alarm).
    EXPECT_FALSE(parser.parse_jsonl_line(
        R"({"logits": [0.1, nan, 0.3]})", data));
    EXPECT_FALSE(parser.parse_jsonl_line(
        R"({"logits": [inf, 0.2, 0.3]})", data));
    EXPECT_FALSE(parser.parse_jsonl_line(
        R"({"logits": [0.1, 0.2, -inf]})", data));

    // A clean line still parses after the rejected ones.
    EXPECT_TRUE(parser.parse_jsonl_line(
        R"({"logits": [1.0, 2.0, 3.0]})", data));
    EXPECT_EQ(data.logits.size(), 3u);
}

TEST(StdinIngester, UnknownFormatIsFailClosed) {
    shannon::ingest::StdinIngester parser("logits", static_cast<InputFormat>(99));
    shannon::ingest::TokenData data;
    EXPECT_FALSE(parser.parse_jsonl_line(R"({"logits": [0.1, 0.2]})", data));
}

TEST(StdinIngester, LocaleIndependentDecimalParsing) {
    // from_chars always reads '.' as the decimal separator regardless of the
    // C locale, so fractional values parse consistently.
    shannon::ingest::StdinIngester parser("logits", InputFormat::LOGITS);
    shannon::ingest::TokenData data;
    ASSERT_TRUE(parser.parse_jsonl_line(
        R"({"logits": [3.14, 2.71, 0.5]})", data));
    ASSERT_EQ(data.logits.size(), 3u);
    EXPECT_NEAR(data.logits[0], 3.14, 1e-12);
    EXPECT_NEAR(data.logits[1], 2.71, 1e-12);
    EXPECT_NEAR(data.logits[2], 0.5, 1e-12);
}

// ─── TurboQuant tests ───────────────────────────────────────────────────────

TEST(TurboQuant, BuildCodebook) {
    std::vector<double> vals = {0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0};
    auto cb = quant::build_codebook(vals.data(), vals.size(), 2);
    EXPECT_EQ(cb.bits, 2);
    EXPECT_EQ(cb.levels, 4);
    EXPECT_EQ(cb.centroids.size(), 4u);
}

TEST(TurboQuant, QuantizeDequantize) {
    std::vector<double> vals;
    for (int i = 0; i < 100; ++i) {
        vals.push_back(std::sin(i * 0.1) * 5.0);
    }

    auto cb = quant::build_codebook(vals.data(), vals.size(), 4);
    auto qd = quant::quantize(vals.data(), vals.size(), cb);
    EXPECT_EQ(qd.n, 100u);

    auto recovered = quant::dequantize(qd);
    EXPECT_EQ(recovered.size(), 100u);

    double mse = 0.0;
    for (std::size_t i = 0; i < vals.size(); ++i) {
        double err = vals[i] - recovered[i];
        mse += err * err;
    }
    mse /= static_cast<double>(vals.size());
    EXPECT_LT(mse, 2.0);
}

TEST(TurboQuant, QuantizedEntropyTracksFullPrecision) {
    // entropy_quantized used to histogram codebook cell occupancy rather than
    // the distribution, which inverted the two cases that matter: a maximum
    // entropy input has no spread, so every element landed in one cell and the
    // occupancy entropy was 0, while a one-hot input occupied two cells and
    // scored above it. Measured at 4 bits, n = 128000: uniform logits gave
    // 0.000000 against a true 16.965784, and a one-hot gave 0.000144 against a
    // true 0.0. The quantity is now the same configurational entropy the
    // full-precision kernel computes, so the two are comparable.
    std::vector<double> uniform(4096, 0.0);
    std::vector<double> one_hot(4096, -1000.0);
    one_hot[0] = 0.0;

    const double h_uniform_full = kernels::configurational_entropy_scalar(
        uniform.data(), uniform.size());
    const double h_one_hot_full = kernels::configurational_entropy_scalar(
        one_hot.data(), one_hot.size());
    const double h_uniform_q = quant::quantized_entropy(uniform.data(), uniform.size(), 4);
    const double h_one_hot_q = quant::quantized_entropy(one_hot.data(), one_hot.size(), 4);

    EXPECT_NEAR(h_uniform_full, std::log2(4096.0), 1e-10);
    EXPECT_NEAR(h_one_hot_full, 0.0, 1e-10);

    // The ordering the detector depends on: spread reads high, collapse low.
    EXPECT_GT(h_uniform_q, h_one_hot_q);
    // And the quantized value is in the same units as the full-precision one.
    EXPECT_GT(h_uniform_q, 0.5 * h_uniform_full);
    EXPECT_LT(h_one_hot_q, 1.0);
}

TEST(TurboQuant, OccupancyEntropyIsTheOldQuantityAndBounded) {
    // Kept under a name that says what it is. Bounded by `bits` regardless of n,
    // and 0 for a zero-spread input, which is why it must never be compared
    // against a threshold calibrated in distribution bits.
    std::vector<double> uniform(1024, 0.0);
    auto cb = quant::build_codebook(uniform.data(), uniform.size(), 4);
    auto qd = quant::quantize(uniform.data(), uniform.size(), cb);
    const double occupancy = quant::codebook_occupancy_entropy(qd);
    EXPECT_GE(occupancy, 0.0);
    EXPECT_LE(occupancy, 4.0);
    EXPECT_NEAR(occupancy, 0.0, 1e-12) << "zero spread puts every element in one cell";
}

TEST(TurboQuant, NaNAtIndexZeroDoesNotPoisonTheCodebook) {
    // The min/max scan seeded vmin/vmax from values[0] and started the isfinite
    // guard at i = 1, so a NaN at index 0 made every centroid NaN, every
    // comparison in quantize() false, and the whole input land in cell 0.
    std::vector<double> vals(64, 0.0);
    for (std::size_t i = 0; i < vals.size(); ++i) vals[i] = static_cast<double>(i);
    vals[0] = std::numeric_limits<double>::quiet_NaN();

    auto cb = quant::build_codebook(vals.data(), vals.size(), 4);
    for (double c : cb.centroids) {
        EXPECT_FALSE(std::isnan(c)) << "a NaN at index 0 must not reach the centroids";
    }
    EXPECT_TRUE(std::isfinite(cb.scale));
    EXPECT_TRUE(std::isfinite(cb.offset));
    EXPECT_GT(cb.scale, 0.0);
}

TEST(TurboQuant, DefaultCodebookAndEmptyInputAreSafe) {
    // bits/levels/scale/offset had no default initializers, and build_codebook
    // returned before assigning scale and offset when n == 0.
    quant::Codebook fresh{};
    EXPECT_EQ(fresh.levels, 1 << kDefaultTurboQuantBits);
    EXPECT_EQ(fresh.scale, 1.0);
    EXPECT_EQ(fresh.offset, 0.0);

    auto empty = quant::build_codebook(nullptr, 0, 4);
    EXPECT_EQ(empty.levels, 16);
    EXPECT_EQ(empty.scale, 1.0);
    EXPECT_EQ(empty.offset, 0.0);
    EXPECT_EQ(empty.centroids.size(), 16u);

    std::vector<double> all_nan(8, std::numeric_limits<double>::quiet_NaN());
    auto nan_cb = quant::build_codebook(all_nan.data(), all_nan.size(), 4);
    for (double c : nan_cb.centroids) EXPECT_FALSE(std::isnan(c));
}

// Malformed input must fail closed, exactly as the full-precision kernel does.
// These four fail on 3e16357: quantization replaces every value with a finite
// centroid, so with no finite support the recovered vector is n equal centroids
// and the entropy of n equal values is log2(n) -- the maximum, where the
// contract is 0.0. Measured there: 3.000000, 4.000000, 3.000000, 3.000000.
TEST(TurboQuant, MalformedInputFailsClosedLikeTheFullPrecisionKernel) {
    const double nan_v = std::numeric_limits<double>::quiet_NaN();
    const double inf_v = std::numeric_limits<double>::infinity();

    struct Case { const char* name; std::vector<double> values; };
    const std::vector<Case> cases = {
        {"all NaN, n=8",          std::vector<double>(8, nan_v)},
        {"all NaN, n=16",         std::vector<double>(16, nan_v)},
        {"all -inf, n=8",         std::vector<double>(8, -inf_v)},
        {"one +inf among zeros",  {0.0, 0.0, 0.0, inf_v, 0.0, 0.0, 0.0, 0.0}},
    };

    for (const auto& c : cases) {
        const double full = shannon::kernels::configurational_entropy_scalar(
            c.values.data(), c.values.size());
        const double quant = shannon::quant::quantized_entropy(
            c.values.data(), c.values.size(), 4);
        EXPECT_DOUBLE_EQ(full, 0.0) << c.name << ": the full-precision contract moved";
        EXPECT_DOUBLE_EQ(quant, 0.0)
            << c.name << ": quantized entropy must fail closed, not report log2(n)";
    }
}

// The guard must not fire on well-formed input. A single NaN beside real values
// is still well-formed for this purpose -- there is finite support and no
// positive infinity -- so it is quantized over that support, not zeroed.
TEST(TurboQuant, SupportGuardDoesNotFireOnWellFormedInput) {
    const double nan_v = std::numeric_limits<double>::quiet_NaN();

    const std::vector<double> uniform(8, 0.0);
    EXPECT_NEAR(shannon::quant::quantized_entropy(uniform.data(), uniform.size(), 4),
                3.0, 1e-9);   // log2(8), and the full-precision kernel agrees

    const std::vector<double> mixed{nan_v, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0};
    const double q = shannon::quant::quantized_entropy(mixed.data(), mixed.size(), 4);
    EXPECT_GT(q, 1.0) << "a lone NaN must not zero the whole result";
    EXPECT_LT(q, 3.0);
}

TEST(TurboQuant, EntropyBounded) {
    std::vector<double> uniform(16, 0.0);
    for (int i = 0; i < 16; ++i) uniform[i] = static_cast<double>(i);
    double h_full = kernels::configurational_entropy_scalar(uniform.data(), 16);
    double h_quant = quant::quantized_entropy(uniform.data(), 16, 4);

    EXPECT_GT(h_full, 0.0);
    EXPECT_GT(h_quant, 0.0);
    EXPECT_LE(h_quant, 4.0);
}
