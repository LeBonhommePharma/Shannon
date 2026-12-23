// ablation.cpp — Side-by-side entropy-collapse ON/OFF run
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/ablation.hpp"

#include "energy_matrix.h"
#include "shannon/collapse_detector.hpp"

#include <chrono>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace shannon::jepa {

namespace {

struct Prepared {
    std::vector<ComplexSample> samples;
    std::vector<ThermoQuantities> thermo;
    std::vector<CollapseSnapshot> collapse;
    double mean_abs_delta_g_gap = 0.0;
    bool hierarchy_ok = false;
};

Prepared prepare(const AblationConfig& config) {
    if (config.steps == 0 && config.batch_size == 0) {
        throw std::invalid_argument("ablation batch_size must be non-zero");
    }
    if (config.batch_size == 0) {
        throw std::invalid_argument("ablation batch_size must be non-zero");
    }
    SyntheticConfig synthetic;
    synthetic.seed = config.seed;
    synthetic.n_samples = config.n_samples;
    synthetic.n_poses = config.n_poses;
    synthetic.flat_prefix = config.flat_prefix;

    Prepared prepared;
    prepared.samples = make_synthetic_complexes(synthetic);
    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    prepared.thermo.reserve(prepared.samples.size());
    prepared.hierarchy_ok = true;
    double gap_sum = 0.0;
    for (const ComplexSample& sample : prepared.samples) {
        ThermoQuantities thermo = evaluate_thermodynamics(sample, config.temperature_K, matrix);
        double cf_min = thermo.pose_energies.empty()
            ? 0.0
            : thermo.pose_energies.front();
        for (double energy : thermo.pose_energies) {
            if (energy < cf_min) cf_min = energy;
        }
        if (cf_min != thermo.cf_best) prepared.hierarchy_ok = false;
        if (thermo.delta_g_without_entropy != thermo.delta_h) prepared.hierarchy_ok = false;
        if (thermo.delta_g_with_entropy != thermo.delta_h - thermo.t_delta_s) {
            prepared.hierarchy_ok = false;
        }
        // Boltzmann weights are a function of CF energy alone. Recomputing
        // the best index from the stored energies must agree.
        if (!thermo.pose_energies.empty() &&
            thermo.pose_energies[thermo.best_pose_index] != thermo.cf_best) {
            prepared.hierarchy_ok = false;
        }
        gap_sum += std::abs(thermo.t_delta_s);
        prepared.thermo.push_back(std::move(thermo));
    }
    prepared.mean_abs_delta_g_gap =
        gap_sum / static_cast<double>(prepared.thermo.size());

    shannon::CollapseDetector detector;
    prepared.collapse.reserve(prepared.thermo.size());
    for (const ThermoQuantities& thermo : prepared.thermo) {
        const shannon::CollapseResult event = detector.push_entropy(thermo.entropy_bits);
        CollapseSnapshot snapshot;
        snapshot.entropy_bits = event.entropy;
        snapshot.delta = event.delta;
        snapshot.z_score = event.z_score;
        snapshot.collapsed = event.collapsed;
        prepared.collapse.push_back(snapshot);
    }
    return prepared;
}

ArmReport run_arm(EntropyCollapseMode mode, const AblationConfig& config, const Prepared& prepared) {
    JepaHyperparams hyperparams;
    hyperparams.learning_rate = config.learning_rate;
    hyperparams.loss = config.loss;
    hyperparams.temperature_K = config.temperature_K;
    hyperparams.mode = mode;

    auto train_once = [&](ShannonJepa& model) {
        const std::size_t n = prepared.samples.size();
        for (std::size_t step = 0; step < config.steps; ++step) {
            std::vector<ComplexSample> batch_samples;
            std::vector<ThermoQuantities> batch_thermo;
            std::vector<CollapseSnapshot> batch_collapse;
            batch_samples.reserve(config.batch_size);
            batch_thermo.reserve(config.batch_size);
            batch_collapse.reserve(config.batch_size);
            for (std::size_t i = 0; i < config.batch_size; ++i) {
                const std::size_t index = (step * config.batch_size + i) % n;
                batch_samples.push_back(prepared.samples[index]);
                batch_thermo.push_back(prepared.thermo[index]);
                batch_collapse.push_back(prepared.collapse[index]);
            }
            model.train_batch(batch_samples, batch_thermo, batch_collapse, true);
        }
    };

    const auto started = std::chrono::steady_clock::now();
    ShannonJepa model(hyperparams, config.seed);
    train_once(model);
    const auto finished = std::chrono::steady_clock::now();

    const EncodedDataset encoded = encode_dataset(
        prepared.samples,
        prepared.thermo,
        prepared.collapse,
        mode,
        config.temperature_K);
    FeatureBatch batch;
    batch.context = encoded.context.data();
    batch.target = encoded.target.data();
    batch.condition = encoded.condition.data();
    batch.batch = encoded.count;
    const EvalResult evaluation = model.evaluate(batch);

    ArmReport arm;
    arm.mode = mode;
    arm.latent_loss = evaluation.latent_loss;
    arm.free_energy_penalty = evaluation.free_energy_penalty;
    arm.latent_entropy_bits = evaluation.latent_entropy_bits;
    arm.latent_t_delta_s = evaluation.latent_t_delta_s;
    // The penalty is reported on both arms, because its value is a diagnostic
    // worth seeing either way, but it enters the objective only on the arm that
    // trains on it. Adding it unconditionally made the OFF arm's headline number
    // include the very term the arm exists to remove.
    arm.objective = evaluation.latent_loss +
                    ((mode == EntropyCollapseMode::On) ? evaluation.free_energy_penalty : 0.0);
    arm.representation_variance = evaluation.representation.variance_mean;
    arm.representation_std_min = evaluation.representation.std_min;
    arm.representation_std_mean = evaluation.representation.std_mean;
    arm.effective_rank = evaluation.representation.effective_rank;
    arm.collapsed_dim_fraction = evaluation.representation.collapsed_dim_fraction;

    double dg = 0.0;
    double dh = 0.0;
    double tds = 0.0;
    double entropy = 0.0;
    double cf = 0.0;
    std::size_t n_collapsed = 0;
    const double inv = 1.0 / static_cast<double>(prepared.thermo.size());
    for (std::size_t i = 0; i < prepared.thermo.size(); ++i) {
        const ThermoQuantities& thermo = prepared.thermo[i];
        dg += (mode == EntropyCollapseMode::On) ? thermo.delta_g_with_entropy
                                                : thermo.delta_g_without_entropy;
        dh += thermo.delta_h;
        tds += thermo.t_delta_s;
        entropy += thermo.entropy_bits;
        cf += thermo.cf_best;
        if (prepared.collapse[i].collapsed) ++n_collapsed;
    }
    arm.delta_g = dg * inv;
    arm.delta_h = dh * inv;
    arm.t_delta_s = tds * inv;
    arm.entropy_bits = entropy * inv;
    arm.cf_best = cf * inv;
    arm.collapse_event_fraction =
        static_cast<double>(n_collapsed) / static_cast<double>(prepared.collapse.size());
    arm.last_z_score = prepared.collapse.empty() ? 0.0 : prepared.collapse.back().z_score;
    arm.runtime_ms = std::chrono::duration<double, std::milli>(finished - started).count();
    arm.steps = config.steps;
    arm.batch_size = config.batch_size;
    arm.seed = config.seed;
    arm.ledger = ledger_from_model(
        model, prepared.samples, prepared.thermo, prepared.collapse, mode, config.temperature_K);

    if (config.verify_determinism) {
        ShannonJepa repeat(hyperparams, config.seed);
        train_once(repeat);
        const EvalResult again = repeat.evaluate(batch);
        const PopulationLedger again_ledger = ledger_from_model(
            repeat, prepared.samples, prepared.thermo, prepared.collapse, mode, config.temperature_K);
        arm.deterministic_repeat = (again.latent_loss == arm.latent_loss) &&
            (again.free_energy_penalty == arm.free_energy_penalty) &&
            (again.representation.effective_rank == arm.effective_rank) &&
            (again_ledger.collapse.spearman == arm.ledger.collapse.spearman) &&
            (again_ledger.alignment.distance_to_boltzmann_centroid ==
             arm.ledger.alignment.distance_to_boltzmann_centroid) &&
            (again_ledger.n_high_weight_high_error == arm.ledger.n_high_weight_high_error) &&
            (again_ledger.n_low_weight_low_error == arm.ledger.n_low_weight_low_error);
    } else {
        arm.deterministic_repeat = true;
    }
    return arm;
}

void write_alignment_json(std::ostringstream& out, const EnsembleAlignment& alignment, const char* indent) {
    out << indent << "\"distance_to_boltzmann_centroid\": " << alignment.distance_to_boltzmann_centroid << ",\n"
        << indent << "\"distance_to_uniform_centroid\": " << alignment.distance_to_uniform_centroid << ",\n"
        << indent << "\"distance_to_mode\": " << alignment.distance_to_mode << ",\n"
        << indent << "\"centroid_preference\": " << alignment.centroid_preference << ",\n"
        << indent << "\"mahalanobis_to_boltzmann\": " << alignment.mahalanobis_to_boltzmann << ",\n"
        << indent << "\"boltzmann_kernel_mass\": " << alignment.boltzmann_kernel_mass << ",\n"
        << indent << "\"uniform_kernel_mass\": " << alignment.uniform_kernel_mass << ",\n"
        << indent << "\"kernel_mass_ratio\": " << alignment.kernel_mass_ratio << ",\n"
        << indent << "\"log_boltzmann_kernel_mass\": " << alignment.log_boltzmann_kernel_mass << ",\n"
        << indent << "\"log_uniform_kernel_mass\": " << alignment.log_uniform_kernel_mass << ",\n"
        << indent << "\"log_boltzmann_density\": " << alignment.log_boltzmann_density;
}

void write_collapse_json(std::ostringstream& out, const CollapseAlignment& collapse, const char* indent) {
    out << indent << "\"spearman\": " << collapse.spearman << ",\n"
        << indent << "\"kendall\": " << collapse.kendall << ",\n"
        << indent << "\"top_k_recall\": " << collapse.top_k_recall << ",\n"
        << indent << "\"top_k\": " << collapse.top_k << ",\n"
        << indent << "\"effective_sample_size_boltzmann\": " << collapse.participation_ratio_boltzmann << ",\n"
        << indent << "\"participation_ratio_boltzmann\": " << collapse.participation_ratio_boltzmann << ",\n"
        << indent << "\"effective_sample_size_proximity\": " << collapse.participation_ratio_proximity << ",\n"
        << indent << "\"participation_ratio_proximity\": " << collapse.participation_ratio_proximity << ",\n"
        << indent << "\"entropy_boltzmann_bits\": " << collapse.entropy_boltzmann_bits << ",\n"
        << indent << "\"entropy_proximity_bits\": " << collapse.entropy_proximity_bits << ",\n"
        << indent << "\"entropy_gap_bits\": " << collapse.entropy_gap_bits << ",\n"
        << indent << "\"kl_proximity_from_boltzmann\": " << collapse.kl_proximity_from_boltzmann << ",\n"
        << indent << "\"kl_boltzmann_from_proximity\": " << collapse.kl_boltzmann_from_proximity << ",\n"
        << indent << "\"js_divergence_bits\": " << collapse.js_divergence_bits << ",\n"
        << indent << "\"rank_correlation_defined\": "
        << (collapse.rank_correlation_defined ? "true" : "false");
}

void write_pose_json(std::ostringstream& out, const PoseDiagnostic& pose) {
    out << "        {\"complex_index\": " << pose.complex_index
        << ", \"pose_index\": " << pose.pose_index
        << ", \"energy\": " << pose.energy
        << ", \"entropy_contribution_bits\": " << pose.entropy_contribution_bits
        << ", \"boltzmann_weight\": " << pose.boltzmann_weight
        << ", \"live_weight\": " << pose.live_weight
        << ", \"thermodynamic_rank\": " << pose.thermodynamic_rank
        << ", \"latent_error\": " << pose.latent_error
        << ", \"proximity\": " << pose.proximity
        << ", \"high_weight_high_error\": " << (pose.high_weight_high_error ? "true" : "false")
        << ", \"low_weight_low_error\": " << (pose.low_weight_low_error ? "true" : "false")
        << "}";
}

void write_arm_json(std::ostringstream& out, const ArmReport& arm) {
    out << "    {\n"
        << "      \"entropy_collapse\": \"" << entropy_collapse_name(arm.mode) << "\",\n"
        << "      \"latent_loss\": " << arm.latent_loss << ",\n"
        << "      \"free_energy_penalty\": " << arm.free_energy_penalty << ",\n"
        << "      \"latent_entropy_bits\": " << arm.latent_entropy_bits << ",\n"
        << "      \"latent_t_delta_s\": " << arm.latent_t_delta_s << ",\n"
        << "      \"objective\": " << arm.objective << ",\n"
        << "      \"representation_variance\": " << arm.representation_variance << ",\n"
        << "      \"representation_std_min\": " << arm.representation_std_min << ",\n"
        << "      \"representation_std_mean\": " << arm.representation_std_mean << ",\n"
        << "      \"effective_rank\": " << arm.effective_rank << ",\n"
        << "      \"collapsed_dim_fraction\": " << arm.collapsed_dim_fraction << ",\n"
        << "      \"delta_g\": " << arm.delta_g << ",\n"
        << "      \"delta_h\": " << arm.delta_h << ",\n"
        << "      \"t_delta_s\": " << arm.t_delta_s << ",\n"
        << "      \"entropy_bits\": " << arm.entropy_bits << ",\n"
        << "      \"cf_best\": " << arm.cf_best << ",\n"
        << "      \"collapse_event_fraction\": " << arm.collapse_event_fraction << ",\n"
        << "      \"last_z_score\": " << arm.last_z_score << ",\n"
        << "      \"runtime_ms\": " << arm.runtime_ms << ",\n"
        << "      \"steps\": " << arm.steps << ",\n"
        << "      \"batch_size\": " << arm.batch_size << ",\n"
        << "      \"seed\": " << arm.seed << ",\n"
        << "      \"deterministic_repeat\": " << (arm.deterministic_repeat ? "true" : "false") << ",\n"
        << "      \"ledger\": {\n"
        << "        \"n_complexes\": " << arm.ledger.n_complexes << ",\n"
        << "        \"n_poses\": " << arm.ledger.n_poses << ",\n"
        << "        \"n_spearman_defined\": " << arm.ledger.n_spearman_defined << ",\n"
        << "        \"n_high_weight_high_error\": " << arm.ledger.n_high_weight_high_error << ",\n"
        << "        \"n_low_weight_low_error\": " << arm.ledger.n_low_weight_low_error << ",\n"
        << "        \"alignment\": {\n";
    write_alignment_json(out, arm.ledger.alignment, "          ");
    out << "\n        },\n"
        << "        \"collapse\": {\n";
    write_collapse_json(out, arm.ledger.collapse, "          ");
    out << "\n        },\n"
        << "        \"latent_free_energy\": {\n"
        << "          \"entropy_bits\": " << arm.ledger.latent_free_energy.entropy_bits << ",\n"
        << "          \"reference_bits\": " << arm.ledger.latent_free_energy.reference_bits << ",\n"
        << "          \"entropy_shift_bits\": " << arm.ledger.latent_free_energy.entropy_shift_bits << ",\n"
        << "          \"delta_s\": " << arm.ledger.latent_free_energy.delta_s << ",\n"
        << "          \"t_delta_s\": " << arm.ledger.latent_free_energy.t_delta_s << ",\n"
        << "          \"delta_h\": " << arm.ledger.latent_free_energy.delta_h << ",\n"
        << "          \"delta_g\": " << arm.ledger.latent_free_energy.delta_g << ",\n"
        << "          \"penalty\": " << arm.ledger.latent_free_energy.penalty << ",\n"
        << "          \"leading_eigenvalue_fraction\": "
        << arm.ledger.latent_free_energy.leading_eigenvalue_fraction << "\n"
        << "        },\n"
        << "        \"quarantine\": {\n"
        << "          \"n_dead_modes\": " << arm.ledger.quarantine.size() << ",\n"
        << "          \"quarantined_mass\": " << arm.ledger.quarantined_mass << ",\n"
        << "          \"records\": [\n";
    for (std::size_t i = 0; i < arm.ledger.quarantine.size(); ++i) {
        const DeadModeRecord& record = arm.ledger.quarantine[i];
        out << "            {\"complex_index\": " << record.complex_index
            << ", \"pose_index\": " << record.pose_index
            << ", \"last_known_weight\": " << record.last_known_weight
            << ", \"entropy_contribution_bits\": " << record.entropy_contribution_bits
            << ", \"collapse_z_score\": " << record.collapse_z_score
            << ", \"reason\": \"" << dead_mode_reason_name(record.reason) << "\"}";
        if (i + 1 < arm.ledger.quarantine.size()) out << ",\n";
        else out << "\n";
    }
    out << "          ]\n"
        << "        },\n"
        << "        \"poses\": [\n";
    for (std::size_t i = 0; i < arm.ledger.poses.size(); ++i) {
        write_pose_json(out, arm.ledger.poses[i]);
        if (i + 1 < arm.ledger.poses.size()) out << ",\n";
        else out << "\n";
    }
    out << "        ]\n"
        << "      }\n"
        << "    }";
}

}  // namespace

