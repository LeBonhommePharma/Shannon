// model.hpp — Shannon_JEPA context encoder, EMA target encoder, predictor
//
// Context encoder f_θ embeds the unbound composition view.
// Target encoder f_φ embeds the bound view. φ is an exponential moving
// average of θ. The predictor loss does not back-propagate into φ
// (stop-gradient). φ ← m φ + (1 − m) θ after each accepted optimiser step.
//
// Predictor g_ψ reads the context latent plus a two-dimensional condition
// (temperature, entropy-collapse switch) and forecasts the target latent.
// The loss is latent_distance(g_ψ(f_θ(context)), stopgrad(f_φ(target))).
//
// A variance hinge on the prediction keeps individual latent dimensions
// from collapsing to a constant. It is reported separately from the
// latent distance and is not a pose-reconstruction term.
//
// The shared-encoder step is a fully implemented symmetric baseline: one
// encoder, gradients through both views, no predictor and no EMA. It is
// the collapse-prone control for the resistance test.
//
// Single-threaded. Two models constructed with the same seed and the same
// hyper-parameters start from identical weights.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/linear.hpp"
#include "shannon/jepa/thermo.hpp"

#include <cstdint>

namespace shannon::jepa {

class ShannonJepa {
public:
    ShannonJepa(JepaHyperparams hyperparams, std::uint64_t seed);

    [[nodiscard]] const JepaHyperparams& hyperparams() const noexcept { return hp_; }
    [[nodiscard]] std::uint64_t update_count() const noexcept { return update_count_; }

    [[nodiscard]] std::size_t context_param_count() const noexcept;
    [[nodiscard]] std::size_t target_param_count() const noexcept;
    [[nodiscard]] std::size_t predictor_param_count() const noexcept;

    [[nodiscard]] double context_param(std::size_t index) const;
    void set_context_param(std::size_t index, double value);
    [[nodiscard]] double context_param_grad(std::size_t index) const;

    [[nodiscard]] double predictor_param(std::size_t index) const;
    void set_predictor_param(std::size_t index, double value);
    [[nodiscard]] double predictor_param_grad(std::size_t index) const;

    [[nodiscard]] double target_param(std::size_t index) const;
    void set_target_param(std::size_t index, double value);
    [[nodiscard]] double target_param_grad(std::size_t index) const;

    // apply_update false fills gradients and leaves every weight unchanged.
    StepResult step(const FeatureBatch& batch, const StepSwitches& switches, bool apply_update);

    // JEPA path for molecular complexes. Entropy-collapse mode is read from
    // the hyper-parameters and only changes the feature channels.
    StepResult train_batch(
        const std::vector<ComplexSample>& samples,
        const std::vector<ThermoQuantities>& thermo,
        const std::vector<CollapseSnapshot>& collapse,
        bool apply_update = true);

    [[nodiscard]] EvalResult evaluate(const FeatureBatch& batch) const;

    // Context encoder plus predictor. predicted is batch × kLatentDim.
    void predict_latents(
        const double* context,
        const double* condition,
        std::size_t batch,
        double* predicted) const;

    // Target encoder. latents is batch × kLatentDim.
    void encode_target_latents(
        const double* features,
        std::size_t batch,
        double* latents) const;

    // Context encoder. latents is batch × kLatentDim.
    void encode_context_latents(
        const double* features,
        std::size_t batch,
        double* latents) const;

    // Diagnostics of one encoder on raw features (no predictor).
    [[nodiscard]] RepresentationDiagnostics encoder_diagnostics(
        const double* features,
        std::size_t batch,
        bool target_encoder) const;

private:
    struct Nets {
        Mlp context;
        Mlp predictor;
        Mlp target;
    };

    static JepaHyperparams validate(JepaHyperparams hyperparams);
    static Nets make_nets(std::uint64_t seed);

    JepaHyperparams hp_;
    Nets nets_;
    std::uint64_t update_count_ = 0;
};

}  // namespace shannon::jepa
