// ledger.cpp — Boltzmann ensemble alignment and latent-collapse comparison
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/ledger.hpp"

#include "shannon/jepa/free_energy.hpp"
#include "shannon/jepa/model.hpp"
#include "shannon/handrail.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace shannon::jepa {

namespace {

constexpr double kPi = 3.14159265358979323846;

double dot(const double* a, const double* b, std::size_t n) {
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) sum += a[i] * b[i];
    return sum;
}

double squared_distance(const double* a, const double* b, std::size_t dim) {
    double sum = 0.0;
    for (std::size_t d = 0; d < dim; ++d) {
        const double delta = a[d] - b[d];
        sum += delta * delta;
    }
    return sum;
}

std::vector<double> average_ranks(const std::vector<double>& values) {
    const std::size_t n = values.size();
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (values[a] < values[b]) return true;
        if (values[b] < values[a]) return false;
        return a < b;
    });
    std::vector<double> ranks(n, 0.0);
    std::size_t i = 0;
    while (i < n) {
        std::size_t j = i;
        while (j + 1 < n && values[order[j + 1]] == values[order[i]]) ++j;
        const double average = 0.5 * (static_cast<double>(i + 1) + static_cast<double>(j + 1));
        for (std::size_t k = i; k <= j; ++k) ranks[order[k]] = average;
        i = j + 1;
    }
    return ranks;
}

double quantile_sorted(const std::vector<double>& sorted, double q) {
    if (sorted.empty()) return 0.0;
    if (sorted.size() == 1) return sorted.front();
    const double position = q * static_cast<double>(sorted.size() - 1);
    const auto lo = static_cast<std::size_t>(std::floor(position));
    const auto hi = static_cast<std::size_t>(std::ceil(position));
    const double fraction = position - static_cast<double>(lo);
    return sorted[lo] * (1.0 - fraction) + sorted[hi] * fraction;
}

std::vector<std::size_t> top_indices(const std::vector<double>& values, std::size_t k) {
    std::vector<std::size_t> order(values.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (values[a] > values[b]) return true;
        if (values[b] > values[a]) return false;
        return a < b;
    });
    if (k > order.size()) k = order.size();
    order.resize(k);
    return order;
}

bool cholesky_factor(std::vector<double>& matrix, std::size_t dim) {
    for (std::size_t i = 0; i < dim; ++i) {
        for (std::size_t j = 0; j <= i; ++j) {
            double sum = matrix[i * dim + j];
            for (std::size_t k = 0; k < j; ++k) {
                sum -= matrix[i * dim + k] * matrix[j * dim + k];
            }
            if (i == j) {
                if (!(sum > 0.0) || !std::isfinite(sum)) return false;
                matrix[i * dim + i] = std::sqrt(sum);
            } else {
                matrix[i * dim + j] = sum / matrix[j * dim + j];
            }
        }
        for (std::size_t j = i + 1; j < dim; ++j) matrix[i * dim + j] = 0.0;
    }
    return true;
}

bool solve_cholesky(const std::vector<double>& lower, const double* rhs, std::size_t dim, double* solution) {
    std::vector<double> y(dim, 0.0);
    for (std::size_t i = 0; i < dim; ++i) {
        double sum = rhs[i];
        for (std::size_t k = 0; k < i; ++k) sum -= lower[i * dim + k] * y[k];
        const double diag = lower[i * dim + i];
        if (!(diag > 0.0)) return false;
        y[i] = sum / diag;
    }
    for (std::size_t i = dim; i-- > 0;) {
        double sum = y[i];
        for (std::size_t k = i + 1; k < dim; ++k) sum -= lower[k * dim + i] * solution[k];
        const double diag = lower[i * dim + i];
        if (!(diag > 0.0)) return false;
        solution[i] = sum / diag;
    }
    return true;
}

double finish_mean(double sum, std::size_t count) {
    return count == 0 ? 0.0 : sum / static_cast<double>(count);
}

}  // namespace

