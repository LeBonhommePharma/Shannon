// test_shannon_jepa.cpp — Shannon_JEPA unit, numerical-gradient, collapse, ablation
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include <gtest/gtest.h>

#include "energy_matrix.h"
#include "shannon/collapse_detector.hpp"
#include "shannon/entropy.hpp"
#include "shannon/handrail.hpp"
#include "shannon/jepa.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace shannon::jepa;

namespace {

std::vector<double> sorted_copy(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values;
}

FeatureBatch constant_batch(std::vector<double>& context,
                            std::vector<double>& target,
                            std::vector<double>& condition,
                            std::size_t batch,
                            double context_value,
                            double target_value) {
    context.assign(batch * kFeatureDim, context_value);
    target.assign(batch * kFeatureDim, target_value);
    condition.assign(batch * kConditionDim, 0.0);
    for (std::size_t b = 0; b < batch; ++b) {
        condition[b * kConditionDim] = 298.0 / kReferenceTemperatureK;
        condition[b * kConditionDim + 1] = 1.0;
    }
    FeatureBatch view;
    view.context = context.data();
    view.target = target.data();
    view.condition = condition.data();
    view.batch = batch;
    return view;
}

double central_difference(double& slot, const std::function<double()>& loss) {
    constexpr double kEps = 1.0e-6;
    const double saved = slot;
    slot = saved + kEps;
    const double high = loss();
    slot = saved - kEps;
    const double low = loss();
    slot = saved;
    return (high - low) / (2.0 * kEps);
}

}  // namespace

TEST(JepaMath, JacobiKnownSpectra) {
    std::vector<double> evals;
    jacobi_eigenvalues({2.0, 1.0, 1.0, 2.0}, 2, evals);
    evals = sorted_copy(std::move(evals));
    ASSERT_EQ(evals.size(), 2u);
    EXPECT_NEAR(evals[0], 1.0, 1e-12);
    EXPECT_NEAR(evals[1], 3.0, 1e-12);

    jacobi_eigenvalues({1.0, 2.0, 0.0, 2.0, 1.0, 0.0, 0.0, 0.0, 3.0}, 3, evals);
    evals = sorted_copy(std::move(evals));
    ASSERT_EQ(evals.size(), 3u);
    EXPECT_NEAR(evals[0], -1.0, 1e-10);
    EXPECT_NEAR(evals[1], 3.0, 1e-10);
    EXPECT_NEAR(evals[2], 3.0, 1e-10);

    const std::vector<double> dense{4.0, 1.0, 2.0, 1.0, 3.0, 1.0, 2.0, 1.0, 5.0};
    jacobi_eigenvalues(dense, 3, evals);
    double trace = 0.0;
    for (double value : evals) trace += value;
    EXPECT_NEAR(trace, 12.0, 1e-9);
}

TEST(JepaMath, SmoothL1ValueAndGradient) {
    const double pred[] = {0.5, 2.0};
    const double target[] = {0.0, 0.0};
    double d_pred[2] = {};
    double d_target[2] = {};
    const double loss = latent_distance(
        LossKind::SmoothL1, pred, target, 1, 2, 1.0, d_pred, d_target);
    // element 0: 0.5 * 0.25 / 1 = 0.125; element 1: 2 - 0.5 = 1.5; mean = 0.8125
    EXPECT_NEAR(loss, 0.8125, 1e-15);
    EXPECT_NEAR(d_pred[0], 0.5 / 2.0, 1e-15);
    EXPECT_NEAR(d_pred[1], 1.0 / 2.0, 1e-15);
    EXPECT_NEAR(d_target[0], -d_pred[0], 1e-15);
    EXPECT_NEAR(d_target[1], -d_pred[1], 1e-15);

    double slot_pred[2] = {0.5, 2.0};
    for (int i = 0; i < 2; ++i) {
        const double numeric = central_difference(slot_pred[i], [&]() {
            return latent_distance(LossKind::SmoothL1, slot_pred, target, 1, 2, 1.0, nullptr, nullptr);
        });
        double analytic[2] = {};
        latent_distance(LossKind::SmoothL1, slot_pred, target, 1, 2, 1.0, analytic, nullptr);
        EXPECT_NEAR(numeric, analytic[i], 1e-8);
    }
}

TEST(JepaMath, L2AndNormalizedGradientsMatchFiniteDifference) {
    const double pred0[] = {0.2, -0.4, 0.7};
    const double target[] = {0.1, 0.3, -0.2};
    double pred[3] = {0.2, -0.4, 0.7};
    double analytic[3] = {};
    latent_distance(LossKind::L2, pred, target, 1, 3, 1.0, analytic, nullptr);
    for (int i = 0; i < 3; ++i) {
        const double numeric = central_difference(pred[i], [&]() {
            return latent_distance(LossKind::L2, pred, target, 1, 3, 1.0, nullptr, nullptr);
        });
        EXPECT_NEAR(numeric, analytic[i], 1e-8);
    }

    double pred_n[3] = {0.2, -0.4, 0.7};
    double analytic_n[3] = {};
    latent_distance(LossKind::NormalizedL2, pred_n, target, 1, 3, 1.0, analytic_n, nullptr);
    for (int i = 0; i < 3; ++i) {
        const double numeric = central_difference(pred_n[i], [&]() {
            return latent_distance(LossKind::NormalizedL2, pred_n, target, 1, 3, 1.0, nullptr, nullptr);
        });
        EXPECT_NEAR(numeric, analytic_n[i], 1e-7);
    }
    const double identical = latent_distance(
        LossKind::NormalizedL2, pred0, pred0, 1, 3, 1.0, nullptr, nullptr);
    EXPECT_NEAR(identical, 0.0, 1e-15);
}

