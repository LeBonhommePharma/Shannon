// thermo.cpp — CF-primary ΔG and Shannon_JEPA feature views
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/thermo.hpp"

#include "energy_matrix.h"
#include "shannon/entropy.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace shannon::jepa {

namespace {

void require_temperature(double temperature_K) {
    if (!(temperature_K > 0.0) || !std::isfinite(temperature_K)) {
        throw std::invalid_argument("temperature_K must be finite and positive");
    }
}

void accumulate_composition(
    const std::vector<std::uint8_t>& types,
    double* base32,
    double* charge4,
    double& hbond_fraction) {
    hbond_fraction = 0.0;
    if (types.empty()) return;
    double hbond_count = 0.0;
    for (std::uint8_t type : types) {
        const TypeInfo info = decode_type(type);
        base32[info.base_type] += 1.0;
        charge4[info.charge_bin] += 1.0;
        if (info.hbond) hbond_count += 1.0;
    }
    const double inv = 1.0 / static_cast<double>(types.size());
    for (int i = 0; i < 32; ++i) base32[i] *= inv;
    for (int i = 0; i < 4; ++i) charge4[i] *= inv;
    hbond_fraction = hbond_count * inv;
}

struct TypePair {
    std::uint8_t receptor = 0;
    std::uint8_t ligand = 0;
    double energy = 0.0;
};

TypePair most_favorable_pair(const shannon::ShannonEnergyMatrix& matrix) {
    TypePair best;
    best.energy = std::numeric_limits<double>::infinity();
    for (int i = 0; i < 256; ++i) {
        for (int j = 0; j < 256; ++j) {
            const double energy = matrix.energy(
                static_cast<std::uint8_t>(i),
                static_cast<std::uint8_t>(j));
            if (energy < best.energy) {
                best.energy = energy;
                best.receptor = static_cast<std::uint8_t>(i);
                best.ligand = static_cast<std::uint8_t>(j);
            }
        }
    }
    if (!std::isfinite(best.energy)) {
        throw std::runtime_error("ShannonEnergyMatrix has no finite CF entry");
    }
    return best;
}

}  // namespace

double boltzmann_kT(double temperature_K) {
    require_temperature(temperature_K);
    return kBoltzmannKcalPerMolPerKelvin * temperature_K;
}

double contact_weight(double distance_angstrom) noexcept {
    if (!(distance_angstrom >= 0.0) || !std::isfinite(distance_angstrom)) return 0.0;
    const double scaled = distance_angstrom / kContactSigmaAngstrom;
    return std::exp(-0.5 * scaled * scaled);
}

double distance_for_contact_weight(double weight) {
    if (!(weight > 0.0) || weight > 1.0 || !std::isfinite(weight)) {
        throw std::invalid_argument("contact weight must lie in (0, 1]");
    }
    if (weight == 1.0) return 0.0;
    return kContactSigmaAngstrom * std::sqrt(-2.0 * std::log(weight));
}

double pose_cf_energy(const Pose& pose, const shannon::ShannonEnergyMatrix& matrix) {
    double energy = 0.0;
    for (const PoseContact& contact : pose.contacts) {
        const double cf = matrix.energy(contact.receptor_type, contact.ligand_type);
        energy += cf * contact_weight(contact.distance_angstrom);
    }
    return energy;
}

