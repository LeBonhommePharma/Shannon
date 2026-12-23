// jepa.hpp — Types for the internal Shannon_JEPA module
//
// Joint-Embedding Predictive Architecture over Shannon's native
// receptor/ligand contact representation. The training loss is a distance
// in the latent space. It is not a Cartesian RMSD and it does not
// reconstruct a pose.
//
// Thermodynamic quantities (ΔH, ΔS, TΔS, ΔG, configurational entropy) are
// double precision. The complementarity (CF) energy from ShannonEnergyMatrix
// is the primary score: it selects cf_best and it defines the Boltzmann
// weights. Configurational entropy is the secondary correction
//   ΔG = ΔH - TΔS
// and is omitted from ΔG when the entropy-collapse switch is OFF.
// Entropy never reorders the CF ranking.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace shannon::jepa {

// Fixed widths. The feature layout is part of the module contract:
// composition (74) + bound CF block (13) + entropy-collapse block (5)
// + temperature + switch + two reserved zeros = 96.
inline constexpr std::size_t kFeatureDim = 96;
inline constexpr std::size_t kLatentDim = 16;
inline constexpr std::size_t kHiddenDim = 32;
inline constexpr std::size_t kConditionDim = 2;
inline constexpr std::size_t kPredictorIn = kLatentDim + kConditionDim;
inline constexpr std::size_t kEnergyHistBins = 8;

inline constexpr std::size_t kIdxBaseReceptor = 0;     // 32 base types
inline constexpr std::size_t kIdxBaseLigand = 32;      // 32 base types
inline constexpr std::size_t kIdxChargeReceptor = 64;  // 4 charge bins
inline constexpr std::size_t kIdxChargeLigand = 68;    // 4 charge bins
inline constexpr std::size_t kIdxHBondReceptor = 72;
inline constexpr std::size_t kIdxHBondLigand = 73;
inline constexpr std::size_t kIdxCfBest = 74;
inline constexpr std::size_t kIdxDeltaH = 75;
inline constexpr std::size_t kIdxEnergyStd = 76;
inline constexpr std::size_t kIdxLogPoses = 77;
inline constexpr std::size_t kIdxLogContacts = 78;
inline constexpr std::size_t kIdxEnergyHist = 79;      // 8 bins, ends at 86
inline constexpr std::size_t kIdxEntropyBits = 87;
inline constexpr std::size_t kIdxTDeltaS = 88;
inline constexpr std::size_t kIdxCollapseDelta = 89;
inline constexpr std::size_t kIdxCollapseZ = 90;
inline constexpr std::size_t kIdxCollapsed = 91;
inline constexpr std::size_t kIdxTemperature = 92;
inline constexpr std::size_t kIdxEntropySwitch = 93;

static_assert(kIdxEnergyHist + kEnergyHistBins == kIdxEntropyBits);
static_assert(kIdxEntropySwitch + 3 == kFeatureDim);
static_assert(kPredictorIn == kLatentDim + kConditionDim);

// Gas constant in kcal mol^-1 K^-1. TΔS uses this value so the entropy
// correction lives in the same energy unit as the CF matrix.
//
// This is not FlexAID's unitless softmax temperature. There β = 1/T and
// G̃ = H̃ − T·S̃ with H̃ and S̃ already reduced. Here T is Kelvin, the
// Boltzmann factor is exp(−E / (k_B T)), and a shift of entropy in bits
// becomes kcal mol^-1 K^-1 by k_B ln(2).
inline constexpr double kBoltzmannKcalPerMolPerKelvin = 0.00198720425864083;
inline constexpr double kNaturalLog2 = 0.693147180559945309417;

// ΔS [kcal mol^-1 K^-1] from an entropy shift in bits. Shared by the
// configurational ledger and the latent free-energy floor.
[[nodiscard]] inline double bits_shift_to_delta_s(double entropy_shift_bits) noexcept {
    return kBoltzmannKcalPerMolPerKelvin * kNaturalLog2 * entropy_shift_bits;
}
inline constexpr double kContactSigmaAngstrom = 1.5;
inline constexpr double kEnergySquashKcal = 50.0;
inline constexpr double kCollapsedStd = 1.0e-3;
inline constexpr double kReferenceTemperatureK = 300.0;
inline constexpr double kZScoreClip = 8.0;

// Canonical SplitMix64. One stream initialises a model; the same seed
// reproduces the same weights bit for bit on a given libm.
class SplitMix64 {
public:
    explicit SplitMix64(std::uint64_t seed) noexcept : state_(seed) {}

    [[nodiscard]] std::uint64_t next() noexcept {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    // [0, 1). Uses the top 53 bits so every value is a dyadic rational.
    [[nodiscard]] double uniform() noexcept {
        return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);
    }

    [[nodiscard]] double uniform_open_closed() noexcept {
        double u = uniform();
        return (u < 1.0e-12) ? 1.0e-12 : u;
    }

    [[nodiscard]] double gaussian() noexcept {
        constexpr double kTwoPi = 6.28318530717958647692;
        const double u1 = uniform_open_closed();
        const double u2 = uniform();
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(kTwoPi * u2);
    }

private:
    std::uint64_t state_;
};

enum class EntropyCollapseMode : std::uint8_t { Off = 0, On = 1 };

enum class LossKind : std::uint8_t {
    SmoothL1 = 0,
    L2 = 1,
    NormalizedL2 = 2,
};

struct JepaHyperparams {
    double learning_rate = 1.0e-3;
    double adam_b1 = 0.9;
    double adam_b2 = 0.999;
    double adam_eps = 1.0e-8;
    double grad_clip = 5.0;          // <= 0 disables clipping
    double ema_decay = 0.99;         // target = decay * target + (1-decay) * context
    double smooth_l1_beta = 1.0;
    LossKind loss = LossKind::SmoothL1;
    double temperature_K = 298.0;
    EntropyCollapseMode mode = EntropyCollapseMode::Off;
};

