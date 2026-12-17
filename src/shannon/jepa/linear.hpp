// linear.hpp — Double-precision affine layer and tanh MLP
//
// Glorot-uniform weights, zero bias, analytic backward, Adam (bias-corrected).
// The target encoder is an EMA copy of the context encoder; moments are not
// part of that copy.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/jepa.hpp"

#include <cstddef>
#include <vector>

namespace shannon::jepa {

class Linear {
public:
    Linear(std::size_t in_features, std::size_t out_features);
    Linear(std::size_t in_features, std::size_t out_features, SplitMix64& rng);

    [[nodiscard]] std::size_t in_features() const noexcept { return in_; }
    [[nodiscard]] std::size_t out_features() const noexcept { return out_; }
    [[nodiscard]] std::size_t param_count() const noexcept { return w_.size() + b_.size(); }

    [[nodiscard]] double param(std::size_t index) const;
    void set_param(std::size_t index, double value);
    [[nodiscard]] double param_grad(std::size_t index) const;

    void forward(const double* input, std::size_t batch, double* output) const;
    void forward_train(const double* input, std::size_t batch, double* output);
    void zero_grad() noexcept;
    // d_input may be null when the caller does not need the input gradient.
    // Parameter gradients accumulate until zero_grad().
    void backward(const double* d_output, std::size_t batch, double* d_input);
    [[nodiscard]] double grad_sq_sum() const noexcept;
    void scale_grad(double scale) noexcept;
    void adam(double learning_rate, double b1, double b2, double eps, std::uint64_t step);
    void copy_params_from(const Linear& other);
    // this = decay * this + (1 - decay) * online
    void ema_from(const Linear& online, double decay);

private:
    void forward_impl(const double* input, std::size_t batch, double* output) const;

    std::size_t in_ = 0;
    std::size_t out_ = 0;
    std::vector<double> w_;
    std::vector<double> b_;
    std::vector<double> dw_;
    std::vector<double> db_;
    std::vector<double> mw_;
    std::vector<double> vw_;
    std::vector<double> mb_;
    std::vector<double> vb_;
    std::vector<double> x_cache_;
    std::size_t cache_batch_ = 0;
};

class Mlp {
public:
    Mlp(std::size_t in_features, std::size_t hidden, std::size_t out_features);
    Mlp(std::size_t in_features, std::size_t hidden, std::size_t out_features, SplitMix64& rng);

    [[nodiscard]] std::size_t param_count() const noexcept;
    [[nodiscard]] double param(std::size_t index) const;
    void set_param(std::size_t index, double value);
    [[nodiscard]] double param_grad(std::size_t index) const;

    void forward(const double* input, std::size_t batch, double* output) const;
    void forward_train(const double* input, std::size_t batch, double* output);
    void zero_grad() noexcept;
    void backward(const double* d_output, std::size_t batch, double* d_input);
    [[nodiscard]] double grad_sq_sum() const noexcept;
    void scale_grad(double scale) noexcept;
    void adam(double learning_rate, double b1, double b2, double eps, std::uint64_t step);
    void copy_params_from(const Mlp& other);
    void ema_from(const Mlp& online, double decay);

private:
    Linear fc1_;
    Linear fc2_;
    std::vector<double> hidden_;
    std::vector<double> activated_;
};

}  // namespace shannon::jepa
