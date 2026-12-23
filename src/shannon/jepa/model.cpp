// model.cpp — Shannon_JEPA forward, backward, Adam, and EMA
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/model.hpp"

#include "shannon/jepa/free_energy.hpp"
#include "shannon/jepa/jepa_math.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace shannon::jepa {

JepaHyperparams ShannonJepa::validate(JepaHyperparams hyperparams) {
    auto finite = [](double value, const char* name) {
        if (!std::isfinite(value)) {
            throw std::invalid_argument(std::string(name) + " must be finite");
        }
    };
    finite(hyperparams.learning_rate, "learning_rate");
    finite(hyperparams.adam_b1, "adam_b1");
    finite(hyperparams.adam_b2, "adam_b2");
    finite(hyperparams.adam_eps, "adam_eps");
    finite(hyperparams.grad_clip, "grad_clip");
    finite(hyperparams.ema_decay, "ema_decay");
    finite(hyperparams.smooth_l1_beta, "smooth_l1_beta");
    finite(hyperparams.temperature_K, "temperature_K");
    if (hyperparams.learning_rate < 0.0) {
        throw std::invalid_argument("learning_rate must be >= 0");
    }
    if (!(hyperparams.adam_b1 >= 0.0) || !(hyperparams.adam_b1 < 1.0)) {
        throw std::invalid_argument("adam_b1 must lie in [0, 1)");
    }
    if (!(hyperparams.adam_b2 >= 0.0) || !(hyperparams.adam_b2 < 1.0)) {
        throw std::invalid_argument("adam_b2 must lie in [0, 1)");
    }
    if (!(hyperparams.adam_eps > 0.0)) {
        throw std::invalid_argument("adam_eps must be positive");
    }
    if (!(hyperparams.ema_decay >= 0.0) || !(hyperparams.ema_decay <= 1.0)) {
        throw std::invalid_argument("ema_decay must lie in [0, 1]");
    }
    if (!(hyperparams.smooth_l1_beta > 0.0)) {
        throw std::invalid_argument("smooth_l1_beta must be positive");
    }
    if (!(hyperparams.temperature_K > 0.0)) {
        throw std::invalid_argument("temperature_K must be positive");
    }
    return hyperparams;
}

ShannonJepa::Nets ShannonJepa::make_nets(std::uint64_t seed) {
    SplitMix64 rng(seed);
    Nets nets{
        Mlp(kFeatureDim, kHiddenDim, kLatentDim, rng),
        Mlp(kPredictorIn, kHiddenDim, kLatentDim, rng),
        Mlp(kFeatureDim, kHiddenDim, kLatentDim),
    };
    nets.target.copy_params_from(nets.context);
    return nets;
}

ShannonJepa::ShannonJepa(JepaHyperparams hyperparams, std::uint64_t seed)
    : hp_(validate(std::move(hyperparams)))
    , nets_(make_nets(seed)) {}

std::size_t ShannonJepa::context_param_count() const noexcept { return nets_.context.param_count(); }
std::size_t ShannonJepa::target_param_count() const noexcept { return nets_.target.param_count(); }
std::size_t ShannonJepa::predictor_param_count() const noexcept { return nets_.predictor.param_count(); }

double ShannonJepa::context_param(std::size_t index) const { return nets_.context.param(index); }
void ShannonJepa::set_context_param(std::size_t index, double value) { nets_.context.set_param(index, value); }
double ShannonJepa::context_param_grad(std::size_t index) const { return nets_.context.param_grad(index); }

double ShannonJepa::predictor_param(std::size_t index) const { return nets_.predictor.param(index); }
void ShannonJepa::set_predictor_param(std::size_t index, double value) { nets_.predictor.set_param(index, value); }
double ShannonJepa::predictor_param_grad(std::size_t index) const { return nets_.predictor.param_grad(index); }

double ShannonJepa::target_param(std::size_t index) const { return nets_.target.param(index); }
void ShannonJepa::set_target_param(std::size_t index, double value) { nets_.target.set_param(index, value); }
double ShannonJepa::target_param_grad(std::size_t index) const { return nets_.target.param_grad(index); }