double pearson_correlation(const std::vector<double>& left, const std::vector<double>& right) {
    if (left.size() != right.size() || left.size() < 2) return 0.0;
    const double inv = 1.0 / static_cast<double>(left.size());
    double mean_left = 0.0;
    double mean_right = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        mean_left += left[i];
        mean_right += right[i];
    }
    mean_left *= inv;
    mean_right *= inv;
    double cov = 0.0;
    double var_left = 0.0;
    double var_right = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const double dl = left[i] - mean_left;
        const double dr = right[i] - mean_right;
        cov += dl * dr;
        var_left += dl * dl;
        var_right += dr * dr;
    }
    if (!(var_left > 0.0) || !(var_right > 0.0)) return 0.0;
    return cov / std::sqrt(var_left * var_right);
}

double spearman_correlation(const std::vector<double>& left, const std::vector<double>& right) {
    if (left.size() != right.size()) {
        throw std::invalid_argument("spearman_correlation: size mismatch");
    }
    return pearson_correlation(average_ranks(left), average_ranks(right));
}

double kendall_tau_b(const std::vector<double>& left, const std::vector<double>& right) {
    if (left.size() != right.size()) {
        throw std::invalid_argument("kendall_tau_b: size mismatch");
    }
    const std::size_t n = left.size();
    if (n < 2) return 0.0;
    double concordant = 0.0;
    double discordant = 0.0;
    double tie_left = 0.0;
    double tie_right = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            const double dx = left[i] - left[j];
            const double dy = right[i] - right[j];
            if (dx == 0.0) tie_left += 1.0;
            if (dy == 0.0) tie_right += 1.0;
            if (dx != 0.0 && dy != 0.0) {
                if (dx * dy > 0.0) concordant += 1.0;
                else discordant += 1.0;
            }
        }
    }
    const double pairs = static_cast<double>(n) * static_cast<double>(n - 1) / 2.0;
    const double denom_left = pairs - tie_left;
    const double denom_right = pairs - tie_right;
    if (!(denom_left > 0.0) || !(denom_right > 0.0)) return 0.0;
    return (concordant - discordant) / std::sqrt(denom_left * denom_right);
}

double participation_ratio(const std::vector<double>& probability) {
    double mass = 0.0;
    double sum_sq = 0.0;
    for (double p : probability) {
        if (p > 0.0) {
            mass += p;
            sum_sq += p * p;
        }
    }
    if (!(mass > 0.0)) return 0.0;
    sum_sq /= mass * mass;
    if (!(sum_sq > 0.0)) return 0.0;
    return 1.0 / sum_sq;
}

double shannon_entropy_bits(const std::vector<double>& probability) {
    double mass = 0.0;
    for (double p : probability) {
        if (p > 0.0) mass += p;
    }
    if (!(mass > 0.0)) return 0.0;
    double entropy = 0.0;
    for (double p : probability) {
        if (!(p > 0.0)) continue;
        const double unit = p / mass;
        entropy -= unit * std::log2(unit);
    }
    return entropy;
}

double kl_divergence_bits(const std::vector<double>& q, const std::vector<double>& p) {
    if (q.size() != p.size()) {
        throw std::invalid_argument("kl_divergence_bits: size mismatch");
    }
    double q_mass = 0.0;
    double p_mass = 0.0;
    for (std::size_t i = 0; i < q.size(); ++i) {
        if (q[i] > 0.0) q_mass += q[i];
        if (p[i] > 0.0) p_mass += p[i];
    }
    if (!(q_mass > 0.0) || !(p_mass > 0.0)) return 0.0;
    double divergence = 0.0;
    for (std::size_t i = 0; i < q.size(); ++i) {
        if (!(q[i] > 0.0)) continue;
        const double q_unit = q[i] / q_mass;
        if (!(p[i] > 0.0)) return std::numeric_limits<double>::infinity();
        const double p_unit = p[i] / p_mass;
        divergence += q_unit * std::log2(q_unit / p_unit);
    }
    return divergence;
}

double js_divergence_bits(const std::vector<double>& p, const std::vector<double>& q) {
    if (p.size() != q.size()) {
        throw std::invalid_argument("js_divergence_bits: size mismatch");
    }
    std::vector<double> mixture(p.size(), 0.0);
    for (std::size_t i = 0; i < p.size(); ++i) mixture[i] = 0.5 * (p[i] + q[i]);
    const double left = kl_divergence_bits(p, mixture);
    const double right = kl_divergence_bits(q, mixture);
    if (!std::isfinite(left) || !std::isfinite(right)) {
        return std::numeric_limits<double>::infinity();
    }
    return 0.5 * left + 0.5 * right;
}