TEST(JepaMath, VariancePenaltyGradientAndDescent) {
    constexpr std::size_t kBatch = 4;
    constexpr std::size_t kDim = 3;
    SplitMix64 rng(7);
    std::vector<double> z(kBatch * kDim);
    for (double& value : z) value = 0.02 * rng.gaussian();
    const double gamma = 1.0;
    const double eps = 1.0e-6;
    std::vector<double> grad(z.size(), 0.0);
    accumulate_variance_penalty_grad(z.data(), kBatch, kDim, gamma, eps, 1.0, grad.data());
    for (std::size_t i = 0; i < z.size(); ++i) {
        const double numeric = central_difference(z[i], [&]() {
            return variance_penalty(z.data(), kBatch, kDim, gamma, eps);
        });
        EXPECT_NEAR(numeric, grad[i], 1e-7);
    }

    const double before = variance_penalty(z.data(), kBatch, kDim, gamma, eps);
    const double std_before = diagnose_representation(z.data(), kBatch, kDim).std_mean;
    for (int step = 0; step < 40; ++step) {
        std::fill(grad.begin(), grad.end(), 0.0);
        accumulate_variance_penalty_grad(z.data(), kBatch, kDim, gamma, eps, 1.0, grad.data());
        for (std::size_t i = 0; i < z.size(); ++i) z[i] -= 0.4 * grad[i];
    }
    const double after = variance_penalty(z.data(), kBatch, kDim, gamma, eps);
    const double std_after = diagnose_representation(z.data(), kBatch, kDim).std_mean;
    EXPECT_LT(after, before);
    EXPECT_GT(std_after, std_before);
}

TEST(JepaMath, EffectiveRankOfRankOneCloud) {
    constexpr std::size_t kBatch = 4;
    constexpr std::size_t kDim = 2;
    const double z[] = {
        1.0, 0.0,
        2.0, 0.0,
        3.0, 0.0,
        4.0, 0.0,
    };
    const RepresentationDiagnostics diag = diagnose_representation(z, kBatch, kDim);
    EXPECT_NEAR(diag.effective_rank, 1.0, 1e-8);
    EXPECT_GT(diag.variance_mean, 0.0);
    EXPECT_NEAR(diag.collapsed_dim_fraction, 0.5, 1e-15);
    EXPECT_LT(diag.std_min, kCollapsedStd);
}

TEST(JepaThermo, ContactWeightRoundTripAndCfSum) {
    EXPECT_DOUBLE_EQ(contact_weight(0.0), 1.0);
    const double distance = distance_for_contact_weight(0.85);
    EXPECT_NEAR(contact_weight(distance), 0.85, 1e-12);
    EXPECT_THROW((void)distance_for_contact_weight(0.0), std::invalid_argument);
    EXPECT_THROW((void)distance_for_contact_weight(1.1), std::invalid_argument);

    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    Pose pose;
    PoseContact first{3, 9, 0.0};
    PoseContact second{4, 12, 0.0};
    pose.contacts.push_back(first);
    pose.contacts.push_back(second);
    const double expected = matrix.energy(3, 9) + matrix.energy(4, 12);
    EXPECT_DOUBLE_EQ(pose_cf_energy(pose, matrix), expected);

    PoseContact far{3, 9, 50.0};
    Pose distant;
    distant.contacts.push_back(far);
    EXPECT_LT(std::abs(pose_cf_energy(distant, matrix)), std::abs(matrix.energy(3, 9)) * 1e-6);
}

TEST(JepaThermo, UniformAndPeakedEnsemblesObeyCfPrimaryHierarchy) {
    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    SyntheticConfig config;
    config.seed = 5;
    config.n_samples = 4;
    config.n_poses = 64;
    config.flat_prefix = 2;
    const std::vector<ComplexSample> samples = make_synthetic_complexes(config);
    ASSERT_EQ(samples.size(), 4u);

    const ThermoQuantities flat = evaluate_thermodynamics(samples[0], 298.0, matrix);
    EXPECT_NEAR(flat.entropy_bits, std::log2(64.0), 1e-10);
    EXPECT_NEAR(flat.uniform_entropy_bits, 6.0, 1e-15);
    EXPECT_NEAR(flat.entropy_shift_bits, 0.0, 1e-10);
    EXPECT_NEAR(flat.delta_h, flat.cf_best, 1e-9);
    ASSERT_EQ(flat.ledger.size(), flat.n_poses);
    double weight_sum = 0.0;
    double contribution_sum = 0.0;
    for (const PoseLedgerEntry& row : flat.ledger) {
        weight_sum += row.boltzmann_weight;
        contribution_sum += row.entropy_contribution_bits;
    }
    EXPECT_NEAR(weight_sum, 1.0, 1e-12);
    EXPECT_NEAR(contribution_sum, flat.entropy_bits, 1e-8);
    EXPECT_EQ(flat.ledger[flat.best_pose_index].thermodynamic_rank, 1u);
    EXPECT_NEAR(flat.t_delta_s, 0.0, 1e-10);
    EXPECT_DOUBLE_EQ(flat.delta_g_without_entropy, flat.delta_h);
    EXPECT_NEAR(flat.delta_g_with_entropy, flat.delta_h, 1e-10);
    EXPECT_DOUBLE_EQ(flat.cf_best, flat.pose_energies[flat.best_pose_index]);

    std::vector<double> logits(flat.pose_energies.size());
    const double kT = boltzmann_kT(298.0);
    for (std::size_t i = 0; i < logits.size(); ++i) logits[i] = -flat.pose_energies[i] / kT;
    EXPECT_NEAR(
        flat.entropy_bits,
        shannon::kernels::configurational_entropy_scalar(logits),
        0.0);

    const ThermoQuantities peaked = evaluate_thermodynamics(samples[3], 298.0, matrix);
    EXPECT_LT(peaked.entropy_bits, 0.05);
    EXPECT_LT(peaked.entropy_shift_bits, -3.2);
    EXPECT_LT(peaked.t_delta_s, 0.0);
    EXPECT_GT(peaked.delta_g_with_entropy, peaked.delta_g_without_entropy);
    EXPECT_DOUBLE_EQ(peaked.delta_g_without_entropy, peaked.delta_h);
    EXPECT_DOUBLE_EQ(peaked.delta_g_with_entropy, peaked.delta_h - peaked.t_delta_s);
    EXPECT_EQ(peaked.best_pose_index, 0u);
    ASSERT_EQ(peaked.ledger.size(), peaked.n_poses);
    EXPECT_EQ(peaked.ledger[0].thermodynamic_rank, 1u);
    EXPECT_GT(peaked.ledger[0].boltzmann_weight, peaked.ledger[1].boltzmann_weight);
    double peaked_weight = 0.0;
    double peaked_contribution = 0.0;
    for (const PoseLedgerEntry& row : peaked.ledger) {
        peaked_weight += row.boltzmann_weight;
        peaked_contribution += row.entropy_contribution_bits;
    }
    EXPECT_NEAR(peaked_weight, 1.0, 1e-12);
    EXPECT_NEAR(peaked_contribution, peaked.entropy_bits, 1e-6);
    double cf_min = peaked.pose_energies[0];
    for (double energy : peaked.pose_energies) cf_min = std::min(cf_min, energy);
    EXPECT_DOUBLE_EQ(peaked.cf_best, cf_min);
    // Entropy does not reorder CF: the lowest CF pose stays the primary score
    // even though the ensemble entropy has collapsed.
    EXPECT_LT(peaked.pose_energies[0], peaked.pose_energies[1]);

    EXPECT_THROW(evaluate_thermodynamics(samples[0], 0.0, matrix), std::invalid_argument);
    EXPECT_THROW((void)boltzmann_kT(-10.0), std::invalid_argument);
}