StepResult ShannonJepa::step(const FeatureBatch& batch, const StepSwitches& switches, bool apply_update) {
    StepResult result;
    result.batch_size = batch.batch;
    if (batch.batch == 0) return result;
    if (batch.context == nullptr || batch.target == nullptr) {
        throw std::invalid_argument("ShannonJepa::step: null feature tensor");
    }
    if (switches.shared_encoder) {
        if (switches.update_predictor || switches.apply_ema || switches.stop_gradient) {
            throw std::invalid_argument(
                "shared-encoder baseline requires stop_gradient=false, apply_ema=false, "
                "update_predictor=false");
        }
    } else if (batch.condition == nullptr) {
        throw std::invalid_argument("ShannonJepa::step: predictor condition is null");
    }

    const std::size_t B = batch.batch;
    nets_.context.zero_grad();
    nets_.predictor.zero_grad();
    nets_.target.zero_grad();

    std::vector<double> z_context(B * kLatentDim, 0.0);
    std::vector<double> z_target(B * kLatentDim, 0.0);
    std::vector<double> z_hat(B * kLatentDim, 0.0);
    std::vector<double> d_hat(B * kLatentDim, 0.0);
    std::vector<double> d_target(B * kLatentDim, 0.0);

    const double* prediction = nullptr;
    if (switches.shared_encoder) {
        nets_.context.forward(batch.context, B, z_context.data());
        nets_.context.forward(batch.target, B, z_target.data());
        prediction = z_context.data();
    } else {
        nets_.context.forward_train(batch.context, B, z_context.data());
        if (switches.stop_gradient) {
            nets_.target.forward(batch.target, B, z_target.data());
        } else {
            nets_.target.forward_train(batch.target, B, z_target.data());
        }
        std::vector<double> predictor_in(B * kPredictorIn, 0.0);
        for (std::size_t b = 0; b < B; ++b) {
            double* row = predictor_in.data() + b * kPredictorIn;
            const double* latent = z_context.data() + b * kLatentDim;
            for (std::size_t d = 0; d < kLatentDim; ++d) row[d] = latent[d];
            row[kLatentDim] = batch.condition[b * kConditionDim];
            row[kLatentDim + 1] = batch.condition[b * kConditionDim + 1];
        }
        nets_.predictor.forward_train(predictor_in.data(), B, z_hat.data());
        prediction = z_hat.data();
    }

    result.latent_loss = latent_distance(
        hp_.loss,
        prediction,
        z_target.data(),
        B,
        kLatentDim,
        hp_.smooth_l1_beta,
        d_hat.data(),
        d_target.data());
    const LatentFreeEnergy floor = latent_free_energy(
        prediction,
        batch.boltzmann_weights,
        B,
        kLatentDim,
        hp_.temperature_K,
        nullptr,
        switches.apply_free_energy ? d_hat.data() : nullptr);
    result.free_energy_penalty = floor.penalty;
    result.latent_entropy_bits = floor.entropy_bits;
    result.latent_entropy_reference_bits = floor.reference_bits;
    result.latent_t_delta_s = floor.t_delta_s;
    result.objective = result.latent_loss + (switches.apply_free_energy ? floor.penalty : 0.0);
    result.representation = diagnose_representation(prediction, B, kLatentDim);

    if (switches.shared_encoder) {
        nets_.context.forward_train(batch.context, B, z_context.data());
        nets_.context.backward(d_hat.data(), B, nullptr);
        nets_.context.forward_train(batch.target, B, z_target.data());
        nets_.context.backward(d_target.data(), B, nullptr);
    } else {
        std::vector<double> d_predictor(B * kPredictorIn, 0.0);
        nets_.predictor.backward(d_hat.data(), B, d_predictor.data());
        std::vector<double> d_context(B * kLatentDim, 0.0);
        for (std::size_t b = 0; b < B; ++b) {
            const double* src = d_predictor.data() + b * kPredictorIn;
            double* dst = d_context.data() + b * kLatentDim;
            for (std::size_t d = 0; d < kLatentDim; ++d) dst[d] = src[d];
        }
        nets_.context.backward(d_context.data(), B, nullptr);
        if (!switches.stop_gradient) {
            nets_.target.backward(d_target.data(), B, nullptr);
        }
    }

    double grad_sq = nets_.context.grad_sq_sum();
    if (!switches.shared_encoder) {
        grad_sq += nets_.predictor.grad_sq_sum();
        if (!switches.stop_gradient) grad_sq += nets_.target.grad_sq_sum();
    }
    result.grad_norm = std::sqrt(std::max(0.0, grad_sq));

    if (apply_update && std::isfinite(result.objective) && std::isfinite(result.grad_norm)) {
        if (hp_.grad_clip > 0.0 && result.grad_norm > hp_.grad_clip) {
            const double scale = hp_.grad_clip / result.grad_norm;
            nets_.context.scale_grad(scale);
            if (!switches.shared_encoder) {
                nets_.predictor.scale_grad(scale);
                if (!switches.stop_gradient) nets_.target.scale_grad(scale);
            }
        }
        ++update_count_;
        nets_.context.adam(hp_.learning_rate, hp_.adam_b1, hp_.adam_b2, hp_.adam_eps, update_count_);
        if (!switches.shared_encoder && switches.update_predictor) {
            nets_.predictor.adam(hp_.learning_rate, hp_.adam_b1, hp_.adam_b2, hp_.adam_eps, update_count_);
        }
        if (!switches.shared_encoder && !switches.stop_gradient) {
            nets_.target.adam(hp_.learning_rate, hp_.adam_b1, hp_.adam_b2, hp_.adam_eps, update_count_);
        }
        if (switches.apply_ema) {
            nets_.target.ema_from(nets_.context, hp_.ema_decay);
        }
        result.updated = true;
    }
    return result;
}

