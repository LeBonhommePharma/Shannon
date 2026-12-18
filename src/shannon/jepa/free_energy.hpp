// free_energy.hpp — Latent −TΔS floor for Shannon_JEPA
//
// The training regulariser is the free-energy cost of a collapsed latent
// ensemble, not a per-dimension standard-deviation hinge.
//
// Let p be Boltzmann weights of the ensemble (uniform when the caller does
// not supply CF weights). Let Σ be the weighted covariance of the latent
// vectors. Its normalised eigenvalues π_k = λ_k / tr(Σ) are the occupancy
// of the ensemble. Their Shannon entropy H_spec is zero exactly when the
// cloud has rank at most one, at every scale. A line scaled so that every
// marginal standard deviation clears a fixed floor still has H_spec = 0.
//
// The bit shift uses the ledger map
//   ΔS = k_B ln(2) (H_spec − log2 r_max)
//   penalty = −T ΔS
// with T in Kelvin and k_B = kBoltzmannKcalPerMolPerKelvin. r_max is
// min(dim, n−1), the largest rank a centred cloud of n vectors can have.
// No gamma and no extra multiplier sit in front of −TΔS.
//
// CF energies, when supplied, are reported as ΔH = Σ p_i E_i. They do not
// enter the penalty and they are not reordered. Gradients, when requested,
// flow only into the latent coordinates. Boltzmann weights are treated as
// constants.
//
// The post-training ledger calls this same function and does not back-
// propagate. That audit stays read-only.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include "shannon/jepa/jepa.hpp"

#include <cstddef>

namespace shannon::jepa {

struct LatentFreeEnergy {
    double entropy_bits = 0.0;
    double reference_bits = 0.0;
    double entropy_shift_bits = 0.0;
    double delta_s = 0.0;
    double t_delta_s = 0.0;
    double delta_h = 0.0;
    double delta_g = 0.0;
    double penalty = 0.0;
    std::size_t rank_max = 0;
    double leading_eigenvalue_fraction = 0.0;
};

// latents is row-major n × dim. weights and energies may be null.
// latent_gradient, when non-null, receives ∂penalty/∂latents added to
// its current contents (n × dim).
[[nodiscard]] LatentFreeEnergy latent_free_energy(
    const double* latents,
    const double* weights,
    std::size_t n,
    std::size_t dim,
    double temperature_K,
    const double* energies = nullptr,
    double* latent_gradient = nullptr);

}  // namespace shannon::jepa
