// thermo.hpp — CF-primary thermodynamics and JEPA feature views
//
// Pose energy is the ShannonEnergyMatrix complementarity (CF) lookup times a
// Gaussian contact weight. That energy is the primary score:
//   cf_best = min_pose E_CF(pose)
//   Boltzmann weights p ∝ exp(−E_CF / kT)
// Configurational entropy is Shannon's log-sum-exp kernel on those logits.
// It does not reweight or reorder poses.
//
//   ΔH  = Σ_i p_i E_CF,i                         (enthalpy, kcal/mol)
//   ΔS  = k_B ln(2) (H − log2 N)                 (kcal mol^-1 K^-1)
//   ΔG  = ΔH − TΔS    when entropy collapse is ON
//   ΔG  = ΔH          when entropy collapse is OFF
//
// T is the Kelvin temperature. kT = k_B T with
// k_B = kBoltzmannKcalPerMolPerKelvin, and
//   ΔS = k_B ln(2) (H − log2 N)
// via bits_shift_to_delta_s. FlexAID's SoftBeta path instead uses a
// unitless softmax temperature in G̃ = H̃ − T·S̃. That reduced T is not
// used here, so the ledger and the latent free-energy floor share one
// conversion and CF energies are not rescaled.
//
// The context view carries pocket and ligand composition only. The target
// view adds the bound CF block. Entropy-collapse channels are written into
// the target view only when the switch is ON; otherwise those channels are 0.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/jepa.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace shannon {
class ShannonEnergyMatrix;
}

namespace shannon::jepa {

struct PoseContact {
    std::uint8_t receptor_type = 0;
    std::uint8_t ligand_type = 0;
    double distance_angstrom = 0.0;
};

struct Pose {
    std::vector<PoseContact> contacts;
};

// A complex is types plus an ensemble of contact poses. Cartesian atom
// coordinates are not stored: the loss never sees them.
struct ComplexSample {
    std::vector<std::uint8_t> receptor_types;
    std::vector<std::uint8_t> ligand_types;
    std::vector<Pose> poses;
};

// One individual in the population. Rank 1 is the lowest CF energy, which is
// also the largest Boltzmann weight. entropy_contribution_bits is −p log2(p).
struct PoseLedgerEntry {
    std::size_t pose_index = 0;
    double energy = 0.0;
    double boltzmann_weight = 0.0;
    double entropy_contribution_bits = 0.0;
    std::size_t thermodynamic_rank = 0;
};

struct ThermoQuantities {
    double cf_best = 0.0;
    std::size_t best_pose_index = 0;
    double delta_h = 0.0;                 // ⟨E_CF⟩_Boltzmann, kcal/mol
    double entropy_bits = 0.0;            // H, bits, Shannon kernel
    double uniform_entropy_bits = 0.0;    // log2(N) for N > 1, else 0
    double entropy_shift_bits = 0.0;      // H − log2(N), ≤ 0
    double delta_s = 0.0;                 // kcal mol^-1 K^-1
    double t_delta_s = 0.0;               // kcal/mol
    double delta_g_with_entropy = 0.0;    // ΔH − TΔS
    double delta_g_without_entropy = 0.0; // ΔH
    double pose_energy_std = 0.0;
    std::size_t n_poses = 0;
    std::size_t n_contacts = 0;
    double energy_hist[kEnergyHistBins] = {};
    std::vector<double> pose_energies;
    std::vector<PoseLedgerEntry> ledger;
};

struct SyntheticConfig {
    std::uint64_t seed = 1;
    std::size_t n_samples = 32;
    std::size_t n_poses = 64;
    std::size_t flat_prefix = 16;         // leading complexes are high-entropy
    std::size_t n_receptor_types = 8;
    std::size_t n_ligand_types = 4;
};

[[nodiscard]] double boltzmann_kT(double temperature_K);

[[nodiscard]] double contact_weight(double distance_angstrom) noexcept;

// Invert contact_weight on (0, 1]. weight 1 maps to distance 0.
[[nodiscard]] double distance_for_contact_weight(double weight);

[[nodiscard]] double pose_cf_energy(const Pose& pose, const shannon::ShannonEnergyMatrix& matrix);

[[nodiscard]] ThermoQuantities evaluate_thermodynamics(
    const ComplexSample& sample,
    double temperature_K,
    const shannon::ShannonEnergyMatrix& matrix);

// Per-pose view in the same feature layout as the ensemble target. The bound
// block carries this individual's CF energy. Entropy-collapse channels carry
// its ledger row only when mode is ON.
void encode_pose_view(
    const ComplexSample& sample,
    const ThermoQuantities& thermo,
    const CollapseSnapshot& collapse,
    EntropyCollapseMode mode,
    double temperature_K,
    std::size_t pose_index,
    double* features);

// features must hold kFeatureDim doubles. target_view selects the bound block.
void encode_view(
    const ComplexSample& sample,
    const ThermoQuantities& thermo,
    const CollapseSnapshot& collapse,
    EntropyCollapseMode mode,
    double temperature_K,
    bool target_view,
    double* features);

struct EncodedDataset {
    std::vector<double> context;     // n × kFeatureDim
    std::vector<double> target;      // n × kFeatureDim
    std::vector<double> condition;   // n × kConditionDim
    std::size_t count = 0;
};

[[nodiscard]] EncodedDataset encode_dataset(
    const std::vector<ComplexSample>& samples,
    const std::vector<ThermoQuantities>& thermo,
    const std::vector<CollapseSnapshot>& collapse,
    EntropyCollapseMode mode,
    double temperature_K);

[[nodiscard]] std::vector<ComplexSample> make_synthetic_complexes(const SyntheticConfig& config);

}  // namespace shannon::jepa