TEST(JepaThermo, EntropySwitchGatesTargetChannelsOnly) {
    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    SyntheticConfig config;
    config.n_samples = 1;
    config.n_poses = 8;
    config.flat_prefix = 0;
    const ComplexSample sample = make_synthetic_complexes(config).front();
    const ThermoQuantities thermo = evaluate_thermodynamics(sample, 298.0, matrix);
    CollapseSnapshot collapse;
    collapse.entropy_bits = thermo.entropy_bits;
    collapse.delta = -4.0;
    collapse.z_score = -2.0;
    collapse.collapsed = true;

    std::vector<double> context_on(kFeatureDim), target_on(kFeatureDim);
    std::vector<double> context_off(kFeatureDim), target_off(kFeatureDim);
    encode_view(sample, thermo, collapse, EntropyCollapseMode::On, 298.0, false, context_on.data());
    encode_view(sample, thermo, collapse, EntropyCollapseMode::On, 298.0, true, target_on.data());
    encode_view(sample, thermo, collapse, EntropyCollapseMode::Off, 298.0, false, context_off.data());
    encode_view(sample, thermo, collapse, EntropyCollapseMode::Off, 298.0, true, target_off.data());

    for (std::size_t i = kIdxCfBest; i <= kIdxCollapsed; ++i) {
        EXPECT_DOUBLE_EQ(context_on[i], 0.0) << i;
        EXPECT_DOUBLE_EQ(context_off[i], 0.0) << i;
    }
    EXPECT_DOUBLE_EQ(context_on[kIdxEntropySwitch], 1.0);
    EXPECT_DOUBLE_EQ(context_off[kIdxEntropySwitch], 0.0);
    for (std::size_t i = 0; i < kIdxEntropySwitch; ++i) {
        EXPECT_DOUBLE_EQ(context_on[i], context_off[i]) << i;
    }
    for (std::size_t i = 0; i < kIdxEntropyBits; ++i) {
        EXPECT_DOUBLE_EQ(target_on[i], target_off[i]) << i;
    }
    for (std::size_t i = kIdxEntropyBits; i <= kIdxCollapsed; ++i) {
        EXPECT_DOUBLE_EQ(target_off[i], 0.0) << i;
    }
    EXPECT_NEAR(target_on[kIdxEntropyBits], scaled_entropy_bits(thermo.entropy_bits), 0.0);
    EXPECT_DOUBLE_EQ(target_on[kIdxTDeltaS], thermo.t_delta_s);
    EXPECT_DOUBLE_EQ(target_on[kIdxCollapseDelta], -4.0);
    EXPECT_DOUBLE_EQ(target_on[kIdxCollapsed], 1.0);
    EXPECT_NEAR(target_on[kIdxCfBest], squash_energy(thermo.cf_best), 0.0);
}

TEST(JepaModel, InitIsDeterministicAndTargetCopiesContext) {
    JepaHyperparams hyperparams;
    ShannonJepa first(hyperparams, 11);
    ShannonJepa second(hyperparams, 11);
    ShannonJepa other(hyperparams, 12);
    ASSERT_EQ(first.context_param_count(), first.target_param_count());
    bool seed_differs = false;
    for (std::size_t i = 0; i < first.context_param_count(); ++i) {
        EXPECT_DOUBLE_EQ(first.context_param(i), second.context_param(i));
        EXPECT_DOUBLE_EQ(first.context_param(i), first.target_param(i));
        if (first.context_param(i) != other.context_param(i)) seed_differs = true;
    }
    EXPECT_TRUE(seed_differs);

    const auto linear = [](std::size_t in, std::size_t out) { return (in + 1) * out; };
    const std::size_t encoder = linear(kFeatureDim, kHiddenDim) + linear(kHiddenDim, kLatentDim);
    const std::size_t predictor = linear(kPredictorIn, kHiddenDim) + linear(kHiddenDim, kLatentDim);
    EXPECT_EQ(first.context_param_count(), encoder);
    EXPECT_EQ(first.predictor_param_count(), predictor);
}

TEST(JepaModel, LinearForwardAndBackwardMatchFiniteDifference) {
    SplitMix64 rng(1);
    Linear layer(2, 1, rng);
    layer.set_param(0, 0.2);
    layer.set_param(1, -0.3);
    layer.set_param(2, 0.1);
    const double input[] = {1.0, 2.0};
    double output = 0.0;
    layer.forward(input, 1, &output);
    EXPECT_NEAR(output, 0.2 * 1.0 + -0.3 * 2.0 + 0.1, 1e-15);

    const double target = 0.0;
    auto loss_of = [&]() {
        double y = 0.0;
        layer.forward(input, 1, &y);
        return latent_distance(LossKind::SmoothL1, &y, &target, 1, 1, 1.0, nullptr, nullptr);
    };
    layer.zero_grad();
    layer.forward_train(input, 1, &output);
    double d_output = 0.0;
    latent_distance(LossKind::SmoothL1, &output, &target, 1, 1, 1.0, &d_output, nullptr);
    layer.backward(&d_output, 1, nullptr);
    for (std::size_t i = 0; i < layer.param_count(); ++i) {
        double slot = layer.param(i);
        const double numeric = central_difference(slot, [&]() {
            layer.set_param(i, slot);
            return loss_of();
        });
        layer.set_param(i, slot);
        EXPECT_NEAR(numeric, layer.param_grad(i), 1e-7) << i;
    }
}

