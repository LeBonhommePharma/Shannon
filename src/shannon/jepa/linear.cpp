// linear.cpp — Double-precision Linear and tanh MLP
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa/linear.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace shannon::jepa {

namespace {

void tanh_forward(const double* x, std::size_t n, double* y) {
    for (std::size_t i = 0; i < n; ++i) y[i] = std::tanh(x[i]);
}

void tanh_backward(const double* dy, const double* y, std::size_t n, double* dx) {
    for (std::size_t i = 0; i < n; ++i) {
        dx[i] = dy[i] * (1.0 - y[i] * y[i]);
    }
}

}  // namespace

Linear::Linear(std::size_t in_features, std::size_t out_features)
    : in_(in_features)
    , out_(out_features)
    , w_(in_features * out_features, 0.0)
    , b_(out_features, 0.0)
    , dw_(w_.size(), 0.0)
    , db_(b_.size(), 0.0)
    , mw_(w_.size(), 0.0)
    , vw_(w_.size(), 0.0)
    , mb_(b_.size(), 0.0)
    , vb_(b_.size(), 0.0) {
    if (in_features == 0 || out_features == 0) {
        throw std::invalid_argument("Linear: in_features and out_features must be non-zero");
    }
}

Linear::Linear(std::size_t in_features, std::size_t out_features, SplitMix64& rng)
    : Linear(in_features, out_features) {
    const double limit = std::sqrt(6.0 / static_cast<double>(in_ + out_));
    for (double& weight : w_) {
        weight = (rng.uniform() * 2.0 - 1.0) * limit;
    }
}

double Linear::param(std::size_t index) const {
    if (index < w_.size()) return w_[index];
    const std::size_t bias_index = index - w_.size();
    if (bias_index < b_.size()) return b_[bias_index];
    throw std::out_of_range("Linear::param");
}

void Linear::set_param(std::size_t index, double value) {
    if (!std::isfinite(value)) {
        throw std::invalid_argument("Linear::set_param: value must be finite");
    }
    if (index < w_.size()) {
        w_[index] = value;
        return;
    }
    const std::size_t bias_index = index - w_.size();
    if (bias_index < b_.size()) {
        b_[bias_index] = value;
        return;
    }
    throw std::out_of_range("Linear::set_param");
}

double Linear::param_grad(std::size_t index) const {
    if (index < dw_.size()) return dw_[index];
    const std::size_t bias_index = index - dw_.size();
    if (bias_index < db_.size()) return db_[bias_index];
    throw std::out_of_range("Linear::param_grad");
}

void Linear::forward_impl(const double* input, std::size_t batch, double* output) const {
    if (batch == 0) return;
    if (input == nullptr || output == nullptr) {
        throw std::invalid_argument("Linear::forward: null tensor");
    }
    for (std::size_t b = 0; b < batch; ++b) {
        const double* x = input + b * in_;
        double* y = output + b * out_;
        for (std::size_t o = 0; o < out_; ++o) {
            const double* w = w_.data() + o * in_;
            double acc = b_[o];
            for (std::size_t i = 0; i < in_; ++i) acc += w[i] * x[i];
            y[o] = acc;
        }
    }
}

void Linear::forward(const double* input, std::size_t batch, double* output) const {
    forward_impl(input, batch, output);
}

void Linear::forward_train(const double* input, std::size_t batch, double* output) {
    if (batch == 0) {
        x_cache_.clear();
        cache_batch_ = 0;
        return;
    }
    if (input == nullptr) {
        throw std::invalid_argument("Linear::forward_train: null input");
    }
    x_cache_.assign(input, input + batch * in_);
    cache_batch_ = batch;
    forward_impl(input, batch, output);
}

void Linear::zero_grad() noexcept {
    std::fill(dw_.begin(), dw_.end(), 0.0);
    std::fill(db_.begin(), db_.end(), 0.0);
}

void Linear::backward(const double* d_output, std::size_t batch, double* d_input) {
    if (batch == 0) return;
    if (batch != cache_batch_ || x_cache_.size() != batch * in_) {
        throw std::logic_error("Linear::backward: batch does not match forward_train");
    }
    if (d_output == nullptr) {
        throw std::invalid_argument("Linear::backward: null gradient");
    }
    if (d_input != nullptr) {
        std::fill_n(d_input, batch * in_, 0.0);
    }
    for (std::size_t b = 0; b < batch; ++b) {
        const double* x = x_cache_.data() + b * in_;
        const double* dy_row = d_output + b * out_;
        double* dx = (d_input != nullptr) ? d_input + b * in_ : nullptr;
        for (std::size_t o = 0; o < out_; ++o) {
            const double dy = dy_row[o];
            db_[o] += dy;
            double* dw = dw_.data() + o * in_;
            const double* w = w_.data() + o * in_;
            for (std::size_t i = 0; i < in_; ++i) {
                dw[i] += dy * x[i];
                if (dx != nullptr) dx[i] += w[i] * dy;
            }
        }
    }
}

double Linear::grad_sq_sum() const noexcept {
    double sum = 0.0;
    for (double g : dw_) sum += g * g;
    for (double g : db_) sum += g * g;
    return sum;
}

void Linear::scale_grad(double scale) noexcept {
    for (double& g : dw_) g *= scale;
    for (double& g : db_) g *= scale;
}

void Linear::adam(double learning_rate, double b1, double b2, double eps, std::uint64_t step) {
    if (step == 0) {
        throw std::invalid_argument("Linear::adam: step must be >= 1");
    }
    if (!(eps > 0.0) || !std::isfinite(learning_rate)) {
        throw std::invalid_argument("Linear::adam: invalid learning rate or eps");
    }
    const double b1_correction = 1.0 - std::pow(b1, static_cast<double>(step));
    const double b2_correction = 1.0 - std::pow(b2, static_cast<double>(step));
    if (!(b1_correction > 0.0) || !(b2_correction > 0.0)) {
        throw std::invalid_argument("Linear::adam: bias-correction denominator is zero");
    }

    auto update = [&](std::vector<double>& value,
                      const std::vector<double>& grad,
                      std::vector<double>& moment,
                      std::vector<double>& second) {
        for (std::size_t i = 0; i < value.size(); ++i) {
            moment[i] = b1 * moment[i] + (1.0 - b1) * grad[i];
            second[i] = b2 * second[i] + (1.0 - b2) * grad[i] * grad[i];
            const double m_hat = moment[i] / b1_correction;
            const double v_hat = second[i] / b2_correction;
            value[i] -= learning_rate * m_hat / (std::sqrt(v_hat) + eps);
        }
    };
    update(w_, dw_, mw_, vw_);
    update(b_, db_, mb_, vb_);
}

void Linear::copy_params_from(const Linear& other) {
    if (in_ != other.in_ || out_ != other.out_) {
        throw std::invalid_argument("Linear::copy_params_from: shape mismatch");
    }
    w_ = other.w_;
    b_ = other.b_;
}

void Linear::ema_from(const Linear& online, double decay) {
    if (in_ != online.in_ || out_ != online.out_) {
        throw std::invalid_argument("Linear::ema_from: shape mismatch");
    }
    if (!(decay >= 0.0) || !(decay <= 1.0) || !std::isfinite(decay)) {
        throw std::invalid_argument("Linear::ema_from: decay must lie in [0, 1]");
    }
    for (std::size_t i = 0; i < w_.size(); ++i) {
        w_[i] = std::lerp(online.w_[i], w_[i], decay);
    }
    for (std::size_t i = 0; i < b_.size(); ++i) {
        b_[i] = std::lerp(online.b_[i], b_[i], decay);
    }
}

Mlp::Mlp(std::size_t in_features, std::size_t hidden, std::size_t out_features)
    : fc1_(in_features, hidden)
    , fc2_(hidden, out_features) {}

Mlp::Mlp(std::size_t in_features, std::size_t hidden, std::size_t out_features, SplitMix64& rng)
    : fc1_(in_features, hidden, rng)
    , fc2_(hidden, out_features, rng) {}

std::size_t Mlp::param_count() const noexcept {
    return fc1_.param_count() + fc2_.param_count();
}

double Mlp::param(std::size_t index) const {
    if (index < fc1_.param_count()) return fc1_.param(index);
    return fc2_.param(index - fc1_.param_count());
}

void Mlp::set_param(std::size_t index, double value) {
    if (index < fc1_.param_count()) {
        fc1_.set_param(index, value);
        return;
    }
    fc2_.set_param(index - fc1_.param_count(), value);
}

double Mlp::param_grad(std::size_t index) const {
    if (index < fc1_.param_count()) return fc1_.param_grad(index);
    return fc2_.param_grad(index - fc1_.param_count());
}

void Mlp::forward(const double* input, std::size_t batch, double* output) const {
    if (batch == 0) return;
    std::vector<double> pre(batch * fc1_.out_features(), 0.0);
    std::vector<double> act(pre.size(), 0.0);
    fc1_.forward(input, batch, pre.data());
    tanh_forward(pre.data(), pre.size(), act.data());
    fc2_.forward(act.data(), batch, output);
}

void Mlp::forward_train(const double* input, std::size_t batch, double* output) {
    if (batch == 0) {
        hidden_.clear();
        activated_.clear();
        fc1_.forward_train(input, 0, output);
        fc2_.forward_train(input, 0, output);
        return;
    }
    hidden_.assign(batch * fc1_.out_features(), 0.0);
    activated_.assign(hidden_.size(), 0.0);
    fc1_.forward_train(input, batch, hidden_.data());
    tanh_forward(hidden_.data(), hidden_.size(), activated_.data());
    fc2_.forward_train(activated_.data(), batch, output);
}

void Mlp::zero_grad() noexcept {
    fc1_.zero_grad();
    fc2_.zero_grad();
}

void Mlp::backward(const double* d_output, std::size_t batch, double* d_input) {
    if (batch == 0) return;
    if (activated_.size() != batch * fc1_.out_features()) {
        throw std::logic_error("Mlp::backward: activation cache does not match the batch");
    }
    std::vector<double> d_act(activated_.size(), 0.0);
    std::vector<double> d_pre(hidden_.size(), 0.0);
    fc2_.backward(d_output, batch, d_act.data());
    tanh_backward(d_act.data(), activated_.data(), d_act.size(), d_pre.data());
    fc1_.backward(d_pre.data(), batch, d_input);
}

double Mlp::grad_sq_sum() const noexcept {
    return fc1_.grad_sq_sum() + fc2_.grad_sq_sum();
}

void Mlp::scale_grad(double scale) noexcept {
    fc1_.scale_grad(scale);
    fc2_.scale_grad(scale);
}

void Mlp::adam(double learning_rate, double b1, double b2, double eps, std::uint64_t step) {
    fc1_.adam(learning_rate, b1, b2, eps, step);
    fc2_.adam(learning_rate, b1, b2, eps, step);
}

void Mlp::copy_params_from(const Mlp& other) {
    fc1_.copy_params_from(other.fc1_);
    fc2_.copy_params_from(other.fc2_);
}

void Mlp::ema_from(const Mlp& online, double decay) {
    fc1_.ema_from(online.fc1_, decay);
    fc2_.ema_from(online.fc2_, decay);
}

}  // namespace shannon::jepa
