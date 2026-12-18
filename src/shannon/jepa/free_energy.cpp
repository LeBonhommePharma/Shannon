// free_energy.cpp — Spectral entropy of a Boltzmann-weighted latent ensemble
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/free_energy.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace shannon::jepa {

namespace {

struct Spectrum {
    std::vector<double> eigenvalues;
    std::vector<double> eigenvectors; // row-major, columns are eigenvectors
};

Spectrum symmetric_eigen(const std::vector<double>& matrix, std::size_t n) {
    Spectrum out;
    out.eigenvalues.assign(n, 0.0);
    out.eigenvectors.assign(n * n, 0.0);
    if (n == 0) return out;
    for (std::size_t i = 0; i < n; ++i) out.eigenvectors[i * n + i] = 1.0;
    if (n == 1) {
        out.eigenvalues[0] = matrix.empty() ? 0.0 : matrix[0];
        return out;
    }

    std::vector<double> A = matrix;
    constexpr int kMaxSweeps = 64;
    for (int sweep = 0; sweep < kMaxSweeps; ++sweep) {
        double off = 0.0;
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) off += std::abs(A[p * n + q]);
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
                for (std::size_t r = 0; r < n; ++r) {
                    const double vip = out.eigenvectors[r * n + p];
                    const double viq = out.eigenvectors[r * n + q];
                    out.eigenvectors[r * n + p] = c * vip - s * viq;
                    out.eigenvectors[r * n + q] = s * vip + c * viq;
                }
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) out.eigenvalues[i] = std::max(0.0, A[i * n + i]);
    return out;
}

}  // namespace

LatentFreeEnergy latent_free_energy(
    const double* latents,
    const double* weights,
    std::size_t n,
    std::size_t dim,
    double temperature_K,
    const double* energies,
    double* latent_gradient) {
    if (!(temperature_K > 0.0) || !std::isfinite(temperature_K)) {
        throw std::invalid_argument("latent_free_energy: temperature_K must be positive");
    }
    LatentFreeEnergy out;
    if (n == 0 || dim == 0) return out;
    if (latents == nullptr) {
        throw std::invalid_argument("latent_free_energy: null latents");
    }

    std::vector<double> probability(n, 0.0);
    if (weights == nullptr) {
        const double uniform = 1.0 / static_cast<double>(n);
        std::fill(probability.begin(), probability.end(), uniform);
    } else {
        double mass = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            if (!std::isfinite(weights[i]) || weights[i] < 0.0) {
                throw std::invalid_argument("latent_free_energy: weights must be finite and non-negative");
            }
            probability[i] = weights[i];
            mass += weights[i];
        }
        if (!(mass > 0.0)) {
            throw std::invalid_argument("latent_free_energy: weights sum to zero");
        }
        for (double& p : probability) p /= mass;
    }

    if (energies != nullptr) {
        for (std::size_t i = 0; i < n; ++i) out.delta_h += probability[i] * energies[i];
    }

    const std::size_t rank_cap = std::min(dim, n > 0 ? n - 1 : 0);
    out.rank_max = rank_cap;
    out.reference_bits = (rank_cap > 0) ? std::log2(static_cast<double>(rank_cap)) : 0.0;
    if (rank_cap == 0 || n < 2) {
        out.penalty = 0.0;
        out.delta_g = out.delta_h;
        return out;
    }

    std::vector<double> mean(dim, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        const double* row = latents + i * dim;
        for (std::size_t d = 0; d < dim; ++d) mean[d] += probability[i] * row[d];
    }
    std::vector<double> covariance(dim * dim, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        const double* row = latents + i * dim;
        for (std::size_t a = 0; a < dim; ++a) {
            const double da = row[a] - mean[a];
            for (std::size_t b = 0; b < dim; ++b) {
                covariance[a * dim + b] += probability[i] * da * (row[b] - mean[b]);
            }
        }
    }

    const Spectrum spectrum = symmetric_eigen(covariance, dim);
    double trace = 0.0;
    double leading = 0.0;
    for (double lambda : spectrum.eigenvalues) {
        trace += lambda;
        if (lambda > leading) leading = lambda;
    }
    double second_moment = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double* row = latents + i * dim;
        double square = 0.0;
        for (std::size_t d = 0; d < dim; ++d) {
            const double centred = row[d] - mean[d];
            square += centred * centred;
        }
        second_moment += probability[i] * square;
    }
    // Identical inputs produce a covariance of roundoff, not a real spectrum.
    // Treat that as a point mass: H = 0 and the subgradient is 0.
    const bool numerical_point = !(trace > 1.0e-12 * (second_moment + 1.0));
    out.leading_eigenvalue_fraction = numerical_point || !(trace > 0.0) ? 1.0 : leading / trace;

    double entropy_nats = 0.0;
    if (!numerical_point && trace > 0.0) {
        for (double lambda : spectrum.eigenvalues) {
            if (!(lambda > 0.0)) continue;
            const double share = lambda / trace;
            entropy_nats -= share * std::log(share);
        }
    }
    out.entropy_bits = entropy_nats / kNaturalLog2;
    out.entropy_shift_bits = out.entropy_bits - out.reference_bits;
    out.delta_s = bits_shift_to_delta_s(out.entropy_shift_bits);
    out.t_delta_s = temperature_K * out.delta_s;
    out.penalty = -out.t_delta_s;
    out.delta_g = out.delta_h - out.t_delta_s;

    if (latent_gradient == nullptr || numerical_point || !(trace > 0.0)) return out;

    // ∂penalty/∂λ_j = T k_B (ln π_j + H_nats) / tr(Σ) for π_j > 0.
    // Zero eigenvalues are a kink with subgradient 0 along the spectrum
    // already present; transverse splitting is second order.
    const double prefactor = temperature_K * kBoltzmannKcalPerMolPerKelvin;
    std::vector<double> d_penalty_d_lambda(dim, 0.0);
    for (std::size_t j = 0; j < dim; ++j) {
        const double lambda = spectrum.eigenvalues[j];
        if (!(lambda > 0.0)) continue;
        const double share = lambda / trace;
        d_penalty_d_lambda[j] = prefactor * (std::log(share) + entropy_nats) / trace;
    }
    std::vector<double> metric(dim * dim, 0.0);
    for (std::size_t j = 0; j < dim; ++j) {
        const double coeff = d_penalty_d_lambda[j];
        if (coeff == 0.0) continue;
        for (std::size_t a = 0; a < dim; ++a) {
            const double va = spectrum.eigenvectors[a * dim + j];
            for (std::size_t b = 0; b < dim; ++b) {
                metric[a * dim + b] += coeff * va * spectrum.eigenvectors[b * dim + j];
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        const double* row = latents + i * dim;
        double* grad = latent_gradient + i * dim;
        for (std::size_t a = 0; a < dim; ++a) {
            double acc = 0.0;
            for (std::size_t b = 0; b < dim; ++b) {
                acc += metric[a * dim + b] * (row[b] - mean[b]);
            }
            // dΣ = p (dz δ^T + δ dz^T), so ∂penalty/∂z = 2 p G δ.
            grad[a] += 2.0 * probability[i] * acc;
        }
    }
    return out;
}

}  // namespace shannon::jepa