TEST(JepaModel, StopGradientZerosTargetGradAndContextGradMatches) {
    JepaHyperparams hyperparams;
    hyperparams.smooth_l1_beta = 100.0;
    ShannonJepa model(hyperparams, 21);
    std::vector<double> context, target, condition;
    const FeatureBatch batch = constant_batch(context, target, condition, 4, 0.25, -0.15);
    StepSwitches switches;
    switches.apply_free_energy = false;
    switches.apply_ema = false;
    const StepResult result = model.step(batch, switches, false);
    EXPECT_FALSE(result.updated);
    EXPECT_GT(result.grad_norm, 0.0);
    EXPECT_NEAR(result.objective, result.latent_loss, 1e-15);

    for (std::size_t i = 0; i < model.target_param_count(); ++i) {
        EXPECT_DOUBLE_EQ(model.target_param_grad(i), 0.0);
    }

    std::size_t context_index = 0;
    double context_grad = 0.0;
    for (std::size_t i = 0; i < 48; ++i) {
        const double magnitude = std::abs(model.context_param_grad(i));
        if (magnitude > context_grad) {
            context_grad = magnitude;
            context_index = i;
        }
    }
    EXPECT_GT(context_grad, 1e-8);
    double saved = model.context_param(context_index);
    const double numeric_context = central_difference(saved, [&]() {
        model.set_context_param(context_index, saved);
        return model.evaluate(batch).latent_loss;
    });
    model.set_context_param(context_index, saved);
    EXPECT_NEAR(numeric_context, model.context_param_grad(context_index), 1e-6);

    std::size_t predictor_index = 0;
    double predictor_grad = 0.0;
    for (std::size_t i = 0; i < std::min<std::size_t>(48, model.predictor_param_count()); ++i) {
        const double magnitude = std::abs(model.predictor_param_grad(i));
        if (magnitude > predictor_grad) {
            predictor_grad = magnitude;
            predictor_index = i;
        }
    }
    EXPECT_GT(predictor_grad, 1e-8);
    double saved_predictor = model.predictor_param(predictor_index);
    const double numeric_predictor = central_difference(saved_predictor, [&]() {
        model.set_predictor_param(predictor_index, saved_predictor);
        return model.evaluate(batch).latent_loss;
    });
    model.set_predictor_param(predictor_index, saved_predictor);
    EXPECT_NEAR(numeric_predictor, model.predictor_param_grad(predictor_index), 1e-6);

    double saved_target = model.target_param(0);
    const double numeric_target = central_difference(saved_target, [&]() {
        model.set_target_param(0, saved_target);
        return model.evaluate(batch).latent_loss;
    });
    model.set_target_param(0, saved_target);
    EXPECT_GT(std::abs(numeric_target), 1e-8);
    EXPECT_DOUBLE_EQ(model.target_param_grad(0), 0.0);
}

TEST(JepaModel, TargetGradientFlowsWhenStopGradientIsOff) {
    JepaHyperparams hyperparams;
    hyperparams.smooth_l1_beta = 100.0;
    hyperparams.loss = LossKind::L2;
    ShannonJepa model(hyperparams, 33);
    std::vector<double> context, target, condition;
    const FeatureBatch batch = constant_batch(context, target, condition, 4, 0.3, -0.2);
    StepSwitches switches;
    switches.stop_gradient = false;
    switches.apply_ema = false;
    switches.apply_free_energy = false;
    switches.update_predictor = true;
    const StepResult result = model.step(batch, switches, false);
    EXPECT_FALSE(result.updated);
    double largest = 0.0;
    std::size_t index = 0;
    for (std::size_t i = 0; i < 32; ++i) {
        const double magnitude = std::abs(model.target_param_grad(i));
        if (magnitude > largest) {
            largest = magnitude;
            index = i;
        }
    }
    EXPECT_GT(largest, 1e-8);
    double saved = model.target_param(index);
    const double numeric = central_difference(saved, [&]() {
        model.set_target_param(index, saved);
        return model.evaluate(batch).latent_loss;
    });
    model.set_target_param(index, saved);
    EXPECT_NEAR(numeric, model.target_param_grad(index), 1e-6);
}

TEST(JepaModel, EmaTracksContextAfterAnUpdate) {
    const shannon::ShannonEnergyMatrix& matrix = shannon::ShannonEnergyMatrix::instance();
    SyntheticConfig config;
    config.seed = 9;
    config.n_samples = 4;
    config.n_poses = 8;
    config.flat_prefix = 2;
    const std::vector<ComplexSample> samples = make_synthetic_complexes(config);
    std::vector<ThermoQuantities> thermo;
    std::vector<CollapseSnapshot> collapse(samples.size());
    for (const ComplexSample& sample : samples) {
        thermo.push_back(evaluate_thermodynamics(sample, 298.0, matrix));
    }

    JepaHyperparams hyperparams;
    hyperparams.learning_rate = 1.0e-2;
    hyperparams.mode = EntropyCollapseMode::On;
    hyperparams.ema_decay = 0.8;
    ShannonJepa model(hyperparams, 4);
    std::vector<double> context_before(model.context_param_count());
    std::vector<double> target_before(model.target_param_count());
    for (std::size_t i = 0; i < context_before.size(); ++i) {
        context_before[i] = model.context_param(i);
        target_before[i] = model.target_param(i);
        ASSERT_DOUBLE_EQ(context_before[i], target_before[i]);
    }
    const StepResult step = model.train_batch(samples, thermo, collapse, true);
    EXPECT_TRUE(step.updated);
    EXPECT_EQ(model.update_count(), 1u);
    for (std::size_t i = 0; i < context_before.size(); ++i) {
        const double expected = hyperparams.ema_decay * target_before[i] +
            (1.0 - hyperparams.ema_decay) * model.context_param(i);
        EXPECT_NEAR(model.target_param(i), expected, 1e-12) << i;
    }
    bool context_moved = false;
    for (std::size_t i = 0; i < context_before.size(); ++i) {
        if (model.context_param(i) != context_before[i]) context_moved = true;
    }
    EXPECT_TRUE(context_moved);
}

