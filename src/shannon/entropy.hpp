// entropy.hpp — Entropy kernel declarations for all backends
//
// Pure C++20 entropy collapse detection — Le Bonhomme Pharma / NRGlab
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include <cmath>
#include <cstddef>
#include <limits>
#include <span>

namespace shannon::kernels {

namespace detail {
// What counts as a corrupt token, as distinct from a legitimately extreme one.
//
// Two readings here are correct and are NOT corruption:
//   - a -inf logit or logprob is a properly masked token; the support scan
//     drops it and the entropy is taken over what remains.
//   - a +inf LOGIT is a certain token, so the distribution is a delta and
//     0 bits is its true entropy (see configurational_entropy below).
//
// These are corruption, and before this gate each produced a plausible number:
//   - a NaN anywhere. The `p > kEpsilon` guard drops the lane, so the token
//     read exactly as if it had been masked: on eight uniform tokens, 2.625
//     bits from logprobs and log2(7) from logits, byte-identical to a -inf
//     token. No alarm, no trace, and the window mean moved as if the token
//     had been fine. Nothing covered this case.
//   - a positive logprob, +inf included, which claims a probability above 1.
//     exp() poisons the sum and fmax clamps it, so the token read as 0 bits,
//     i.e. as a total collapse, which then depressed the window mean and
//     raised the bar for the next genuine drop.
//
// Two corruptions, two different wrong answers, in opposite directions. Both
// now leave the detector's window untouched and are counted instead, so a
// corrupt stream neither fires a false alarm nor passes for a healthy one.
enum class InputKind { Logits, Probs, Logprobs };

[[nodiscard]] inline bool scan_input_malformed(std::span<const double> v,
                                               InputKind kind) noexcept {
    const double pinf = std::numeric_limits<double>::infinity();
    for (const double x : v) {
        if (std::isnan(x)) return true;
        switch (kind) {
            case InputKind::Logits:
                break;                                   // +inf is a delta, -inf is masked
            case InputKind::Probs:
                if (x < 0.0 || x > 1.0) return true;     // +inf caught by x > 1.0
                break;
            case InputKind::Logprobs:
                if (x > 0.0) return true;                // +inf caught by x > 0.0
                break;
        }
    }
    return false;
}


// Pointer+size → span without constructing a non-empty span from nullptr
// (which is UB). Empty / null inputs become an empty span; kernels treat
// n <= 1 as H = 0.
[[nodiscard]] inline std::span<const double>
as_span(const double* p, std::size_t n) noexcept {
    if (p == nullptr || n == 0) {
        return {};
    }
    return std::span<const double>{p, n};
}

}  // namespace detail

// ─── Configurational entropy (log-sum-exp from logits) ────────────────────────

[[nodiscard]] double configurational_entropy_scalar(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_scalar(const double* w, std::size_t n) noexcept {
    return configurational_entropy_scalar(detail::as_span(w, n));
}

#if defined(SHANNON_USE_OPENMP)
[[nodiscard]] double configurational_entropy_omp(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_omp(const double* w, std::size_t n) noexcept {
    return configurational_entropy_omp(detail::as_span(w, n));
}
#endif

#if defined(SHANNON_USE_SSE42) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double configurational_entropy_sse42(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_sse42(const double* w, std::size_t n) noexcept {
    return configurational_entropy_sse42(detail::as_span(w, n));
}
#endif

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double configurational_entropy_avx2(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_avx2(const double* w, std::size_t n) noexcept {
    return configurational_entropy_avx2(detail::as_span(w, n));
}
#endif

#if defined(SHANNON_USE_AVX512) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double configurational_entropy_avx512(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_avx512(const double* w, std::size_t n) noexcept {
    return configurational_entropy_avx512(detail::as_span(w, n));
}
#endif

// Portable SIMD Horner kernel. Always linked. std_simd_kernels_built() is false
// when neither P1928 `<simd>` nor libstdc++ Parallelism TS is available, or
// SHANNON_NO_STD_SIMD is set. Flavor says which ABI the TU actually compiled.
enum class StdSimdFlavor : unsigned char {
    Stub = 0,
    ExperimentalTs = 1,
    P1928 = 2,
};
[[nodiscard]] bool std_simd_kernels_built() noexcept;
[[nodiscard]] StdSimdFlavor std_simd_flavor() noexcept;
[[nodiscard]] double configurational_entropy_std_simd(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_std_simd(const double* w, std::size_t n) noexcept {
    return configurational_entropy_std_simd(detail::as_span(w, n));
}
[[nodiscard]] double entropy_from_probs_std_simd(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_std_simd(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_std_simd(detail::as_span(p, n));
}
[[nodiscard]] double entropy_from_logprobs_std_simd(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_std_simd(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_std_simd(detail::as_span(lp, n));
}

#if defined(SHANNON_USE_NEON) && (defined(__ARM_NEON) || defined(__aarch64__))
[[nodiscard]] double configurational_entropy_neon(std::span<const double> w) noexcept;
[[nodiscard]] inline double configurational_entropy_neon(const double* w, std::size_t n) noexcept {
    return configurational_entropy_neon(detail::as_span(w, n));
}
[[nodiscard]] double entropy_from_probs_neon(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_neon(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_neon(detail::as_span(p, n));
}
[[nodiscard]] double entropy_from_logprobs_neon(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_neon(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_neon(detail::as_span(lp, n));
}
#endif

// ─── Shannon entropy from probabilities ───────────────────────────────────────

[[nodiscard]] double entropy_from_probs_scalar(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_scalar(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_scalar(detail::as_span(p, n));
}

#if defined(SHANNON_USE_OPENMP)
[[nodiscard]] double entropy_from_probs_omp(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_omp(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_omp(detail::as_span(p, n));
}
#endif

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double entropy_from_probs_avx2(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_avx2(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_avx2(detail::as_span(p, n));
}
#endif

#if defined(SHANNON_USE_AVX512) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double entropy_from_probs_avx512(std::span<const double> p) noexcept;
[[nodiscard]] inline double entropy_from_probs_avx512(const double* p, std::size_t n) noexcept {
    return entropy_from_probs_avx512(detail::as_span(p, n));
}
#endif

// ─── Shannon entropy from log-probabilities ───────────────────────────────────

[[nodiscard]] double entropy_from_logprobs_scalar(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_scalar(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_scalar(detail::as_span(lp, n));
}

#if defined(SHANNON_USE_OPENMP)
[[nodiscard]] double entropy_from_logprobs_omp(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_omp(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_omp(detail::as_span(lp, n));
}
#endif

#if defined(SHANNON_USE_AVX2) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double entropy_from_logprobs_avx2(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_avx2(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_avx2(detail::as_span(lp, n));
}
#endif

#if defined(SHANNON_USE_AVX512) && (defined(__x86_64__) || defined(_M_X64))
[[nodiscard]] double entropy_from_logprobs_avx512(std::span<const double> lp) noexcept;
[[nodiscard]] inline double entropy_from_logprobs_avx512(const double* lp, std::size_t n) noexcept {
    return entropy_from_logprobs_avx512(detail::as_span(lp, n));
}
#endif

}  // namespace shannon::kernels