double mahalanobis_distance(
    const double* covariance,
    const double* delta,
    std::size_t dim,
    double ridge) {
    if (dim == 0) return 0.0;
    if (covariance == nullptr || delta == nullptr) {
        throw std::invalid_argument("mahalanobis_distance: null tensor");
    }
    if (!(ridge >= 0.0) || !std::isfinite(ridge)) {
        throw std::invalid_argument("mahalanobis_distance: ridge must be finite and non-negative");
    }
    auto factor_from = [&](double extra) {
        std::vector<double> factor(dim * dim, 0.0);
        for (std::size_t i = 0; i < dim; ++i) {
            for (std::size_t j = 0; j < dim; ++j) factor[i * dim + j] = covariance[i * dim + j];
            factor[i * dim + i] += ridge + extra;
        }
        return factor;
    };
    std::vector<double> factor = factor_from(0.0);
    if (!cholesky_factor(factor, dim)) {
        factor = factor_from(1.0e-6);
        if (!cholesky_factor(factor, dim)) return std::numeric_limits<double>::infinity();
    }
    std::vector<double> solved(dim, 0.0);
    if (!solve_cholesky(factor, delta, dim, solved.data())) {
        return std::numeric_limits<double>::infinity();
    }
    const double form = dot(delta, solved.data(), dim);
    if (!(form > 0.0)) return 0.0;
    return std::sqrt(form);
}

QuarantineResult quarantine_dead_modes(
    const std::vector<DeadModeInput>& modes,
    std::size_t complex_index,
    shannon::HandrailEngine* handrail) {
    QuarantineResult out;
    out.live_weights.assign(modes.size(), 0.0);
    std::vector<char> dead(modes.size(), 0);
    for (std::size_t i = 0; i < modes.size(); ++i) {
        const DeadModeInput& mode = modes[i];
        if (!std::isfinite(mode.boltzmann_weight) || mode.boltzmann_weight < 0.0) {
            throw std::invalid_argument("quarantine_dead_modes: weight must be finite and non-negative");
        }
        out.original_mass += mode.boltzmann_weight;
        const double contribution = (mode.boltzmann_weight > 0.0)
            ? -mode.boltzmann_weight * std::log2(mode.boltzmann_weight)
            : 0.0;
        DeadModeReason reason = DeadModeReason::Collapsed;
        bool is_dead = false;
        if (mode.collapsed) {
            is_dead = true;
            reason = DeadModeReason::Collapsed;
        } else if (!(mode.boltzmann_weight > kDeadWeightFloor)) {
            is_dead = true;
            reason = DeadModeReason::NearZeroWeight;
        } else if (mode.boltzmann_weight <= 0.5 &&
                   contribution < kDeadEntropyContributionFloor) {
            is_dead = true;
            reason = DeadModeReason::EntropyContributionBelowFloor;
        }
        if (!is_dead) {
            out.live_mass_before_renormalization += mode.boltzmann_weight;
            continue;
        }
        dead[i] = 1;
        DeadModeRecord record;
        record.complex_index = complex_index;
        record.pose_index = mode.pose_index;
        record.last_known_weight = mode.boltzmann_weight;
        record.entropy_contribution_bits = (mode.entropy_contribution_bits > 0.0)
            ? mode.entropy_contribution_bits
            : contribution;
        record.collapse_z_score = mode.collapse_z_score;
        record.reason = reason;
        out.quarantined_mass += mode.boltzmann_weight;
        out.dead_modes.push_back(record);
        if (handrail != nullptr) {
            shannon::DeadModeNotice notice;
            notice.complex_index = complex_index;
            notice.pose_index = mode.pose_index;
            notice.last_known_weight = record.last_known_weight;
            notice.entropy_contribution_bits = record.entropy_contribution_bits;
            notice.collapse_z_score = record.collapse_z_score;
            notice.reason = dead_mode_reason_name(reason);
            handrail->note_dead_mode(notice);
        }
    }
    out.every_mode_dead = !modes.empty() && out.dead_modes.size() == modes.size();
    if (!(out.live_mass_before_renormalization > 0.0)) return out;
    for (std::size_t i = 0; i < modes.size(); ++i) {
        if (dead[i]) continue;
        out.live_weights[i] = modes[i].boltzmann_weight / out.live_mass_before_renormalization;
    }
    return out;
}