TEST(JepaModel, EmptyBatchDoesNotUpdateAndInvalidSharedSwitchesThrow) {
    ShannonJepa model({}, 1);
    const double before = model.context_param(0);
    FeatureBatch empty;
    const StepResult result = model.step(empty, {}, false);
    EXPECT_EQ(result.batch_size, 0u);
    EXPECT_FALSE(result.updated);
    EXPECT_DOUBLE_EQ(result.latent_loss, 0.0);
    EXPECT_DOUBLE_EQ(model.context_param(0), before);

    std::vector<double> context, target, condition;
    const FeatureBatch batch = constant_batch(context, target, condition, 2, 0.1, 0.2);
    StepSwitches bad;
    bad.shared_encoder = true;
    bad.stop_gradient = true;
    EXPECT_THROW(model.step(batch, bad, false), std::invalid_argument);
}

TEST(JepaModel, TrainingLowersLatentDistanceOnAFixedBatch) {
    std::vector<double> context, target, condition;
    const FeatureBatch batch = constant_batch(context, target, condition, 8, 0.2, -0.4);
    JepaHyperparams hyperparams;
    hyperparams.learning_rate = 5.0e-3;
    hyperparams.smooth_l1_beta = 1.0;
    ShannonJepa model(hyperparams, 6);
    const double initial = model.evaluate(batch).latent_loss;
    StepSwitches switches;
    double last = initial;
    for (int step = 0; step < 40; ++step) {
        last = model.step(batch, switches, true).latent_loss;
    }
    const double trained = model.evaluate(batch).latent_loss;
    EXPECT_LT(trained, initial);
    EXPECT_LT(last, initial);
}

TEST(JepaModel, FreeEnergyFloorResistsConstantLatents) {
    // Every target row is the same vector, so a symmetric encoder (gradients
    // through both views, no stop-gradient, no EMA, no free-energy floor)
    // can drive the whole batch to one latent. JEPA's stop-gradient, EMA
    // target, and −TΔS floor refuse that solution.
    constexpr std::size_t kBatch = 8;
    std::vector<double> context(kBatch * kFeatureDim, 0.0);
    std::vector<double> target(kBatch * kFeatureDim, 0.0);
    std::vector<double> condition(kBatch * kConditionDim, 0.0);
    SplitMix64 rng(15);
    for (double& value : context) value = 0.5 * rng.gaussian();
    std::vector<double> shared_target(kFeatureDim, 0.0);
    for (double& value : shared_target) value = 0.5 * rng.gaussian();
    for (std::size_t b = 0; b < kBatch; ++b) {
        for (std::size_t i = 0; i < kFeatureDim; ++i) {
            target[b * kFeatureDim + i] = shared_target[i];
        }
        condition[b * kConditionDim] = 1.0;
    }
    FeatureBatch batch;
    batch.context = context.data();
    batch.target = target.data();
    batch.condition = condition.data();
    batch.batch = kBatch;

    JepaHyperparams shared_hp;
    shared_hp.learning_rate = 0.05;
    ShannonJepa shared_model(shared_hp, 4);
    StepSwitches shared_switches;
    shared_switches.shared_encoder = true;
    shared_switches.stop_gradient = false;
    shared_switches.apply_ema = false;
    shared_switches.update_predictor = false;
    shared_switches.apply_free_energy = false;
    for (int step = 0; step < 100; ++step) shared_model.step(batch, shared_switches, true);
    const RepresentationDiagnostics shared_diag =
        shared_model.encoder_diagnostics(context.data(), kBatch, false);
    std::vector<double> shared_latents(kBatch * kLatentDim, 0.0);
    shared_model.encode_context_latents(context.data(), kBatch, shared_latents.data());
    const LatentFreeEnergy shared_floor =
        latent_free_energy(shared_latents.data(), nullptr, kBatch, kLatentDim, shared_hp.temperature_K);

    JepaHyperparams jepa_hp;
    jepa_hp.learning_rate = 1.0e-2;
    jepa_hp.ema_decay = 0.99;
    ShannonJepa jepa_model(jepa_hp, 4);
    StepSwitches jepa_switches;
    StepResult last{};
    for (int step = 0; step < 100; ++step) last = jepa_model.step(batch, jepa_switches, true);
    std::vector<double> jepa_latents(kBatch * kLatentDim, 0.0);
    jepa_model.encode_context_latents(context.data(), kBatch, jepa_latents.data());
    const LatentFreeEnergy jepa_floor =
        latent_free_energy(jepa_latents.data(), nullptr, kBatch, kLatentDim, jepa_hp.temperature_K);

    EXPECT_LT(shared_diag.std_mean, 0.02);
    EXPECT_GT(shared_floor.penalty, jepa_floor.penalty);
}