// Output of shannon::CollapseDetector::push_entropy for one complex.
// The raw thermodynamic entropy (bits) is Shannon's; this snapshot is the
// detector state that the target view may condition on.
struct CollapseSnapshot {
    double entropy_bits = 0.0;
    double delta = 0.0;
    double z_score = 0.0;
    bool collapsed = false;
};

struct RepresentationDiagnostics {
    double variance_mean = 0.0;          // mean over latent dims of population variance
    double std_mean = 0.0;
    double std_min = 0.0;
    double effective_rank = 0.0;         // exp(spectral entropy) of the covariance
    double collapsed_dim_fraction = 0.0; // fraction of dims with std < kCollapsedStd
};

struct StepResult {
    double latent_loss = 0.0;
    double free_energy_penalty = 0.0;       // −TΔS of the latent spectrum, kcal/mol
    double latent_entropy_bits = 0.0;
    double latent_entropy_reference_bits = 0.0;
    double latent_t_delta_s = 0.0;          // kcal/mol, ≤ 0
    double objective = 0.0;
    double grad_norm = 0.0;
    RepresentationDiagnostics representation{};
    std::size_t batch_size = 0;
    bool updated = false;
};

// Pointers are not owned. context and target are row-major batch × kFeatureDim.
// condition is row-major batch × kConditionDim and is required unless the
// caller takes the shared-encoder baseline (no predictor).
struct FeatureBatch {
    const double* context = nullptr;
    const double* target = nullptr;
    const double* condition = nullptr;
    // Optional stop-gradient Boltzmann weights, length batch. Null means
    // a uniform ensemble. These weights are a function of CF enthalpies;
    // the latent floor does not recompute or reorder them.
    const double* boltzmann_weights = nullptr;
    std::size_t batch = 0;
};

// Switches for one optimisation step. The product path is the JEPA default
// (stop-gradient, EMA target, predictor, −TΔS latent free-energy floor).
// The shared-encoder path is the symmetric baseline used to measure
// representation collapse: one encoder, gradients through both views, no
// EMA and no predictor.
struct StepSwitches {
    bool stop_gradient = true;
    bool apply_ema = true;
    bool apply_free_energy = true;
    bool update_predictor = true;
    bool shared_encoder = false;
};

struct EvalResult {
    double latent_loss = 0.0;
    double free_energy_penalty = 0.0;
    double latent_entropy_bits = 0.0;
    double latent_entropy_reference_bits = 0.0;
    double latent_t_delta_s = 0.0;
    RepresentationDiagnostics representation{};
};

[[nodiscard]] inline const char* loss_kind_name(LossKind kind) noexcept {
    switch (kind) {
    case LossKind::SmoothL1: return "smooth_l1";
    case LossKind::L2: return "l2";
    case LossKind::NormalizedL2: return "normalized_l2";
    }
    return "unknown";
}

[[nodiscard]] inline const char* entropy_collapse_name(EntropyCollapseMode mode) noexcept {
    switch (mode) {
    case EntropyCollapseMode::Off: return "off";
    case EntropyCollapseMode::On: return "on";
    }
    return "unknown";
}

[[nodiscard]] inline LossKind parse_loss_kind(std::string_view text) {
    if (text == "smooth_l1") return LossKind::SmoothL1;
    if (text == "l2") return LossKind::L2;
    if (text == "normalized_l2") return LossKind::NormalizedL2;
    throw std::invalid_argument("loss kind must be smooth_l1, l2, or normalized_l2");
}

[[nodiscard]] inline EntropyCollapseMode parse_entropy_collapse(std::string_view text) {
    if (text == "on" || text == "ON") return EntropyCollapseMode::On;
    if (text == "off" || text == "OFF") return EntropyCollapseMode::Off;
    throw std::invalid_argument("entropy collapse must be on or off");
}

[[nodiscard]] inline double squash_energy(double kcal) noexcept {
    return std::tanh(kcal / kEnergySquashKcal);
}

[[nodiscard]] inline double scaled_entropy_bits(double entropy_bits) noexcept {
    if (!(entropy_bits > 0.0) || !std::isfinite(entropy_bits)) return 0.0;
    const double scaled = entropy_bits / 16.0;
    return (scaled > 1.0) ? 1.0 : scaled;
}

// A 1-based thermodynamic rank over n_poses, mapped to [0, 1] so the channel sits
// at the scale of its neighbours in the pose view: squash_energy is tanh-bounded,
// the energy histogram is 0/1, and log1p(contacts) is single digits. The raw rank
// ran 1..n_poses, up to 64x those, which let one unnormalised channel dominate the
// embedding geometry. Rank 1 (most favourable) reads 0.0 and rank n reads 1.0.
// An unset rank, a single pose, or a rank past the ledger has no ordering to encode
// and reads 0.0, as the other scaling helpers do on input they cannot use.
[[nodiscard]] inline double scaled_pose_rank(std::size_t rank, std::size_t n_poses) noexcept {
    if (rank == 0 || n_poses < 2 || rank > n_poses) return 0.0;
    return static_cast<double>(rank - 1) / static_cast<double>(n_poses - 1);
}

[[nodiscard]] inline double scaled_collapse_z(double z_score) noexcept {
    if (!std::isfinite(z_score)) return 0.0;
    if (z_score > kZScoreClip) z_score = kZScoreClip;
    if (z_score < -kZScoreClip) z_score = -kZScoreClip;
    return z_score / kZScoreClip;
}

}  // namespace shannon::jepa