ComplexLedger analyze_pose_population(
    const double* predicted,
    const double* pose_latents,
    std::size_t n_poses,
    std::size_t dim,
    const std::vector<PoseLedgerEntry>& ledger,
    std::size_t complex_index,
    double temperature_K) {
    if (ledger.size() != n_poses) {
        throw std::invalid_argument("analyze_pose_population: ledger size does not match the population");
    }
    if (n_poses == 0) return {};
    if (dim == 0 || predicted == nullptr || pose_latents == nullptr) {
        throw std::invalid_argument("analyze_pose_population: empty latent");
    }

    std::vector<DeadModeInput> mode_inputs(n_poses);
    for (std::size_t i = 0; i < n_poses; ++i) {
        mode_inputs[i].pose_index = ledger[i].pose_index;
        mode_inputs[i].boltzmann_weight = ledger[i].boltzmann_weight;
        mode_inputs[i].entropy_contribution_bits = ledger[i].entropy_contribution_bits;
        mode_inputs[i].collapse_z_score = 0.0;
        mode_inputs[i].collapsed = false;
    }
    const QuarantineResult quarantine = quarantine_dead_modes(mode_inputs, complex_index, nullptr);
    if (!(quarantine.original_mass > 0.0)) {
        throw std::runtime_error("analyze_pose_population: Boltzmann weights are empty");
    }
    const std::vector<double>& weight = quarantine.live_weights;

    std::vector<double> boltzmann_centroid(dim, 0.0);
    std::vector<double> uniform_centroid(dim, 0.0);
    std::size_t n_live = 0;
    for (double live : weight) {
        if (live > 0.0) ++n_live;
    }
    const double inv_n = (n_live > 0) ? 1.0 / static_cast<double>(n_live) : 0.0;
    for (std::size_t i = 0; i < n_poses; ++i) {
        if (!(weight[i] > 0.0)) continue;
        const double* latent = pose_latents + i * dim;
        for (std::size_t d = 0; d < dim; ++d) {
            boltzmann_centroid[d] += weight[i] * latent[d];
            uniform_centroid[d] += inv_n * latent[d];
        }
    }

    std::size_t mode = 0;
    for (std::size_t i = 1; i < n_poses; ++i) {
        if (ledger[i].thermodynamic_rank < ledger[mode].thermodynamic_rank) mode = i;
    }

    ComplexLedger out;
    out.quarantine = quarantine.dead_modes;
    out.quarantined_mass = quarantine.quarantined_mass;
    out.live_mass_before_renormalization = quarantine.live_mass_before_renormalization;
    out.alignment.distance_to_boltzmann_centroid =
        std::sqrt(squared_distance(predicted, boltzmann_centroid.data(), dim));
    out.alignment.distance_to_uniform_centroid =
        std::sqrt(squared_distance(predicted, uniform_centroid.data(), dim));
    out.alignment.distance_to_mode =
        std::sqrt(squared_distance(predicted, pose_latents + mode * dim, dim));
    out.alignment.centroid_preference =
        out.alignment.distance_to_uniform_centroid - out.alignment.distance_to_boltzmann_centroid;

    std::vector<double> covariance(dim * dim, 0.0);
    double second_moment = 0.0;
    for (std::size_t i = 0; i < n_poses; ++i) {
        const double* latent = pose_latents + i * dim;
        second_moment += weight[i] * squared_distance(latent, boltzmann_centroid.data(), dim);
        for (std::size_t r = 0; r < dim; ++r) {
            const double dr = latent[r] - boltzmann_centroid[r];
            for (std::size_t c = 0; c < dim; ++c) {
                covariance[r * dim + c] += weight[i] * dr * (latent[c] - boltzmann_centroid[c]);
            }
        }
    }
    std::vector<double> residual(dim, 0.0);
    for (std::size_t d = 0; d < dim; ++d) residual[d] = predicted[d] - boltzmann_centroid[d];
    out.alignment.mahalanobis_to_boltzmann =
        mahalanobis_distance(covariance.data(), residual.data(), dim, kLedgerCovarianceRidge);

    if (!(second_moment > 1.0e-12)) second_moment = 1.0;
    std::vector<double> error(n_poses, 0.0);
    std::vector<double> proximity(n_poses, 0.0);
    std::vector<double> logits(n_poses, 0.0);
    std::vector<double> log_kernel(n_poses, 0.0);
    double max_log_kernel = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < n_poses; ++i) {
        const double* latent = pose_latents + i * dim;
        const double sq = squared_distance(predicted, latent, dim);
        error[i] = std::sqrt(sq);
        proximity[i] = 1.0 / (1.0 + error[i]);
        logits[i] = -error[i];
        log_kernel[i] = -sq / (2.0 * second_moment);
        if (log_kernel[i] > max_log_kernel) max_log_kernel = log_kernel[i];
    }
    double kernel_sum_b = 0.0;
    double kernel_sum_u = 0.0;
    for (std::size_t i = 0; i < n_poses; ++i) {
        const double shifted = std::exp(log_kernel[i] - max_log_kernel);
        kernel_sum_b += weight[i] * shifted;
        if (weight[i] > 0.0) kernel_sum_u += inv_n * shifted;
    }
    const double log_mass_b = max_log_kernel + std::log(std::max(kernel_sum_b, std::numeric_limits<double>::min()));
    const double log_mass_u = max_log_kernel + std::log(std::max(kernel_sum_u, std::numeric_limits<double>::min()));
    out.alignment.log_boltzmann_kernel_mass = log_mass_b;
    out.alignment.log_uniform_kernel_mass = log_mass_u;
    out.alignment.boltzmann_kernel_mass = std::exp(log_mass_b);
    out.alignment.uniform_kernel_mass = std::exp(log_mass_u);
    out.alignment.kernel_mass_ratio = (kernel_sum_u > 0.0) ? kernel_sum_b / kernel_sum_u : 0.0;
    out.alignment.log_boltzmann_density =
        log_mass_b - 0.5 * static_cast<double>(dim) * std::log(2.0 * kPi * second_moment);

    double max_logit = logits[0];
    for (double logit : logits) {
        if (logit > max_logit) max_logit = logit;
    }
    double partition = 0.0;
    for (double logit : logits) partition += std::exp(logit - max_logit);
    std::vector<double> proximity_probability(n_poses, 0.0);
    double live_proximity_mass = 0.0;
    for (std::size_t i = 0; i < n_poses; ++i) {
        if (!(weight[i] > 0.0)) continue;
        proximity_probability[i] = std::exp(logits[i] - max_logit) / partition;
        live_proximity_mass += proximity_probability[i];
    }
    if (live_proximity_mass > 0.0) {
        for (double& probability : proximity_probability) probability /= live_proximity_mass;
    }

    out.collapse.spearman = spearman_correlation(weight, proximity);
    out.collapse.kendall = kendall_tau_b(weight, proximity);
    out.collapse.rank_correlation_defined =
        pearson_correlation(average_ranks(weight), average_ranks(weight)) > 0.0 &&
        pearson_correlation(average_ranks(proximity), average_ranks(proximity)) > 0.0;
    if (!out.collapse.rank_correlation_defined) {
        out.collapse.spearman = 0.0;
        out.collapse.kendall = 0.0;
    }
    const std::size_t top_k = ledger_top_k(n_poses);
    out.collapse.top_k = top_k;
    const std::vector<std::size_t> weight_top = top_indices(weight, top_k);
    const std::vector<std::size_t> proximity_top = top_indices(proximity, top_k);
    std::size_t overlap = 0;
    for (std::size_t index : weight_top) {
        if (std::find(proximity_top.begin(), proximity_top.end(), index) != proximity_top.end()) {
            ++overlap;
        }
    }
    out.collapse.top_k_recall =
        top_k == 0 ? 0.0 : static_cast<double>(overlap) / static_cast<double>(top_k);
    out.collapse.participation_ratio_boltzmann = participation_ratio(weight);
    out.collapse.participation_ratio_proximity = participation_ratio(proximity_probability);
    out.collapse.entropy_boltzmann_bits = shannon_entropy_bits(weight);
    out.collapse.entropy_proximity_bits = shannon_entropy_bits(proximity_probability);
    out.collapse.entropy_gap_bits =
        out.collapse.entropy_boltzmann_bits - out.collapse.entropy_proximity_bits;
    out.collapse.kl_proximity_from_boltzmann = kl_divergence_bits(proximity_probability, weight);
    out.collapse.kl_boltzmann_from_proximity = kl_divergence_bits(weight, proximity_probability);
    out.collapse.js_divergence_bits = js_divergence_bits(weight, proximity_probability);

    std::vector<double> sorted_error = error;
    std::sort(sorted_error.begin(), sorted_error.end());
    const double high_error = quantile_sorted(sorted_error, 0.75);
    const double low_error = quantile_sorted(sorted_error, 0.25);
    const double uniform = inv_n;
    const bool separate_tails = n_poses >= 2 && top_k < n_poses;
    out.poses.reserve(n_poses);
    for (std::size_t i = 0; i < n_poses; ++i) {
        PoseDiagnostic row;
        row.complex_index = complex_index;
        row.pose_index = ledger[i].pose_index;
        row.energy = ledger[i].energy;
        row.entropy_contribution_bits = ledger[i].entropy_contribution_bits;
        row.boltzmann_weight = ledger[i].boltzmann_weight;
        row.live_weight = weight[i];
        row.thermodynamic_rank = ledger[i].thermodynamic_rank;
        row.latent_error = error[i];
        row.proximity = proximity[i];
        const bool high_weight = separate_tails &&
            (row.thermodynamic_rank <= top_k || row.boltzmann_weight >= kLedgerHighWeightMultiple * uniform);
        const bool low_weight = separate_tails &&
            (row.thermodynamic_rank > n_poses - top_k ||
             row.boltzmann_weight <= kLedgerLowWeightMultiple * uniform);
        row.high_weight_high_error = high_weight && row.latent_error >= high_error;
        row.low_weight_low_error = low_weight && row.latent_error <= low_error;
        if (row.high_weight_high_error) ++out.n_high_weight_high_error;
        if (row.low_weight_low_error) ++out.n_low_weight_low_error;
        out.poses.push_back(row);
    }
    std::vector<double> energies(n_poses, 0.0);
    for (std::size_t i = 0; i < n_poses; ++i) energies[i] = ledger[i].energy;
    // Audit only: latent_gradient is null, so this does not write into training.
    out.latent_free_energy = latent_free_energy(
        pose_latents, weight.data(), n_poses, dim, temperature_K, energies.data(), nullptr);
    return out;
}