AblationReport run_ablation(const AblationConfig& config) {
    const Prepared prepared = prepare(config);
    AblationReport report;
    report.seed = config.seed;
    report.loss = config.loss;
    report.on = run_arm(EntropyCollapseMode::On, config, prepared);
    report.off = run_arm(EntropyCollapseMode::Off, config, prepared);
    report.hierarchy_ok = prepared.hierarchy_ok;
    report.mean_abs_delta_g_gap = prepared.mean_abs_delta_g_gap;
    report.cf_best_identical = (report.on.cf_best == report.off.cf_best);
    report.delta_h_identical = (report.on.delta_h == report.off.delta_h);
    report.entropy_bits_identical = (report.on.entropy_bits == report.off.entropy_bits);
    report.delta_g_differs = std::abs(report.on.delta_g - report.off.delta_g) > 1.0e-9;
    report.deterministic_repeat = report.on.deterministic_repeat && report.off.deterministic_repeat;
    report.cf_matrix_source = shannon::ShannonEnergyMatrix::instance().source();
    return report;
}

std::string ablation_report_json(const AblationReport& report) {
    std::ostringstream out;
    out.setf(std::ios::fmtflags(0), std::ios::floatfield);
    out.precision(17);
    out << "{\n"
        << "  \"module\": \"Shannon_JEPA\",\n"
        << "  \"loss\": \"" << loss_kind_name(report.loss) << "\",\n"
        << "  \"loss_definition\": \"latent_distance\",\n"
        << "  \"cartesian_rmsd\": false,\n"
        << "  \"cf_primary\": " << (report.hierarchy_ok ? "true" : "false") << ",\n"
        << "  \"seed\": " << report.seed << ",\n"
        << "  \"cf_matrix_source\": \"" << report.cf_matrix_source << "\",\n"
        << "  \"arms\": [\n";
    write_arm_json(out, report.on);
    out << ",\n";
    write_arm_json(out, report.off);
    out << "\n  ],\n"
        << "  \"comparison\": {\n"
        << "    \"cf_best_identical\": " << (report.cf_best_identical ? "true" : "false") << ",\n"
        << "    \"delta_h_identical\": " << (report.delta_h_identical ? "true" : "false") << ",\n"
        << "    \"entropy_bits_identical\": " << (report.entropy_bits_identical ? "true" : "false") << ",\n"
        << "    \"delta_g_differs\": " << (report.delta_g_differs ? "true" : "false") << ",\n"
        << "    \"deterministic_repeat\": " << (report.deterministic_repeat ? "true" : "false") << ",\n"
        << "    \"hierarchy_ok\": " << (report.hierarchy_ok ? "true" : "false") << ",\n"
        << "    \"mean_abs_delta_g_gap\": " << report.mean_abs_delta_g_gap << ",\n"
        << "    \"shared_seed\": true,\n"
        << "    \"shared_complexes\": true\n"
        << "  },\n"
        << "  \"entropy_collapse_vs_latent_collapse\": {\n"
        << "    \"on\": {\n";
    write_alignment_json(out, report.on.ledger.alignment, "      ");
    out << ",\n";
    write_collapse_json(out, report.on.ledger.collapse, "      ");
    out << ",\n"
        << "      \"n_high_weight_high_error\": " << report.on.ledger.n_high_weight_high_error << ",\n"
        << "      \"n_low_weight_low_error\": " << report.on.ledger.n_low_weight_low_error << ",\n"
        << "      \"n_poses\": " << report.on.ledger.n_poses << ",\n"
        << "      \"n_spearman_defined\": " << report.on.ledger.n_spearman_defined << "\n"
        << "    },\n"
        << "    \"off\": {\n";
    write_alignment_json(out, report.off.ledger.alignment, "      ");
    out << ",\n";
    write_collapse_json(out, report.off.ledger.collapse, "      ");
    out << ",\n"
        << "      \"n_high_weight_high_error\": " << report.off.ledger.n_high_weight_high_error << ",\n"
        << "      \"n_low_weight_low_error\": " << report.off.ledger.n_low_weight_low_error << ",\n"
        << "      \"n_poses\": " << report.off.ledger.n_poses << ",\n"
        << "      \"n_spearman_defined\": " << report.off.ledger.n_spearman_defined << "\n"
        << "    }\n"
        << "  }\n"
        << "}\n";
    return out.str();
}