ThermoQuantities evaluate_thermodynamics(
    const ComplexSample& sample,
    double temperature_K,
    const shannon::ShannonEnergyMatrix& matrix) {
    require_temperature(temperature_K);
    ThermoQuantities out;
    out.n_poses = sample.poses.size();
    for (const Pose& pose : sample.poses) out.n_contacts += pose.contacts.size();
    if (out.n_poses == 0) return out;

    out.pose_energies.resize(out.n_poses, 0.0);
    for (std::size_t i = 0; i < out.n_poses; ++i) {
        out.pose_energies[i] = pose_cf_energy(sample.poses[i], matrix);
        if (!std::isfinite(out.pose_energies[i])) {
            throw std::runtime_error("pose CF energy is not finite");
        }
    }

    out.best_pose_index = 0;
    out.cf_best = out.pose_energies[0];
    for (std::size_t i = 1; i < out.n_poses; ++i) {
        if (out.pose_energies[i] < out.cf_best) {
            out.cf_best = out.pose_energies[i];
            out.best_pose_index = i;
        }
    }

    double energy_mean = 0.0;
    for (double energy : out.pose_energies) energy_mean += energy;
    energy_mean /= static_cast<double>(out.n_poses);
    double energy_var = 0.0;
    for (double energy : out.pose_energies) {
        const double d = energy - energy_mean;
        energy_var += d * d;
    }
    energy_var /= static_cast<double>(out.n_poses);
    out.pose_energy_std = std::sqrt(std::max(0.0, energy_var));

    for (double energy : out.pose_energies) {
        double unit = 0.5 * (1.0 + std::tanh(energy / kEnergySquashKcal));
        if (unit >= 1.0) unit = std::nextafter(1.0, 0.0);
        if (unit < 0.0) unit = 0.0;
        const auto bin = static_cast<std::size_t>(unit * static_cast<double>(kEnergyHistBins));
        const std::size_t clamped = std::min(bin, kEnergyHistBins - 1);
        out.energy_hist[clamped] += 1.0;
    }
    const double inv_n = 1.0 / static_cast<double>(out.n_poses);
    for (std::size_t bin = 0; bin < kEnergyHistBins; ++bin) out.energy_hist[bin] *= inv_n;

    const double kT = boltzmann_kT(temperature_K);
    std::vector<double> logits(out.n_poses, 0.0);
    for (std::size_t i = 0; i < out.n_poses; ++i) {
        logits[i] = -out.pose_energies[i] / kT;
    }

    if (out.n_poses > 1) {
        out.entropy_bits = shannon::kernels::configurational_entropy_scalar(logits);
        out.uniform_entropy_bits = std::log2(static_cast<double>(out.n_poses));
    }

    double max_logit = logits[0];
    for (std::size_t i = 1; i < logits.size(); ++i) {
        if (logits[i] > max_logit) max_logit = logits[i];
    }
    double partition = 0.0;
    for (double logit : logits) partition += std::exp(logit - max_logit);
    if (!(partition > 0.0) || !std::isfinite(partition)) {
        throw std::runtime_error("Boltzmann partition of CF energies is not positive");
    }
    out.delta_h = 0.0;
    out.ledger.assign(out.n_poses, PoseLedgerEntry{});
    for (std::size_t i = 0; i < out.n_poses; ++i) {
        const double probability = std::exp(logits[i] - max_logit) / partition;
        out.delta_h += probability * out.pose_energies[i];
        PoseLedgerEntry& row = out.ledger[i];
        row.pose_index = i;
        row.energy = out.pose_energies[i];
        row.boltzmann_weight = probability;
        if (probability > 0.0) {
            row.entropy_contribution_bits = -probability * std::log2(probability);
        }
    }
    std::vector<std::size_t> order(out.n_poses);
    for (std::size_t i = 0; i < out.n_poses; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (out.pose_energies[a] < out.pose_energies[b]) return true;
        if (out.pose_energies[b] < out.pose_energies[a]) return false;
        return a < b;
    });
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        out.ledger[order[rank]].thermodynamic_rank = rank + 1;
    }

    out.entropy_shift_bits = out.entropy_bits - out.uniform_entropy_bits;
    constexpr double kLn2 = 0.693147180559945309417;
    out.delta_s = kBoltzmannKcalPerMolPerKelvin * kLn2 * out.entropy_shift_bits;
    out.t_delta_s = temperature_K * out.delta_s;
    out.delta_g_without_entropy = out.delta_h;
    out.delta_g_with_entropy = out.delta_h - out.t_delta_s;
    return out;
}