PopulationLedger summarize_ledgers(const std::vector<ComplexLedger>& complexes) {
    PopulationLedger summary;
    summary.n_complexes = complexes.size();
    double distance_b = 0, distance_u = 0, distance_m = 0, preference = 0, maha = 0;
    double log_mass_b = 0, log_mass_u = 0, ratio = 0, log_density = 0;
    double spearman = 0, kendall = 0, recall = 0;
    double pr_b = 0, pr_q = 0, h_b = 0, h_q = 0, gap = 0, kl_qp = 0, kl_pq = 0, js = 0;
    double fe_entropy = 0, fe_reference = 0, fe_shift = 0, fe_ds = 0, fe_tds = 0;
    double fe_dh = 0, fe_dg = 0, fe_penalty = 0, fe_leading = 0;
    std::size_t n_align = 0, n_maha = 0, n_mass = 0, n_ratio = 0, n_log = 0;
    std::size_t n_spearman = 0, n_recall = 0, n_div = 0, n_floor = 0;
    for (const ComplexLedger& complex : complexes) {
        summary.n_poses += complex.poses.size();
        summary.n_high_weight_high_error += complex.n_high_weight_high_error;
        summary.n_low_weight_low_error += complex.n_low_weight_low_error;
        summary.quarantined_mass += complex.quarantined_mass;
        summary.quarantine.insert(
            summary.quarantine.end(), complex.quarantine.begin(), complex.quarantine.end());
        if (summary.top_k == 0) summary.top_k = complex.collapse.top_k;
        if (std::isfinite(complex.alignment.distance_to_boltzmann_centroid)) {
            distance_b += complex.alignment.distance_to_boltzmann_centroid;
            distance_u += complex.alignment.distance_to_uniform_centroid;
            distance_m += complex.alignment.distance_to_mode;
            preference += complex.alignment.centroid_preference;
            ++n_align;
        }
        if (std::isfinite(complex.alignment.mahalanobis_to_boltzmann)) {
            maha += complex.alignment.mahalanobis_to_boltzmann;
            ++n_maha;
        }
        if (std::isfinite(complex.alignment.log_boltzmann_kernel_mass) &&
            std::isfinite(complex.alignment.log_uniform_kernel_mass)) {
            log_mass_b += complex.alignment.log_boltzmann_kernel_mass;
            log_mass_u += complex.alignment.log_uniform_kernel_mass;
            ++n_mass;
        }
        if (std::isfinite(complex.alignment.kernel_mass_ratio)) {
            ratio += complex.alignment.kernel_mass_ratio;
            ++n_ratio;
        }
        if (std::isfinite(complex.alignment.log_boltzmann_density)) {
            log_density += complex.alignment.log_boltzmann_density;
            ++n_log;
        }
        if (complex.collapse.rank_correlation_defined) {
            spearman += complex.collapse.spearman;
            kendall += complex.collapse.kendall;
            ++n_spearman;
        }
        if (std::isfinite(complex.collapse.top_k_recall)) {
            recall += complex.collapse.top_k_recall;
            ++n_recall;
        }
        if (std::isfinite(complex.collapse.js_divergence_bits)) {
            pr_b += complex.collapse.participation_ratio_boltzmann;
            pr_q += complex.collapse.participation_ratio_proximity;
            h_b += complex.collapse.entropy_boltzmann_bits;
            h_q += complex.collapse.entropy_proximity_bits;
            gap += complex.collapse.entropy_gap_bits;
            kl_qp += complex.collapse.kl_proximity_from_boltzmann;
            kl_pq += complex.collapse.kl_boltzmann_from_proximity;
            js += complex.collapse.js_divergence_bits;
            ++n_div;
        }
        if (std::isfinite(complex.latent_free_energy.penalty)) {
            fe_entropy += complex.latent_free_energy.entropy_bits;
            fe_reference += complex.latent_free_energy.reference_bits;
            fe_shift += complex.latent_free_energy.entropy_shift_bits;
            fe_ds += complex.latent_free_energy.delta_s;
            fe_tds += complex.latent_free_energy.t_delta_s;
            fe_dh += complex.latent_free_energy.delta_h;
            fe_dg += complex.latent_free_energy.delta_g;
            fe_penalty += complex.latent_free_energy.penalty;
            fe_leading += complex.latent_free_energy.leading_eigenvalue_fraction;
            ++n_floor;
        }
        summary.poses.insert(summary.poses.end(), complex.poses.begin(), complex.poses.end());
    }
    summary.n_spearman_defined = n_spearman;
    summary.alignment.distance_to_boltzmann_centroid = finish_mean(distance_b, n_align);
    summary.alignment.distance_to_uniform_centroid = finish_mean(distance_u, n_align);
    summary.alignment.distance_to_mode = finish_mean(distance_m, n_align);
    summary.alignment.centroid_preference = finish_mean(preference, n_align);
    summary.alignment.mahalanobis_to_boltzmann = finish_mean(maha, n_maha);
    if (n_mass == 0) {
        summary.alignment.log_boltzmann_kernel_mass = 0.0;
        summary.alignment.log_uniform_kernel_mass = 0.0;
        summary.alignment.boltzmann_kernel_mass = 0.0;
        summary.alignment.uniform_kernel_mass = 0.0;
    } else {
        summary.alignment.log_boltzmann_kernel_mass = finish_mean(log_mass_b, n_mass);
        summary.alignment.log_uniform_kernel_mass = finish_mean(log_mass_u, n_mass);
        summary.alignment.boltzmann_kernel_mass = std::exp(summary.alignment.log_boltzmann_kernel_mass);
        summary.alignment.uniform_kernel_mass = std::exp(summary.alignment.log_uniform_kernel_mass);
    }
    summary.alignment.kernel_mass_ratio = finish_mean(ratio, n_ratio);
    summary.alignment.log_boltzmann_density = finish_mean(log_density, n_log);
    summary.collapse.spearman = finish_mean(spearman, n_spearman);
    summary.collapse.kendall = finish_mean(kendall, n_spearman);
    summary.collapse.rank_correlation_defined = n_spearman > 0;
    summary.collapse.top_k_recall = finish_mean(recall, n_recall);
    summary.collapse.top_k = summary.top_k;
    summary.collapse.participation_ratio_boltzmann = finish_mean(pr_b, n_div);
    summary.collapse.participation_ratio_proximity = finish_mean(pr_q, n_div);
    summary.collapse.entropy_boltzmann_bits = finish_mean(h_b, n_div);
    summary.collapse.entropy_proximity_bits = finish_mean(h_q, n_div);
    summary.collapse.entropy_gap_bits = finish_mean(gap, n_div);
    summary.collapse.kl_proximity_from_boltzmann = finish_mean(kl_qp, n_div);
    summary.collapse.kl_boltzmann_from_proximity = finish_mean(kl_pq, n_div);
    summary.collapse.js_divergence_bits = finish_mean(js, n_div);
    summary.latent_free_energy.entropy_bits = finish_mean(fe_entropy, n_floor);
    summary.latent_free_energy.reference_bits = finish_mean(fe_reference, n_floor);
    summary.latent_free_energy.entropy_shift_bits = finish_mean(fe_shift, n_floor);
    summary.latent_free_energy.delta_s = finish_mean(fe_ds, n_floor);
    summary.latent_free_energy.t_delta_s = finish_mean(fe_tds, n_floor);
    summary.latent_free_energy.delta_h = finish_mean(fe_dh, n_floor);
    summary.latent_free_energy.delta_g = finish_mean(fe_dg, n_floor);
    summary.latent_free_energy.penalty = finish_mean(fe_penalty, n_floor);
    summary.latent_free_energy.leading_eigenvalue_fraction = finish_mean(fe_leading, n_floor);
    summary.latent_free_energy.rank_max = complexes.empty() ? 0 : complexes.front().latent_free_energy.rank_max;
    return summary;
}

