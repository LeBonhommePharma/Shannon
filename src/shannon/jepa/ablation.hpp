// ablation.hpp — Entropy-collapse ON/OFF harness for Shannon_JEPA
//
// Both arms see the same complexes, the same seed, the same initial weights,
// and the same CollapseDetector trace. The only experimental factor is
// whether the target view and ΔG include the entropy-collapse correction.
//
//   OFF: ΔG = ΔH, entropy channels of the target view are 0
//   ON:  ΔG = ΔH − TΔS, those channels carry H, TΔS, and the detector state
//
// cf_best and ΔH are properties of the CF ensemble and match across arms.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/ledger.hpp"
#include "shannon/jepa/model.hpp"

#include <string>

namespace shannon::jepa {

struct AblationConfig {
    std::uint64_t seed = 1;
    std::size_t steps = 30;
    std::size_t batch_size = 4;
    std::size_t n_samples = 32;
    std::size_t n_poses = 64;
    std::size_t flat_prefix = 16;
    double temperature_K = 298.0;
    double learning_rate = 1.0e-3;
    LossKind loss = LossKind::SmoothL1;
    bool verify_determinism = true;
};

struct ArmReport {
    EntropyCollapseMode mode = EntropyCollapseMode::Off;
    double latent_loss = 0.0;
    double free_energy_penalty = 0.0;
    double latent_entropy_bits = 0.0;
    double latent_t_delta_s = 0.0;
    double objective = 0.0;
    double representation_variance = 0.0;
    double representation_std_min = 0.0;
    double representation_std_mean = 0.0;
    double effective_rank = 0.0;
    double collapsed_dim_fraction = 0.0;
    double delta_g = 0.0;
    double delta_h = 0.0;
    double t_delta_s = 0.0;
    double entropy_bits = 0.0;
    double cf_best = 0.0;
    double collapse_event_fraction = 0.0;
    double last_z_score = 0.0;
    double runtime_ms = 0.0;
    std::size_t steps = 0;
    std::size_t batch_size = 0;
    std::uint64_t seed = 0;
    bool deterministic_repeat = false;
    PopulationLedger ledger;
};

struct AblationReport {
    ArmReport on;
    ArmReport off;
    bool cf_best_identical = false;
    bool delta_h_identical = false;
    bool entropy_bits_identical = false;
    bool delta_g_differs = false;
    bool deterministic_repeat = false;
    bool hierarchy_ok = false;
    double mean_abs_delta_g_gap = 0.0;
    std::uint64_t seed = 0;
    LossKind loss = LossKind::SmoothL1;
    std::string cf_matrix_source;
};

[[nodiscard]] AblationReport run_ablation(const AblationConfig& config);

[[nodiscard]] std::string ablation_report_json(const AblationReport& report);
[[nodiscard]] std::string ablation_report_text(const AblationReport& report);

}  // namespace shannon::jepa
