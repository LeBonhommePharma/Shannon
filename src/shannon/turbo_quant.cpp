// turbo_quant.cpp — TurboQuant implementation for Shannon 2.0
//
// MSE-optimal scalar quantization using Lloyd-Max algorithm.
// Provides bounded-entropy-error monitoring of quantized token distributions.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/turbo_quant.hpp"

#include "shannon/entropy.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace shannon::quant {

// ─── Codebook construction (Lloyd-Max) ───────────────────────────────────────

Codebook build_codebook(const double* values, std::size_t n, int bits) {
    Codebook cb;
    if (bits < 1) bits = 1;
    if (bits > 8) bits = 8;
    cb.bits = bits;
    cb.levels = 1 << bits;
    cb.centroids.resize(cb.levels);
    cb.offset = 0.0;
    cb.scale = 1.0;

    if (n == 0 || values == nullptr) return cb;

    // Find min/max over the FINITE support. The scan used to seed vmin/vmax
    // from values[0] and start the isfinite guard at i = 1, so a NaN at index 0
    // poisoned both bounds, every centroid became NaN, every comparison in
    // quantize() was false, and the whole input landed in cell 0.
    double vmin = std::numeric_limits<double>::infinity();
    double vmax = -std::numeric_limits<double>::infinity();
    bool any_finite = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (!std::isfinite(values[i])) continue;
        any_finite = true;
        if (values[i] < vmin) vmin = values[i];
        if (values[i] > vmax) vmax = values[i];
    }
    if (!any_finite) {
        for (int i = 0; i < cb.levels; ++i) cb.centroids[i] = 0.0;
        return cb;
    }

    cb.offset = vmin;
    cb.scale = (vmax > vmin) ? (vmax - vmin) : 1.0;

    // Initialize centroids uniformly
    for (int i = 0; i < cb.levels; ++i) {
        cb.centroids[i] = vmin + (static_cast<double>(i) + 0.5) * cb.scale / cb.levels;
    }

    // Lloyd-Max iterations (5 iterations sufficient for convergence)
    for (int iter = 0; iter < 5; ++iter) {
        // Assign values to nearest centroid and compute new centroids
        std::vector<double> sums(cb.levels, 0.0);
        std::vector<int> counts(cb.levels, 0);

        for (std::size_t i = 0; i < n; ++i) {
            // Skip non-finite values here too, not only in the min/max scan.
            // For a NaN every distance comparison is false, so best stays 0 and
            // `sums[0] += NaN` poisons centroid 0 — which put the whole input
            // in cell 0 and made the reported entropy 0.0.
            if (!std::isfinite(values[i])) continue;
            int best = 0;
            double best_dist = std::abs(values[i] - cb.centroids[0]);
            for (int j = 1; j < cb.levels; ++j) {
                double d = std::abs(values[i] - cb.centroids[j]);
                if (d < best_dist) {
                    best_dist = d;
                    best = j;
                }
            }
            sums[best] += values[i];
            counts[best]++;
        }

        // Update centroids
        for (int j = 0; j < cb.levels; ++j) {
            if (counts[j] > 0) {
                cb.centroids[j] = sums[j] / counts[j];
            }
        }
    }

    return cb;
}

// ─── Quantize ────────────────────────────────────────────────────────────────

QuantizedDistribution quantize(const double* values, std::size_t n, const Codebook& cb) {
    QuantizedDistribution qd;
    qd.codebook = cb;
    qd.n = n;
    qd.indices.resize(n);

    // Record the source's support before quantization erases it. Mirrors
    // detail::scan_logit_support in entropy_algorithm.hpp.
    qd.source_any_finite = false;
    qd.source_any_pos_inf = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (std::isfinite(values[i])) {
            qd.source_any_finite = true;
        } else if (values[i] > 0.0) {   // +infinity; NaN compares false
            qd.source_any_pos_inf = true;
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        int best = 0;
        double best_dist = std::abs(values[i] - cb.centroids[0]);
        for (int j = 1; j < cb.levels; ++j) {
            double d = std::abs(values[i] - cb.centroids[j]);
            if (d < best_dist) {
                best_dist = d;
                best = j;
            }
        }
        qd.indices[i] = static_cast<uint8_t>(best);
    }

    return qd;
}

// ─── Dequantize ──────────────────────────────────────────────────────────────

std::vector<double> dequantize(const QuantizedDistribution& qd) {
    std::vector<double> result(qd.n);
    for (std::size_t i = 0; i < qd.n; ++i) {
        result[i] = qd.codebook.centroids[qd.indices[i]];
    }
    return result;
}

// ─── Entropy of the quantized distribution ───────────────────────────────────
//
// Dequantize, then evaluate the same configurational entropy as the
// full-precision kernel, so the two are comparable. See the note in
// turbo_quant.hpp for what this returned before and why it was inverted.

double entropy_quantized(const QuantizedDistribution& qd) {
    if (qd.n <= 1) return 0.0;
    // Same fail-closed contract as configurational_entropy: a positive infinity
    // makes the normalisation meaningless, and no finite support means there is
    // nothing to measure. Without this the recovered vector is n equal
    // centroids and the result is log2(n), the maximum.
    if (qd.source_any_pos_inf || !qd.source_any_finite) return 0.0;
    const std::vector<double> recovered = dequantize(qd);
    if (recovered.size() <= 1) return 0.0;
    return kernels::configurational_entropy_scalar(recovered.data(), recovered.size());
}

// ─── Codebook cell-occupancy entropy ─────────────────────────────────────────
//
// Histogram of how many elements landed in each cell:
// H = -Σ (count_k / N) * log2(count_k / N). A property of the quantizer, not of
// the distribution; bounded above by `bits`.

double codebook_occupancy_entropy(const QuantizedDistribution& qd) {
    if (qd.n == 0 || qd.codebook.levels <= 0) return 0.0;

    std::vector<int> counts(static_cast<std::size_t>(qd.codebook.levels), 0);
    for (std::size_t i = 0; i < qd.n; ++i) {
        counts[qd.indices[i]]++;
    }

    double h = 0.0;
    const double inv_n = 1.0 / static_cast<double>(qd.n);

    for (int k = 0; k < qd.codebook.levels; ++k) {
        if (counts[k] > 0) {
            double p = static_cast<double>(counts[k]) * inv_n;
            h -= p * std::log2(p);
        }
    }

    return std::max(0.0, h);
}

// ─── Full pipeline ───────────────────────────────────────────────────────────

double quantized_entropy(const double* logits, std::size_t n, int bits) {
    if (n <= 1) return 0.0;

    auto cb = build_codebook(logits, n, bits);
    auto qd = quantize(logits, n, cb);
    return entropy_quantized(qd);
}

}  // namespace shannon::quant