void encode_view(
    const ComplexSample& sample,
    const ThermoQuantities& thermo,
    const CollapseSnapshot& collapse,
    EntropyCollapseMode mode,
    double temperature_K,
    bool target_view,
    double* features) {
    require_temperature(temperature_K);
    if (features == nullptr) {
        throw std::invalid_argument("encode_view: null feature buffer");
    }
    std::fill_n(features, kFeatureDim, 0.0);

    accumulate_composition(
        sample.receptor_types,
        features + kIdxBaseReceptor,
        features + kIdxChargeReceptor,
        features[kIdxHBondReceptor]);
    accumulate_composition(
        sample.ligand_types,
        features + kIdxBaseLigand,
        features + kIdxChargeLigand,
        features[kIdxHBondLigand]);

    features[kIdxTemperature] = temperature_K / kReferenceTemperatureK;
    features[kIdxEntropySwitch] = (mode == EntropyCollapseMode::On) ? 1.0 : 0.0;

    if (!target_view) return;

    features[kIdxCfBest] = squash_energy(thermo.cf_best);
    features[kIdxDeltaH] = squash_energy(thermo.delta_h);
    features[kIdxEnergyStd] = squash_energy(thermo.pose_energy_std);
    features[kIdxLogPoses] = std::log1p(static_cast<double>(thermo.n_poses));
    features[kIdxLogContacts] = std::log1p(static_cast<double>(thermo.n_contacts));
    for (std::size_t bin = 0; bin < kEnergyHistBins; ++bin) {
        features[kIdxEnergyHist + bin] = thermo.energy_hist[bin];
    }

    if (mode != EntropyCollapseMode::On) return;

    features[kIdxEntropyBits] = scaled_entropy_bits(thermo.entropy_bits);
    features[kIdxTDeltaS] = thermo.t_delta_s;
    features[kIdxCollapseDelta] = collapse.delta;
    features[kIdxCollapseZ] = scaled_collapse_z(collapse.z_score);
    features[kIdxCollapsed] = collapse.collapsed ? 1.0 : 0.0;
}

void encode_pose_view(
    const ComplexSample& sample,
    const ThermoQuantities& thermo,
    const CollapseSnapshot& collapse,
    EntropyCollapseMode mode,
    double temperature_K,
    std::size_t pose_index,
    double* features) {
    if (pose_index >= thermo.ledger.size() || pose_index >= sample.poses.size()) {
        throw std::out_of_range("encode_pose_view: pose index outside the ledger");
    }
    encode_view(sample, thermo, collapse, mode, temperature_K, false, features);
    const PoseLedgerEntry& row = thermo.ledger[pose_index];
    features[kIdxCfBest] = squash_energy(row.energy);
    features[kIdxDeltaH] = squash_energy(row.energy);
    features[kIdxEnergyStd] = 0.0;
    features[kIdxLogPoses] = std::log1p(1.0);
    features[kIdxLogContacts] = std::log1p(static_cast<double>(sample.poses[pose_index].contacts.size()));
    double unit = 0.5 * (1.0 + std::tanh(row.energy / kEnergySquashKcal));
    if (unit >= 1.0) unit = std::nextafter(1.0, 0.0);
    if (unit < 0.0) unit = 0.0;
    const auto bin = static_cast<std::size_t>(unit * static_cast<double>(kEnergyHistBins));
    features[kIdxEnergyHist + std::min(bin, kEnergyHistBins - 1)] = 1.0;
    if (mode != EntropyCollapseMode::On) return;
    features[kIdxEntropyBits] = row.entropy_contribution_bits;
    features[kIdxTDeltaS] = row.boltzmann_weight;
    features[kIdxCollapseDelta] = static_cast<double>(row.thermodynamic_rank);
    features[kIdxCollapseZ] = 0.0;
    features[kIdxCollapsed] = collapse.collapsed ? 1.0 : 0.0;
}

