// jepa_math.hpp — Latent distance and the rejected marginal-std hinge
//
// The latent losses are distances between embedding vectors.
// variance_penalty is the old per-dimension standard-deviation floor.
// It is not the training objective: a rank-1 cloud scaled along a dense
// direction clears any fixed gamma. The −TΔS floor lives in free_energy.hpp.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/jepa.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace shannon::jepa {

// Overwrites A (row-major, n × n, symmetric). Eigenvalues are unsorted.
// Classic Jacobi rotations; the 2×2 case [[2, 1], [1, 2]] yields {1, 3}.
inline void jacobi_eigenvalues(std::vector<double> A, std::size_t n, std::vector<double>& evals) {
    if (A.size() != n * n) {
        throw std::invalid_argument("jacobi_eigenvalues: matrix size does not match n");
    }
    evals.assign(n, 0.0);
    if (n == 0) return;
    if (n == 1) {
        evals[0] = A[0];
        return;
    }

    constexpr int kMaxSweeps = 64;
    for (int sweep = 0; sweep < kMaxSweeps; ++sweep) {
        double off = 0.0;
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                off += std::abs(A[p * n + q]);
            }
        }
        if (off < 1.0e-14) break;

        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = A[p * n + q];
                if (std::abs(apq) < 1.0e-18) continue;
                const double app = A[p * n + p];
                const double aqq = A[q * n + q];
                const double tau = (aqq - app) / (2.0 * apq);
                const double t = (tau >= 0.0)
                    ? 1.0 / (tau + std::sqrt(1.0 + tau * tau))
                    : -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;

                A[p * n + p] = app - t * apq;
                A[q * n + q] = aqq + t * apq;
                A[p * n + q] = 0.0;
                A[q * n + p] = 0.0;

                for (std::size_t r = 0; r < n; ++r) {
                    if (r == p || r == q) continue;
                    const double arp = A[r * n + p];
                    const double arq = A[r * n + q];
                    const double new_rp = c * arp - s * arq;
                    const double new_rq = s * arp + c * arq;
                    A[r * n + p] = new_rp;
                    A[p * n + r] = new_rp;
                    A[r * n + q] = new_rq;
                    A[q * n + r] = new_rq;
                }
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        evals[i] = A[i * n + i];
    }
}

// Mean smooth-L1 or mean ½‖pred − target‖² over the batch × dim elements,
// or the batch-mean of ½‖pred/‖pred‖ − target/‖target‖‖².
// d_pred and d_target are fully written (not accumulated) when non-null.
// The target gradient is the analytic ∂L/∂target. Callers that stop the
// gradient simply do not back-propagate it.
inline double latent_distance(
    LossKind kind,
    const double* pred,
    const double* target,
    std::size_t batch,
    std::size_t dim,
    double beta,
    double* d_pred,
    double* d_target) {
    if (batch == 0 || dim == 0) return 0.0;
    if (pred == nullptr || target == nullptr) {
        throw std::invalid_argument("latent_distance: null tensor");
    }

    if (kind == LossKind::SmoothL1 || kind == LossKind::L2) {
        if (kind == LossKind::SmoothL1 && !(beta > 0.0)) {
            throw std::invalid_argument("smooth_l1 beta must be positive");
        }
        const std::size_t n = batch * dim;
        const double inv = 1.0 / static_cast<double>(n);
        double sum = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double diff = pred[i] - target[i];
            double element = 0.0;
            double slope = 0.0;
            if (kind == LossKind::SmoothL1) {
                const double magnitude = std::abs(diff);
                if (magnitude <= beta) {
                    element = 0.5 * diff * diff / beta;
                    slope = diff / beta;
                } else {
                    element = magnitude - 0.5 * beta;
                    slope = std::copysign(1.0, diff);
                }
            } else {
                element = 0.5 * diff * diff;
                slope = diff;
            }
            sum += element;
            if (d_pred != nullptr) d_pred[i] = slope * inv;
            if (d_target != nullptr) d_target[i] = -slope * inv;
        }
        return sum * inv;
    }

    if (kind == LossKind::NormalizedL2) {
        constexpr double kNormEps = 1.0e-12;
        double sum = 0.0;
        std::vector<double> diff(dim, 0.0);
        for (std::size_t b = 0; b < batch; ++b) {
            const double* p = pred + b * dim;
            const double* t = target + b * dim;
            double sp2 = kNormEps;
            double st2 = kNormEps;
            for (std::size_t d = 0; d < dim; ++d) {
                sp2 += p[d] * p[d];
                st2 += t[d] * t[d];
            }
            const double sp = std::sqrt(sp2);
            const double st = std::sqrt(st2);
            double row = 0.0;
            for (std::size_t d = 0; d < dim; ++d) {
                diff[d] = p[d] / sp - t[d] / st;
                row += diff[d] * diff[d];
            }
            sum += 0.5 * row;

            if (d_pred != nullptr || d_target != nullptr) {
                const double inv_b = 1.0 / static_cast<double>(batch);
                double dot_gp = 0.0;
                double dot_gt = 0.0;
                for (std::size_t d = 0; d < dim; ++d) {
                    dot_gp += (diff[d] * inv_b) * p[d];
                    dot_gt += (-diff[d] * inv_b) * t[d];
                }
                const double sp3 = sp * sp * sp;
                const double st3 = st * st * st;
                for (std::size_t d = 0; d < dim; ++d) {
                    const double gp = diff[d] * inv_b;
                    const double gt = -diff[d] * inv_b;
                    if (d_pred != nullptr) {
                        d_pred[b * dim + d] = gp / sp - p[d] * dot_gp / sp3;
                    }
                    if (d_target != nullptr) {
                        d_target[b * dim + d] = gt / st - t[d] * dot_gt / st3;
                    }
                }
            }
        }
        return sum / static_cast<double>(batch);
    }

    throw std::invalid_argument("latent_distance: unknown loss kind");
}