TEST(JepaAblation, OnAndOffShareInputsAndDifferInDeltaG) {
    AblationConfig config;
    config.seed = 3;
    config.steps = 4;
    config.batch_size = 4;
    config.n_samples = 32;
    config.n_poses = 64;
    config.flat_prefix = 16;
    config.learning_rate = 1.0e-3;
    config.verify_determinism = true;
    const AblationReport report = run_ablation(config);

    EXPECT_TRUE(report.hierarchy_ok);
    EXPECT_TRUE(report.cf_best_identical);
    EXPECT_TRUE(report.delta_h_identical);
    EXPECT_TRUE(report.entropy_bits_identical);
    EXPECT_TRUE(report.delta_g_differs);
    EXPECT_TRUE(report.deterministic_repeat);
    EXPECT_GT(report.on.delta_g, report.off.delta_g);
    EXPECT_GT(report.mean_abs_delta_g_gap, 1.0e-6);
    EXPECT_GT(report.on.collapse_event_fraction, 0.0);
    EXPECT_DOUBLE_EQ(report.on.collapse_event_fraction, report.off.collapse_event_fraction);
    EXPECT_DOUBLE_EQ(report.on.entropy_bits, report.off.entropy_bits);
    EXPECT_DOUBLE_EQ(report.on.cf_best, report.off.cf_best);
    EXPECT_DOUBLE_EQ(report.on.delta_h, report.off.delta_h);
    EXPECT_GT(std::abs(report.on.latent_loss - report.off.latent_loss), 0.0);
    EXPECT_EQ(report.on.ledger.n_poses, config.n_samples * config.n_poses);
    EXPECT_EQ(report.off.ledger.n_poses, report.on.ledger.n_poses);
    EXPECT_EQ(report.on.ledger.poses.size(), report.on.ledger.n_poses);
    EXPECT_GT(report.on.ledger.n_spearman_defined, 0u);
    EXPECT_GE(report.on.ledger.collapse.spearman, -1.0);
    EXPECT_LE(report.on.ledger.collapse.spearman, 1.0);
    EXPECT_GE(report.on.ledger.collapse.js_divergence_bits, 0.0);
    EXPECT_GE(report.off.ledger.collapse.js_divergence_bits, 0.0);
    EXPECT_GE(report.on.ledger.alignment.mahalanobis_to_boltzmann, 0.0);
    for (std::size_t i = 0; i < report.on.ledger.poses.size(); ++i) {
        EXPECT_DOUBLE_EQ(report.on.ledger.poses[i].energy, report.off.ledger.poses[i].energy);
        EXPECT_DOUBLE_EQ(
            report.on.ledger.poses[i].boltzmann_weight, report.off.ledger.poses[i].boltzmann_weight);
        EXPECT_DOUBLE_EQ(
            report.on.ledger.poses[i].entropy_contribution_bits,
            report.off.ledger.poses[i].entropy_contribution_bits);
        EXPECT_EQ(
            report.on.ledger.poses[i].thermodynamic_rank, report.off.ledger.poses[i].thermodynamic_rank);
    }
    EXPECT_GT(report.on.runtime_ms, 0.0);
    EXPECT_GT(report.off.runtime_ms, 0.0);

    shannon::CollapseDetector detector;
    SyntheticConfig synthetic;
    synthetic.seed = config.seed;
    synthetic.n_samples = config.n_samples;
    synthetic.n_poses = config.n_poses;
    synthetic.flat_prefix = config.flat_prefix;
    const auto samples = make_synthetic_complexes(synthetic);
    const auto& matrix = shannon::ShannonEnergyMatrix::instance();
    int fires = 0;
    for (const ComplexSample& sample : samples) {
        const ThermoQuantities thermo = evaluate_thermodynamics(sample, config.temperature_K, matrix);
        if (detector.push_entropy(thermo.entropy_bits).collapsed) ++fires;
    }
    EXPECT_EQ(
        report.on.collapse_event_fraction,
        static_cast<double>(fires) / static_cast<double>(samples.size()));

    const std::string json = ablation_report_json(report);
    EXPECT_NE(json.find("\"module\": \"Shannon_JEPA\""), std::string::npos);
    EXPECT_NE(json.find("\"loss_definition\": \"latent_distance\""), std::string::npos);
    EXPECT_NE(json.find("\"cartesian_rmsd\": false"), std::string::npos);
    EXPECT_NE(json.find("\"entropy_collapse\": \"on\""), std::string::npos);
    EXPECT_NE(json.find("\"entropy_collapse\": \"off\""), std::string::npos);
    EXPECT_NE(json.find("\"cf_best_identical\": true"), std::string::npos);
    EXPECT_NE(json.find("\"delta_g_differs\": true"), std::string::npos);
    EXPECT_NE(json.find("representation_variance"), std::string::npos);
    EXPECT_NE(json.find("collapse_event_fraction"), std::string::npos);
    EXPECT_NE(json.find("runtime_ms"), std::string::npos);
    EXPECT_NE(json.find("entropy_collapse_vs_latent_collapse"), std::string::npos);
    EXPECT_NE(json.find("\"spearman\""), std::string::npos);
    EXPECT_NE(json.find("high_weight_high_error"), std::string::npos);
    EXPECT_NE(json.find("low_weight_low_error"), std::string::npos);
    EXPECT_NE(json.find("mahalanobis_to_boltzmann"), std::string::npos);
    EXPECT_NE(json.find("thermodynamic_rank"), std::string::npos);
    EXPECT_NE(json.find("cf_matrix_source"), std::string::npos);
    EXPECT_FALSE(report.cf_matrix_source.empty());
    const std::string text = ablation_report_text(report);
    EXPECT_NE(text.find("ΔG = ΔH - TΔS"), std::string::npos);
    EXPECT_NE(text.find("dist_boltzmann="), std::string::npos);
}

TEST(JepaLedger, RankCorrelationKlAndMahalanobis) {
    const std::vector<double> ascending{1.0, 2.0, 3.0, 4.0};
    const std::vector<double> reversed{4.0, 3.0, 2.0, 1.0};
    EXPECT_NEAR(spearman_correlation(ascending, ascending), 1.0, 1e-12);
    EXPECT_NEAR(spearman_correlation(ascending, reversed), -1.0, 1e-12);
    EXPECT_NEAR(kendall_tau_b(ascending, ascending), 1.0, 1e-12);
    EXPECT_NEAR(kendall_tau_b(ascending, reversed), -1.0, 1e-12);
    EXPECT_NEAR(
        spearman_correlation(std::vector<double>{1.0, 1.0, 1.0}, std::vector<double>{4.0, 5.0, 6.0}),
        0.0,
        1e-15);

    const std::vector<double> uniform{0.25, 0.25, 0.25, 0.25};
    EXPECT_NEAR(participation_ratio(uniform), 4.0, 1e-12);
    EXPECT_NEAR(shannon_entropy_bits(std::vector<double>{0.5, 0.5}), 1.0, 1e-12);
    EXPECT_NEAR(kl_divergence_bits(uniform, uniform), 0.0, 1e-15);
    EXPECT_NEAR(js_divergence_bits(uniform, uniform), 0.0, 1e-15);
    const std::vector<double> peaked{0.9, 0.1};
    const std::vector<double> flipped{0.1, 0.9};
    EXPECT_NEAR(kl_divergence_bits(flipped, peaked), 2.5359400011538496, 1e-12);
    EXPECT_TRUE(std::isinf(kl_divergence_bits(std::vector<double>{0.0, 1.0}, std::vector<double>{1.0, 0.0})));

    const double covariance[] = {2.0, 1.0, 1.0, 2.0};
    const double delta[] = {1.0, 0.0};
    const double origin[] = {0.0, 0.0};
    EXPECT_NEAR(mahalanobis_distance(covariance, delta, 2, 0.0), std::sqrt(2.0 / 3.0), 1e-12);
    EXPECT_NEAR(mahalanobis_distance(covariance, origin, 2, 0.0), 0.0, 1e-12);
}