PopulationLedger ledger_from_model(
    const ShannonJepa& model,
    const std::vector<ComplexSample>& samples,
    const std::vector<ThermoQuantities>& thermo,
    const std::vector<CollapseSnapshot>& collapse,
    EntropyCollapseMode mode,
    double temperature_K) {
    if (samples.size() != thermo.size() || samples.size() != collapse.size()) {
        throw std::invalid_argument("ledger_from_model: population sizes differ");
    }
    std::vector<ComplexLedger> complexes;
    complexes.reserve(samples.size());
    for (std::size_t c = 0; c < samples.size(); ++c) {
        const std::size_t n_poses = samples[c].poses.size();
        std::vector<double> context(kFeatureDim, 0.0);
        std::vector<double> condition(kConditionDim, 0.0);
        encode_view(samples[c], thermo[c], collapse[c], mode, temperature_K, false, context.data());
        condition[0] = context[kIdxTemperature];
        condition[1] = context[kIdxEntropySwitch];
        std::vector<double> predicted(kLatentDim, 0.0);
        model.predict_latents(context.data(), condition.data(), 1, predicted.data());

        std::vector<double> pose_features(n_poses * kFeatureDim, 0.0);
        for (std::size_t p = 0; p < n_poses; ++p) {
            encode_pose_view(
                samples[c],
                thermo[c],
                collapse[c],
                mode,
                temperature_K,
                p,
                pose_features.data() + p * kFeatureDim);
        }
        std::vector<double> pose_latents(n_poses * kLatentDim, 0.0);
        if (n_poses > 0) {
            model.encode_target_latents(pose_features.data(), n_poses, pose_latents.data());
        }
        complexes.push_back(analyze_pose_population(
            predicted.data(),
            pose_latents.data(),
            n_poses,
            kLatentDim,
            thermo[c].ledger,
            c,
            temperature_K));
    }
    return summarize_ledgers(complexes);
}

}  // namespace shannon::jepa