StepResult ShannonJepa::train_batch(
    const std::vector<ComplexSample>& samples,
    const std::vector<ThermoQuantities>& thermo,
    const std::vector<CollapseSnapshot>& collapse,
    bool apply_update) {
    const EncodedDataset encoded = encode_dataset(
        samples, thermo, collapse, hp_.mode, hp_.temperature_K);
    std::vector<double> weights(samples.size(), 0.0);
    double max_logit = 0.0;
    bool have_logit = false;
    for (std::size_t i = 0; i < thermo.size(); ++i) {
        const double logit = -thermo[i].delta_h / boltzmann_kT(hp_.temperature_K);
        weights[i] = logit;
        if (!have_logit || logit > max_logit) {
            max_logit = logit;
            have_logit = true;
        }
    }
    double partition = 0.0;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        weights[i] = std::exp(weights[i] - max_logit);
        partition += weights[i];
    }
    if (partition > 0.0) {
        for (double& weight : weights) weight /= partition;
    }
    FeatureBatch batch;
    batch.context = encoded.context.data();
    batch.target = encoded.target.data();
    batch.condition = encoded.condition.data();
    batch.boltzmann_weights = weights.empty() ? nullptr : weights.data();
    batch.batch = encoded.count;
    StepSwitches switches;
    // The ablation's experimental factor. ablation.hpp:6-9 states it as
    //   OFF: dG = dH, entropy channels of the target view are 0
    //   ON:  dG = dH - TdS, those channels carry H, TdS, and the detector state
    // but hp_.mode only ever reached encode_dataset above, so the OFF arm still
    // trained on the free-energy penalty: this was the only StepSwitches in the
    // tree outside tests, default-constructed, so apply_free_energy was true in
    // both arms. step() reads it in two places -- the gradient at model.cpp:154
    // and the objective at :159 -- so the term both shaped the weights and
    // entered the reported objective on an arm documented as having it off.
    switches.apply_free_energy = (hp_.mode == EntropyCollapseMode::On);
    return step(batch, switches, apply_update);
}