TEST(JepaLedger, AlignmentFlagsAndModeBaseline) {
    const double latents[] = {
        0.0, 0.0,
        2.0, 0.0,
    };
    const double predicted[] = {1.5, 0.0};
    std::vector<PoseLedgerEntry> ledger(2);
    ledger[0].pose_index = 0;
    ledger[0].energy = -1.0;
    ledger[0].boltzmann_weight = 0.25;
    ledger[0].entropy_contribution_bits = 0.5;
    ledger[0].thermodynamic_rank = 2;
    ledger[1].pose_index = 1;
    ledger[1].energy = -4.0;
    ledger[1].boltzmann_weight = 0.75;
    ledger[1].entropy_contribution_bits = 0.3;
    ledger[1].thermodynamic_rank = 1;
    const ComplexLedger result = analyze_pose_population(predicted, latents, 2, 2, ledger, 7);
    EXPECT_NEAR(result.alignment.distance_to_boltzmann_centroid, 0.0, 1e-12);
    EXPECT_NEAR(result.alignment.distance_to_uniform_centroid, 0.5, 1e-12);
    EXPECT_NEAR(result.alignment.distance_to_mode, 0.5, 1e-12);
    EXPECT_NEAR(result.alignment.centroid_preference, 0.5, 1e-12);

    const double identical[] = {0.0, 0.0};
    const double far[] = {100.0};
    std::vector<PoseLedgerEntry> tight = ledger;
    const ComplexLedger far_cloud = analyze_pose_population(far, identical, 2, 1, tight, 0);
    EXPECT_NEAR(far_cloud.alignment.kernel_mass_ratio, 1.0, 1e-12);
    EXPECT_LT(far_cloud.alignment.log_boltzmann_kernel_mass, -1000.0);
    EXPECT_EQ(result.poses.size(), 2u);
    EXPECT_EQ(result.poses[0].complex_index, 7u);

    const double population[] = {10.0, 3.0, 2.0, 0.0};
    const double at_worst[] = {0.0};
    std::vector<PoseLedgerEntry> four(4);
    const double weights[] = {0.7, 0.2, 0.05, 0.05};
    const double energies[] = {-10.0, -2.0, 1.0, 4.0};
    for (std::size_t i = 0; i < 4; ++i) {
        four[i].pose_index = i;
        four[i].energy = energies[i];
        four[i].boltzmann_weight = weights[i];
        four[i].entropy_contribution_bits = 0.1;
        four[i].thermodynamic_rank = i + 1;
    }
    const ComplexLedger flags = analyze_pose_population(at_worst, population, 4, 1, four, 0);
    EXPECT_TRUE(flags.poses[0].high_weight_high_error);
    EXPECT_TRUE(flags.poses[3].low_weight_low_error);
    EXPECT_EQ(flags.n_high_weight_high_error, 1u);
    EXPECT_GE(flags.n_low_weight_low_error, 1u);
    EXPECT_LT(flags.collapse.spearman, 0.0);
    EXPECT_NEAR(flags.collapse.top_k_recall, 0.0, 1e-15);

    const double at_best[] = {10.0};
    const ComplexLedger matched = analyze_pose_population(at_best, population, 4, 1, four, 0);
    EXPECT_NEAR(matched.collapse.top_k_recall, 1.0, 1e-15);
    EXPECT_GT(matched.collapse.spearman, 0.0);
    EXPECT_FALSE(matched.poses[0].high_weight_high_error);
}

TEST(JepaLedger, DeadModeIsQuarantinedAndDoesNotReenterTheLiveEnsemble) {
    std::vector<DeadModeInput> modes(3);
    modes[0].pose_index = 0;
    modes[0].boltzmann_weight = 0.5;
    modes[0].collapse_z_score = 0.1;
    modes[1].pose_index = 1;
    modes[1].boltzmann_weight = 0.3;
    modes[1].collapse_z_score = -0.2;
    modes[2].pose_index = 2;
    modes[2].boltzmann_weight = 0.2;
    modes[2].collapse_z_score = -4.2;
    modes[2].collapsed = true;
    const double expected_contribution = -0.2 * std::log2(0.2);

    shannon::HandrailConfig cfg;
    cfg.log_path = "/dev/null";
    cfg.on_first_collapse = shannon::HandrailAction::LOG_ONLY;
    shannon::HandrailEngine engine(std::move(cfg));
    int callbacks = 0;
    shannon::DeadModeNotice seen{};
    engine.set_dead_mode_callback([&](const shannon::DeadModeNotice& notice) {
        ++callbacks;
        seen = notice;
    });

    const QuarantineResult result = quarantine_dead_modes(modes, 4, &engine);
    ASSERT_EQ(result.dead_modes.size(), 1u);
    EXPECT_EQ(result.dead_modes[0].pose_index, 2u);
    EXPECT_EQ(result.dead_modes[0].complex_index, 4u);
    EXPECT_DOUBLE_EQ(result.dead_modes[0].last_known_weight, 0.2);
    EXPECT_NEAR(result.dead_modes[0].entropy_contribution_bits, expected_contribution, 1e-12);
    EXPECT_DOUBLE_EQ(result.dead_modes[0].collapse_z_score, -4.2);
    EXPECT_EQ(result.dead_modes[0].reason, DeadModeReason::Collapsed);
    EXPECT_NEAR(result.quarantined_mass, 0.2, 1e-15);
    EXPECT_NEAR(result.live_mass_before_renormalization, 0.8, 1e-15);
    EXPECT_NEAR(
        result.quarantined_mass + result.live_mass_before_renormalization,
        result.original_mass,
        1e-15);
    EXPECT_DOUBLE_EQ(result.live_weights[2], 0.0);
    EXPECT_NEAR(result.live_weights[0], 0.5 / 0.8, 1e-15);
    EXPECT_NEAR(result.live_weights[1], 0.3 / 0.8, 1e-15);
    EXPECT_GT(result.live_weights[0], result.live_weights[1]);
    double live_sum = 0.0;
    for (double live : result.live_weights) live_sum += live;
    EXPECT_NEAR(live_sum, 1.0, 1e-15);
    EXPECT_GT(std::abs(result.live_weights[0] - 0.5), 1e-9);

    EXPECT_EQ(callbacks, 1);
    EXPECT_EQ(seen.pose_index, 2u);
    EXPECT_DOUBLE_EQ(seen.last_known_weight, 0.2);
    EXPECT_NEAR(seen.entropy_contribution_bits, expected_contribution, 1e-12);
    EXPECT_DOUBLE_EQ(seen.collapse_z_score, -4.2);
    EXPECT_STREQ(seen.reason, "collapsed");
    EXPECT_EQ(engine.total_dead_modes(), 1);
    EXPECT_EQ(engine.last_verdict(), shannon::HandrailVerdict::DEAD_MODE);
    EXPECT_EQ(engine.total_collapses(), 0);
    EXPECT_STREQ(shannon::handrail_verdict_name(shannon::HandrailVerdict::PASS), "pass");
    EXPECT_STREQ(shannon::handrail_verdict_name(shannon::HandrailVerdict::FLAG), "flag");
    EXPECT_STREQ(shannon::handrail_verdict_name(shannon::HandrailVerdict::REFUSE), "refuse");
    EXPECT_STREQ(shannon::handrail_verdict_name(shannon::HandrailVerdict::DEAD_MODE), "dead_mode");

    std::vector<DeadModeInput> dominant(1);
    dominant[0].pose_index = 0;
    dominant[0].boltzmann_weight = 0.999;
    const QuarantineResult kept = quarantine_dead_modes(dominant, 0, nullptr);
    EXPECT_TRUE(kept.dead_modes.empty());
    EXPECT_NEAR(kept.live_weights[0], 1.0, 1e-15);
    EXPECT_EQ(engine.total_dead_modes(), 1);
}

