// ledger.hpp — A posteriori thermodynamic ledger vs JEPA latent prediction
//
// Each pose already has a ground-truth ledger row: CF energy, Boltzmann
// weight, entropy contribution −p log2(p), and thermodynamic rank. After
// training, the predictor's embedding is compared with the cloud of
// per-pose target latents. All statistical-mechanics arithmetic is double.
//
// The next-token baseline is the latent of thermodynamic rank 1 (the CF
// mode). The uniform baseline is the unweighted centroid of the same cloud.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/free_energy.hpp"
#include "shannon/jepa/thermo.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace shannon {
class HandrailEngine;
}

namespace shannon::jepa {

class ShannonJepa;

inline constexpr double kLedgerCovarianceRidge = 1.0e-8;
inline constexpr double kLedgerHighWeightMultiple = 2.0;
inline constexpr double kLedgerLowWeightMultiple = 0.5;
// A mode at or below this Boltzmann weight is dead. Exact zero is included.
inline constexpr double kDeadWeightFloor = 1.0e-15;
// −p log2(p) below this is a dead-mode criterion only when p ≤ 1/2, so the
// CF-dominant mode (p → 1, contribution → 0) is not quarantined.
inline constexpr double kDeadEntropyContributionFloor = 1.0e-12;

enum class DeadModeReason : uint8_t {
    Collapsed = 1,
    NearZeroWeight = 2,
    EntropyContributionBelowFloor = 3,
};

[[nodiscard]] inline const char* dead_mode_reason_name(DeadModeReason reason) noexcept {
    switch (reason) {
    case DeadModeReason::Collapsed: return "collapsed";
    case DeadModeReason::NearZeroWeight: return "near_zero_weight";
    case DeadModeReason::EntropyContributionBelowFloor: return "entropy_contribution_below_floor";
    }
    return "unknown";
}

struct DeadModeInput {
    std::size_t pose_index = 0;
    double boltzmann_weight = 0.0;
    double entropy_contribution_bits = 0.0;
    double collapse_z_score = 0.0;
    bool collapsed = false;
};

struct DeadModeRecord {
    std::size_t complex_index = 0;
    std::size_t pose_index = 0;
    double last_known_weight = 0.0;
    double entropy_contribution_bits = 0.0;
    double collapse_z_score = 0.0;
    DeadModeReason reason = DeadModeReason::Collapsed;
};

struct QuarantineResult {
    std::vector<double> live_weights;
    std::vector<DeadModeRecord> dead_modes;
    double quarantined_mass = 0.0;
    double live_mass_before_renormalization = 0.0;
    double original_mass = 0.0;
    bool every_mode_dead = false;
};

[[nodiscard]] inline std::size_t ledger_top_k(std::size_t n) noexcept {
    if (n == 0) return 0;
    std::size_t k = n / 10;
    if (k < 1) k = 1;
    if (k > n) k = n;
    return k;
}

struct EnsembleAlignment {
    double distance_to_boltzmann_centroid = 0.0;
    double distance_to_uniform_centroid = 0.0;
    double distance_to_mode = 0.0;
    double centroid_preference = 0.0;
    double mahalanobis_to_boltzmann = 0.0;
    double boltzmann_kernel_mass = 0.0;
    double uniform_kernel_mass = 0.0;
    double kernel_mass_ratio = 0.0;
    double log_boltzmann_kernel_mass = 0.0;
    double log_uniform_kernel_mass = 0.0;
    double log_boltzmann_density = 0.0;
};

struct CollapseAlignment {
    double spearman = 0.0;
    double kendall = 0.0;
    double top_k_recall = 0.0;
    std::size_t top_k = 0;
    double participation_ratio_boltzmann = 0.0;
    double participation_ratio_proximity = 0.0;
    double entropy_boltzmann_bits = 0.0;
    double entropy_proximity_bits = 0.0;
    double entropy_gap_bits = 0.0;
    double kl_proximity_from_boltzmann = 0.0;
    double kl_boltzmann_from_proximity = 0.0;
    double js_divergence_bits = 0.0;
    bool rank_correlation_defined = false;
};

struct PoseDiagnostic {
    std::size_t complex_index = 0;
    std::size_t pose_index = 0;
    double energy = 0.0;
    double entropy_contribution_bits = 0.0;
    double boltzmann_weight = 0.0;      // last-known weight, before quarantine
    double live_weight = 0.0;           // 0 when the mode is quarantined
    std::size_t thermodynamic_rank = 0;
    double latent_error = 0.0;
    double proximity = 0.0;
    bool high_weight_high_error = false;
    bool low_weight_low_error = false;
};

struct ComplexLedger {
    EnsembleAlignment alignment{};
    CollapseAlignment collapse{};
    std::size_t n_high_weight_high_error = 0;
    std::size_t n_low_weight_low_error = 0;
    // Read-only spectral free energy of this pose cloud. Not back-propagated.
    LatentFreeEnergy latent_free_energy{};
    std::vector<DeadModeRecord> quarantine;
    double quarantined_mass = 0.0;
    double live_mass_before_renormalization = 0.0;
    std::vector<PoseDiagnostic> poses;
};

struct PopulationLedger {
    EnsembleAlignment alignment{};
    CollapseAlignment collapse{};
    LatentFreeEnergy latent_free_energy{};
    std::size_t n_complexes = 0;
    std::size_t n_poses = 0;
    std::size_t n_spearman_defined = 0;
    std::size_t n_high_weight_high_error = 0;
    std::size_t n_low_weight_low_error = 0;
    std::size_t top_k = 0;
    std::vector<DeadModeRecord> quarantine;
    double quarantined_mass = 0.0;
    std::vector<PoseDiagnostic> poses;
};

// Remove dead modes from the live ensemble. Their mass is recorded and is
// not folded back into the survivors. live_weights is 0 on a dead mode and
// sums to 1 over the certified-alive modes when any mass remains.
[[nodiscard]] QuarantineResult quarantine_dead_modes(
    const std::vector<DeadModeInput>& modes,
    std::size_t complex_index,
    shannon::HandrailEngine* handrail = nullptr);

[[nodiscard]] double pearson_correlation(const std::vector<double>& left, const std::vector<double>& right);

[[nodiscard]] double spearman_correlation(const std::vector<double>& left, const std::vector<double>& right);

[[nodiscard]] double kendall_tau_b(const std::vector<double>& left, const std::vector<double>& right);

[[nodiscard]] double participation_ratio(const std::vector<double>& probability);

[[nodiscard]] double shannon_entropy_bits(const std::vector<double>& probability);

[[nodiscard]] double kl_divergence_bits(const std::vector<double>& q, const std::vector<double>& p);

[[nodiscard]] double js_divergence_bits(const std::vector<double>& p, const std::vector<double>& q);

// Squared Mahalanobis form delta^T (cov + ridge I)^{-1} delta, then square root.
// cov is row-major dim × dim and must be symmetric.
[[nodiscard]] double mahalanobis_distance(
    const double* covariance,
    const double* delta,
    std::size_t dim,
    double ridge = kLedgerCovarianceRidge);

[[nodiscard]] ComplexLedger analyze_pose_population(
    const double* predicted,
    const double* pose_latents,
    std::size_t n_poses,
    std::size_t dim,
    const std::vector<PoseLedgerEntry>& ledger,
    std::size_t complex_index,
    double temperature_K = 298.0);

[[nodiscard]] PopulationLedger summarize_ledgers(const std::vector<ComplexLedger>& complexes);

[[nodiscard]] PopulationLedger ledger_from_model(
    const ShannonJepa& model,
    const std::vector<ComplexSample>& samples,
    const std::vector<ThermoQuantities>& thermo,
    const std::vector<CollapseSnapshot>& collapse,
    EntropyCollapseMode mode,
    double temperature_K);

}  // namespace shannon::jepa