EncodedDataset encode_dataset(
    const std::vector<ComplexSample>& samples,
    const std::vector<ThermoQuantities>& thermo,
    const std::vector<CollapseSnapshot>& collapse,
    EntropyCollapseMode mode,
    double temperature_K) {
    if (samples.size() != thermo.size() || samples.size() != collapse.size()) {
        throw std::invalid_argument("encode_dataset: sample, thermo, and collapse sizes differ");
    }
    EncodedDataset encoded;
    encoded.count = samples.size();
    encoded.context.assign(encoded.count * kFeatureDim, 0.0);
    encoded.target.assign(encoded.count * kFeatureDim, 0.0);
    encoded.condition.assign(encoded.count * kConditionDim, 0.0);
    for (std::size_t i = 0; i < encoded.count; ++i) {
        double* context = encoded.context.data() + i * kFeatureDim;
        double* target = encoded.target.data() + i * kFeatureDim;
        encode_view(samples[i], thermo[i], collapse[i], mode, temperature_K, false, context);
        encode_view(samples[i], thermo[i], collapse[i], mode, temperature_K, true, target);
        encoded.condition[i * kConditionDim] = context[kIdxTemperature];
        encoded.condition[i * kConditionDim + 1] = context[kIdxEntropySwitch];
    }
    return encoded;
}

std::vector<ComplexSample> make_synthetic_complexes(const SyntheticConfig& config) {
    if (config.n_samples == 0 || config.n_poses < 2) {
        throw std::invalid_argument("synthetic complexes need at least one sample and two poses");
    }
    if (config.flat_prefix > config.n_samples) {
        throw std::invalid_argument("flat_prefix cannot exceed n_samples");
    }
    if (config.n_receptor_types == 0 || config.n_ligand_types == 0) {
        throw std::invalid_argument("synthetic complexes need at least one receptor and ligand type");
    }

    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    const TypePair pair = most_favorable_pair(matrix);
    // A favorable (negative) CF makes weight 1 the best pose. If the matrix
    // minimum is not negative the Gaussian weight cannot order poses the
    // way the ablation assumes, so fail closed instead of inverting CF.
    if (!(pair.energy < 0.0)) {
        throw std::runtime_error("CF matrix minimum is not attractive; refusing to invert the primary score");
    }

    std::vector<ComplexSample> samples;
    samples.reserve(config.n_samples);
    for (std::size_t s = 0; s < config.n_samples; ++s) {
        SplitMix64 rng(config.seed + static_cast<std::uint64_t>(s) * 0x9E3779B97F4A7C15ULL);
        ComplexSample sample;
        sample.receptor_types.push_back(pair.receptor);
        sample.ligand_types.push_back(pair.ligand);
        for (std::size_t k = 1; k < config.n_receptor_types; ++k) {
            sample.receptor_types.push_back(static_cast<std::uint8_t>(rng.next() & 0xFFu));
        }
        for (std::size_t k = 1; k < config.n_ligand_types; ++k) {
            sample.ligand_types.push_back(static_cast<std::uint8_t>(rng.next() & 0xFFu));
        }

        const bool flat = s < config.flat_prefix;
        sample.poses.resize(config.n_poses);
        for (std::size_t p = 0; p < config.n_poses; ++p) {
            PoseContact contact;
            contact.receptor_type = pair.receptor;
            contact.ligand_type = pair.ligand;
            // Flat ensembles share one CF energy so H = log2(N).
            // Peaked ensembles keep pose 0 at the CF minimum and move the
            // other poses to 85% of that contact weight (several kT worse).
            const double weight = (!flat && p > 0) ? 0.85 : 1.0;
            contact.distance_angstrom = distance_for_contact_weight(weight);
            sample.poses[p].contacts.push_back(contact);
        }
        samples.push_back(std::move(sample));
    }
    return samples;
}

}  // namespace shannon::jepa