EvalResult ShannonJepa::evaluate(const FeatureBatch& batch) const {
    EvalResult out;
    if (batch.batch == 0) return out;
    if (batch.context == nullptr || batch.target == nullptr || batch.condition == nullptr) {
        throw std::invalid_argument("ShannonJepa::evaluate: null tensor");
    }
    const std::size_t B = batch.batch;
    std::vector<double> z_context(B * kLatentDim, 0.0);
    std::vector<double> z_target(B * kLatentDim, 0.0);
    std::vector<double> z_hat(B * kLatentDim, 0.0);
    std::vector<double> predictor_in(B * kPredictorIn, 0.0);
    nets_.context.forward(batch.context, B, z_context.data());
    nets_.target.forward(batch.target, B, z_target.data());
    for (std::size_t b = 0; b < B; ++b) {
        double* row = predictor_in.data() + b * kPredictorIn;
        const double* latent = z_context.data() + b * kLatentDim;
        for (std::size_t d = 0; d < kLatentDim; ++d) row[d] = latent[d];
        row[kLatentDim] = batch.condition[b * kConditionDim];
        row[kLatentDim + 1] = batch.condition[b * kConditionDim + 1];
    }
    nets_.predictor.forward(predictor_in.data(), B, z_hat.data());
    out.latent_loss = latent_distance(
        hp_.loss, z_hat.data(), z_target.data(), B, kLatentDim, hp_.smooth_l1_beta, nullptr, nullptr);
    const LatentFreeEnergy floor = latent_free_energy(
        z_hat.data(), batch.boltzmann_weights, B, kLatentDim, hp_.temperature_K);
    out.free_energy_penalty = floor.penalty;
    out.latent_entropy_bits = floor.entropy_bits;
    out.latent_entropy_reference_bits = floor.reference_bits;
    out.latent_t_delta_s = floor.t_delta_s;
    out.representation = diagnose_representation(z_hat.data(), B, kLatentDim);
    return out;
}

void ShannonJepa::predict_latents(
    const double* context,
    const double* condition,
    std::size_t batch,
    double* predicted) const {
    if (batch == 0) return;
    if (context == nullptr || condition == nullptr || predicted == nullptr) {
        throw std::invalid_argument("predict_latents: null tensor");
    }
    std::vector<double> z_context(batch * kLatentDim, 0.0);
    std::vector<double> predictor_in(batch * kPredictorIn, 0.0);
    nets_.context.forward(context, batch, z_context.data());
    for (std::size_t b = 0; b < batch; ++b) {
        double* row = predictor_in.data() + b * kPredictorIn;
        const double* latent = z_context.data() + b * kLatentDim;
        for (std::size_t d = 0; d < kLatentDim; ++d) row[d] = latent[d];
        row[kLatentDim] = condition[b * kConditionDim];
        row[kLatentDim + 1] = condition[b * kConditionDim + 1];
    }
    nets_.predictor.forward(predictor_in.data(), batch, predicted);
}

void ShannonJepa::encode_target_latents(
    const double* features,
    std::size_t batch,
    double* latents) const {
    if (batch == 0) return;
    if (features == nullptr || latents == nullptr) {
        throw std::invalid_argument("encode_target_latents: null tensor");
    }
    nets_.target.forward(features, batch, latents);
}

void ShannonJepa::encode_context_latents(
    const double* features,
    std::size_t batch,
    double* latents) const {
    if (batch == 0) return;
    if (features == nullptr || latents == nullptr) {
        throw std::invalid_argument("encode_context_latents: null tensor");
    }
    nets_.context.forward(features, batch, latents);
}

RepresentationDiagnostics ShannonJepa::encoder_diagnostics(
    const double* features,
    std::size_t batch,
    bool target_encoder) const {
    if (batch == 0) return {};
    if (features == nullptr) {
        throw std::invalid_argument("encoder_diagnostics: null features");
    }
    std::vector<double> latent(batch * kLatentDim, 0.0);
    const Mlp& encoder = target_encoder ? nets_.target : nets_.context;
    encoder.forward(features, batch, latent.data());
    return diagnose_representation(latent.data(), batch, kLatentDim);
}

}  // namespace shannon::jepa