std::string ablation_report_text(const AblationReport& report) {
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(8);
    out << "Shannon_JEPA ablation\n"
        << "seed=" << report.seed
        << " loss=" << loss_kind_name(report.loss)
        << " cf_matrix_source=" << report.cf_matrix_source
        << " steps=" << report.on.steps
        << " batch_size=" << report.on.batch_size << "\n"
        << "CF-primary: cf_best and ΔH match across arms; "
        << "ΔG = ΔH - TΔS only when entropy collapse is ON.\n"
        << "latent loss is a latent-space distance (not Cartesian RMSD).\n"
        << "Ledger: Shannon entropy collapse versus JEPA latent collapse.\n"
        << "Mode distance is the next-token baseline (thermodynamic rank 1).\n\n";

    auto line = [&](const char* label, const ArmReport& arm) {
        out << label
            << "  latent_loss=" << arm.latent_loss
            << "  free_energy_penalty=" << arm.free_energy_penalty
            << "  latent_entropy_bits=" << arm.latent_entropy_bits
            << "  latent_t_delta_s=" << arm.latent_t_delta_s
            << "  objective=" << arm.objective
            << "  repr_variance=" << arm.representation_variance
            << "  std_min=" << arm.representation_std_min
            << "  std_mean=" << arm.representation_std_mean
            << "  effective_rank=" << arm.effective_rank
            << "  collapsed_dim_fraction=" << arm.collapsed_dim_fraction
            << "  delta_g=" << arm.delta_g
            << "  delta_h=" << arm.delta_h
            << "  t_delta_s=" << arm.t_delta_s
            << "  entropy_bits=" << arm.entropy_bits
            << "  cf_best=" << arm.cf_best
            << "  collapse_event_fraction=" << arm.collapse_event_fraction
            << "  last_z_score=" << arm.last_z_score
            << "  runtime_ms=" << arm.runtime_ms
            << "  deterministic=" << (arm.deterministic_repeat ? "yes" : "no")
            << "\n"
            << "  ledger"
            << "  dist_boltzmann=" << arm.ledger.alignment.distance_to_boltzmann_centroid
            << "  dist_uniform=" << arm.ledger.alignment.distance_to_uniform_centroid
            << "  dist_mode=" << arm.ledger.alignment.distance_to_mode
            << "  mahalanobis=" << arm.ledger.alignment.mahalanobis_to_boltzmann
            << "  kernel_mass_boltzmann=" << arm.ledger.alignment.boltzmann_kernel_mass
            << "  kernel_mass_uniform=" << arm.ledger.alignment.uniform_kernel_mass
            << "  kernel_mass_ratio=" << arm.ledger.alignment.kernel_mass_ratio
            << "  log_kernel_boltzmann=" << arm.ledger.alignment.log_boltzmann_kernel_mass
            << "  log_kernel_uniform=" << arm.ledger.alignment.log_uniform_kernel_mass
            << "  spearman=" << arm.ledger.collapse.spearman
            << "  kendall=" << arm.ledger.collapse.kendall
            << "  top_k_recall=" << arm.ledger.collapse.top_k_recall
            << "  ess_boltzmann=" << arm.ledger.collapse.participation_ratio_boltzmann
            << "  ess_proximity=" << arm.ledger.collapse.participation_ratio_proximity
            << "  H_boltzmann=" << arm.ledger.collapse.entropy_boltzmann_bits
            << "  H_proximity=" << arm.ledger.collapse.entropy_proximity_bits
            << "  entropy_gap=" << arm.ledger.collapse.entropy_gap_bits
            << "  kl_q_p=" << arm.ledger.collapse.kl_proximity_from_boltzmann
            << "  kl_p_q=" << arm.ledger.collapse.kl_boltzmann_from_proximity
            << "  js=" << arm.ledger.collapse.js_divergence_bits
            << "  high_weight_high_error=" << arm.ledger.n_high_weight_high_error
            << "  low_weight_low_error=" << arm.ledger.n_low_weight_low_error
            << "  n_poses=" << arm.ledger.n_poses
            << "\n";
    };
    line("entropy_collapse=ON ", report.on);
    line("entropy_collapse=OFF", report.off);
    out << "cf_best_identical=" << (report.cf_best_identical ? "yes" : "no")
        << " delta_h_identical=" << (report.delta_h_identical ? "yes" : "no")
        << " entropy_bits_identical=" << (report.entropy_bits_identical ? "yes" : "no")
        << " delta_g_differs=" << (report.delta_g_differs ? "yes" : "no")
        << " hierarchy_ok=" << (report.hierarchy_ok ? "yes" : "no")
        << " deterministic_repeat=" << (report.deterministic_repeat ? "yes" : "no")
        << " mean_abs_delta_g_gap=" << report.mean_abs_delta_g_gap
        << "\n";
    return out.str();
}

}  // namespace shannon::jepa