// Population (1/batch) per-dimension std hinge: mean_j relu(gamma − std_j).
// batch < 2 has no spread; the hinge is 0 and so is its gradient.
inline double variance_penalty(
    const double* z,
    std::size_t batch,
    std::size_t dim,
    double gamma,
    double eps) {
    if (z == nullptr || batch < 2 || dim == 0) return 0.0;
    if (!(eps > 0.0)) {
        throw std::invalid_argument("variance_penalty: eps must be positive");
    }
    double acc = 0.0;
    for (std::size_t j = 0; j < dim; ++j) {
        double mean = 0.0;
        for (std::size_t b = 0; b < batch; ++b) mean += z[b * dim + j];
        mean /= static_cast<double>(batch);
        double var = 0.0;
        for (std::size_t b = 0; b < batch; ++b) {
            const double d = z[b * dim + j] - mean;
            var += d * d;
        }
        var /= static_cast<double>(batch);
        const double stddev = std::sqrt(var + eps);
        const double hinge = gamma - stddev;
        if (hinge > 0.0) acc += hinge;
    }
    return acc / static_cast<double>(dim);
}

// Adds scale * ∂penalty/∂z onto dz. dz must already hold the latent-loss
// gradient (or zeros). scale is the variance-loss weight λ.
inline void accumulate_variance_penalty_grad(
    const double* z,
    std::size_t batch,
    std::size_t dim,
    double gamma,
    double eps,
    double scale,
    double* dz) {
    if (z == nullptr || dz == nullptr || batch < 2 || dim == 0 || scale == 0.0) return;
    if (!(eps > 0.0)) {
        throw std::invalid_argument("variance_penalty grad: eps must be positive");
    }
    const double inv_b = 1.0 / static_cast<double>(batch);
    const double inv_d = 1.0 / static_cast<double>(dim);
    for (std::size_t j = 0; j < dim; ++j) {
        double mean = 0.0;
        for (std::size_t b = 0; b < batch; ++b) mean += z[b * dim + j];
        mean *= inv_b;
        double var = 0.0;
        for (std::size_t b = 0; b < batch; ++b) {
            const double d = z[b * dim + j] - mean;
            var += d * d;
        }
        var *= inv_b;
        const double stddev = std::sqrt(var + eps);
        if (stddev >= gamma) continue;
        const double g_std = -scale * inv_d;
        for (std::size_t b = 0; b < batch; ++b) {
            const double centred = z[b * dim + j] - mean;
            dz[b * dim + j] += g_std * centred / (static_cast<double>(batch) * stddev);
        }
    }
}

inline RepresentationDiagnostics diagnose_representation(
    const double* z,
    std::size_t batch,
    std::size_t dim) {
    RepresentationDiagnostics out;
    if (z == nullptr || batch == 0 || dim == 0) return out;
    if (batch < 2) {
        out.collapsed_dim_fraction = 1.0;
        return out;
    }

    std::vector<double> mean(dim, 0.0);
    for (std::size_t b = 0; b < batch; ++b) {
        for (std::size_t j = 0; j < dim; ++j) mean[j] += z[b * dim + j];
    }
    const double inv_b = 1.0 / static_cast<double>(batch);
    for (std::size_t j = 0; j < dim; ++j) mean[j] *= inv_b;

    double var_sum = 0.0;
    double std_sum = 0.0;
    double std_min = 0.0;
    std::size_t n_collapsed = 0;
    for (std::size_t j = 0; j < dim; ++j) {
        double var = 0.0;
        for (std::size_t b = 0; b < batch; ++b) {
            const double d = z[b * dim + j] - mean[j];
            var += d * d;
        }
        var *= inv_b;
        const double stddev = std::sqrt(std::max(0.0, var));
        var_sum += var;
        std_sum += stddev;
        if (j == 0 || stddev < std_min) std_min = stddev;
        if (stddev < kCollapsedStd) ++n_collapsed;
    }
    out.variance_mean = var_sum / static_cast<double>(dim);
    out.std_mean = std_sum / static_cast<double>(dim);
    out.std_min = std_min;
    out.collapsed_dim_fraction =
        static_cast<double>(n_collapsed) / static_cast<double>(dim);

    std::vector<double> cov(dim * dim, 0.0);
    for (std::size_t b = 0; b < batch; ++b) {
        for (std::size_t i = 0; i < dim; ++i) {
            const double ci = z[b * dim + i] - mean[i];
            for (std::size_t j = 0; j < dim; ++j) {
                cov[i * dim + j] += ci * (z[b * dim + j] - mean[j]);
            }
        }
    }
    for (double& c : cov) c *= inv_b;

    std::vector<double> evals;
    jacobi_eigenvalues(cov, dim, evals);
    double mass = 0.0;
    for (double e : evals) {
        if (e > 0.0) mass += e;
    }
    if (!(mass > 0.0)) return out;

    double spectral_entropy = 0.0;
    for (double e : evals) {
        if (!(e > 0.0)) continue;
        const double p = e / mass;
        spectral_entropy -= p * std::log(p);
    }
    out.effective_rank = std::exp(spectral_entropy);
    return out;
}

}  // namespace shannon::jepa