TEST(JepaFreeEnergy, RankOneCollapseDoesNotSatisfyTheFloor) {
    constexpr std::size_t kCount = 8;
    constexpr std::size_t kDim = 4;
    constexpr double kTemperature = 298.0;
    constexpr double kRejectedGamma = 0.2;
    const double component = 0.5;
    const double offsets[] = {-3.5, -2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 3.5};
    std::vector<double> line(kCount * kDim, 0.0);
    for (std::size_t i = 0; i < kCount; ++i) {
        for (std::size_t d = 0; d < kDim; ++d) {
            line[i * kDim + d] = offsets[i] * component;
        }
    }
    std::vector<double> scaled = line;
    for (double& value : scaled) value *= 100.0;
    // Every marginal std is far above the old gamma, including after a
    // further *100 scale. The rejected hinge is therefore already zero.
    EXPECT_DOUBLE_EQ(variance_penalty(line.data(), kCount, kDim, kRejectedGamma, 1.0e-6), 0.0);
    EXPECT_DOUBLE_EQ(variance_penalty(scaled.data(), kCount, kDim, kRejectedGamma, 1.0e-6), 0.0);

    const LatentFreeEnergy collapsed =
        latent_free_energy(line.data(), nullptr, kCount, kDim, kTemperature);
    const LatentFreeEnergy collapsed_scaled =
        latent_free_energy(scaled.data(), nullptr, kCount, kDim, kTemperature);
    ASSERT_EQ(collapsed.rank_max, 4u);
    const double full_floor =
        kTemperature * kBoltzmannKcalPerMolPerKelvin * std::log(static_cast<double>(collapsed.rank_max));
    EXPECT_GT(collapsed.leading_eigenvalue_fraction, 1.0 - 1.0e-8);
    EXPECT_LT(collapsed.entropy_bits, 1.0e-8);
    EXPECT_NEAR(collapsed.penalty, full_floor, 1.0e-8);
    EXPECT_NEAR(collapsed.penalty, -collapsed.t_delta_s, 0.0);
    EXPECT_NEAR(collapsed.delta_s, bits_shift_to_delta_s(collapsed.entropy_shift_bits), 0.0);
    EXPECT_NEAR(collapsed_scaled.penalty, collapsed.penalty, 1.0e-6);
    EXPECT_GT(collapsed.penalty, 0.99 * full_floor);

    std::vector<double> spread(kCount * kDim, 0.0);
    for (std::size_t axis = 0; axis < kDim; ++axis) {
        spread[(2 * axis) * kDim + axis] = 1.0;
        spread[(2 * axis + 1) * kDim + axis] = -1.0;
    }
    const LatentFreeEnergy full_rank =
        latent_free_energy(spread.data(), nullptr, kCount, kDim, kTemperature);
    EXPECT_NEAR(full_rank.entropy_bits, std::log2(static_cast<double>(kDim)), 1.0e-8);
    EXPECT_LT(full_rank.penalty, 0.05 * collapsed.penalty);

    std::vector<double> single_mode(kCount * kDim, 50.0);
    const LatentFreeEnergy point =
        latent_free_energy(single_mode.data(), nullptr, kCount, kDim, kTemperature);
    EXPECT_NEAR(point.penalty, collapsed.penalty, 1.0e-8);
    EXPECT_NEAR(point.leading_eigenvalue_fraction, 1.0, 1.0e-12);
}

TEST(JepaFreeEnergy, PenaltyGradientMatchesFiniteDifference) {
    constexpr std::size_t kCount = 4;
    constexpr std::size_t kDim = 2;
    double latents[] = {0.2, -0.4, 1.0, 0.3, -0.7, 0.5, 0.4, -1.1};
    std::vector<double> gradient(kCount * kDim, 0.0);
    const LatentFreeEnergy value =
        latent_free_energy(latents, nullptr, kCount, kDim, 298.0, nullptr, gradient.data());
    EXPECT_GT(value.penalty, 0.0);
    for (std::size_t i = 0; i < kCount * kDim; ++i) {
        double slot = latents[i];
        const double numeric = central_difference(slot, [&]() {
            latents[i] = slot;
            return latent_free_energy(latents, nullptr, kCount, kDim, 298.0).penalty;
        });
        latents[i] = slot;
        EXPECT_NEAR(numeric, gradient[i], 1.0e-6) << i;
    }
}

TEST(JepaCli, LossKindParserRejectsPoseReconstruction) {
    EXPECT_EQ(parse_loss_kind("smooth_l1"), LossKind::SmoothL1);
    EXPECT_EQ(parse_loss_kind("l2"), LossKind::L2);
    EXPECT_EQ(parse_loss_kind("normalized_l2"), LossKind::NormalizedL2);
    EXPECT_THROW((void)parse_loss_kind("rmsd"), std::invalid_argument);
    EXPECT_EQ(parse_entropy_collapse("on"), EntropyCollapseMode::On);
    EXPECT_EQ(parse_entropy_collapse("off"), EntropyCollapseMode::Off);
}
