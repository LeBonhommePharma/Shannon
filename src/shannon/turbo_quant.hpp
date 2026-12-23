// turbo_quant.hpp — TurboQuant integration for Shannon 2.0
//
// Ported from FlexAIDdS TurboQuant.h. Provides MSE-optimal scalar quantization
// for zero-overhead entropy monitoring on quantized token distributions.
//
// The "bounded entropy error < 0.01 bits" guarantee from arXiv:2504.19874 applies
// only to normalized probability distributions. For arbitrary logit vectors, the
// quantized entropy may differ from full-precision entropy by more than 1 bit
// depending on the spread and quantization resolution.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/config.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace shannon::quant {

// ─── Codebook for scalar quantization ────────────────────────────────────────

struct Codebook {
    // Default-initialised: build_codebook used to return before assigning
    // scale and offset when n == 0, and a default-constructed Codebook had
    // indeterminate bits/levels/scale/offset. A garbage `levels` then became a
    // huge size_t in `std::vector<int> counts(levels)` or an out-of-bounds read
    // of `centroids[0]`.
    int bits{kDefaultTurboQuantBits};  // Quantization bits (default: 4)
    int levels{1 << kDefaultTurboQuantBits};  // 2^bits
    std::vector<double> centroids;     // levels centroids
    double scale{1.0};                 // Global scale factor
    double offset{0.0};                // Offset before quantization
};

// ─── Quantized token distribution ────────────────────────────────────────────

struct QuantizedDistribution {
    std::vector<uint8_t> indices;   // Quantized indices (4-bit packed)
    Codebook codebook;
    std::size_t n;                  // Original distribution size
};

// ─── TurboQuant operations ───────────────────────────────────────────────────

// Build optimal codebook from a sample distribution using Lloyd-Max
Codebook build_codebook(const double* values, std::size_t n, int bits = kDefaultTurboQuantBits);

// Quantize a distribution using a pre-built codebook
QuantizedDistribution quantize(const double* values, std::size_t n, const Codebook& cb);

// Dequantize to recover approximate probabilities
std::vector<double> dequantize(const QuantizedDistribution& qd);

// Entropy of the quantized distribution, in bits.
//
// This dequantizes and evaluates the same configurational entropy as the
// full-precision kernel, so the result is comparable with
// shannon::kernels::configurational_entropy_* and with a detector threshold
// expressed in distribution bits.
//
// It used to histogram how many *elements* landed in each codebook cell and
// take H of that occupancy instead, which is a different quantity: it is
// bounded above by `bits` regardless of n, and it is inverted in the two cases
// that matter. A maximum-entropy input has no spread, so every element
// quantizes to one cell and the occupancy entropy is 0; a one-hot input has
// two cells occupied and scores above it. Measured at 4 bits, n = 128000:
// uniform logits gave 0.000000 against a true 16.965784, and a one-hot gave
// 0.000144 against a true 0.0.
double entropy_quantized(const QuantizedDistribution& qd);

// Entropy of the codebook's cell-occupancy histogram, in bits.
//
// This is the quantity entropy_quantized used to return. It is a property of
// the quantizer, not of the distribution: it measures how evenly the cells are
// used, is bounded by `bits`, and must not be compared against a detector
// threshold calibrated in distribution bits. Kept because it is a legitimate
// diagnostic of codebook utilisation, under a name that says so.
double codebook_occupancy_entropy(const QuantizedDistribution& qd);

// Full pipeline: quantize + compute entropy in one pass
double quantized_entropy(const double* logits, std::size_t n,
                         int bits = kDefaultTurboQuantBits);

}  // namespace shannon::quant
