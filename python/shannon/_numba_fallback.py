# =============================================================================
# Shannon — Pure Python/Numba/C++ Fallback Entropy Kernels
#
# Three-tier backend:
#   1. C++ _core module (if compiled) — SIMD+OpenMP accelerated
#   2. Numba JIT-compiled (if numba installed) — near-C++ performance
#   3. Pure NumPy — always available
#
# Follows FlexAIDdS _HAS_CORE graceful degradation pattern.
#
# Copyright 2024-2026 Louis-Philippe Morency
# Licensed under the Apache License, Version 2.0
# =============================================================================

from __future__ import annotations

import numpy as np
from numpy.typing import ArrayLike

# ── Tier 0: C++ accelerated backend ──────────────────────────────────────────

_USE_CPP = False

try:
    from shannon._core import (
        shannon_entropy as _cpp_entropy,
        shannon_entropy_from_logits as _cpp_entropy_logits,
    )
    _USE_CPP = True
except ImportError:
    pass

# ── Helpers ──────────────────────────────────────────────────────────────────


def _ensure_float64_1d(x: ArrayLike) -> np.ndarray:
    """Convert to float64 1-D C-contiguous array, avoiding copy if already suitable."""
    if isinstance(x, np.ndarray) and x.dtype == np.float64 and x.ndim == 1 and x.flags['C_CONTIGUOUS']:
        return x
    return np.asarray(x, dtype=np.float64).ravel()


# ── Tier 2: Pure NumPy fallback (always available) ───────────────────────────


def _numpy_from_probs(probs: np.ndarray) -> float:
    """H = -sum(p_i * log2(p_i)), convention 0*log(0) = 0."""
    mask = probs > 1e-300
    if not np.any(mask):
        return 0.0
    h = -np.sum(probs[mask] * np.log2(probs[mask]))
    return float(max(0.0, h))


# Mirrors shannon::kernels::configurational_entropy
# (src/shannon/entropy_algorithm.hpp:67-115). Both the logits entry point and
# the configurational entry point compute this same quantity, so they share it.
_LN2 = 0.693147180559945309417


def _logsumexp_entropy_bits(x: np.ndarray) -> float:
    """Shannon entropy in bits of softmax(x), by the C++ kernel's contract.

    Non-finite handling, matching entropy_algorithm.hpp exactly:

      * any +inf logit is a certain token, so H = 0 (collapse);
      * -inf and NaN logits are masked out and the entropy is taken over the
        remaining finite support, so ``[0, -inf, 0, 0]`` gives ``log2(3)``;
      * an empty finite support gives H = 0;
      * a non-positive or NaN partition function gives H = 0.

    The previous implementations took the max over *all* entries and then
    formed ``sum(x * exp(x - max))`` with the unshifted ``x``, so a single
    -inf logit — what a masked vocabulary writes, i.e. the ordinary case —
    produced the term ``-inf * 0`` and the function returned NaN
    (``_numpy_from_logits``) or silently 0.0, which reads as total collapse
    (``_numpy_configurational_entropy``), where the C++ kernel returned
    log2(k) over the k live tokens.
    """
    x = np.asarray(x, dtype=np.float64)
    if x.size <= 1:
        return 0.0

    if np.any(np.isposinf(x)):
        return 0.0
    finite = np.isfinite(x)
    if not np.any(finite):
        return 0.0

    # max over the finite support only, so the shift never produces inf - inf
    shifted = x - np.max(x[finite])
    live = np.isfinite(shifted)
    if not np.any(live):
        return 0.0

    s = shifted[live]
    exp_s = np.exp(s)
    partition = float(np.sum(exp_s))
    if not partition > 0.0:
        return 0.0
    weighted = float(np.sum(s * exp_s))
    return max(0.0, float(np.log2(partition) - weighted / (partition * _LN2)))


def _numpy_from_logits(logits: np.ndarray) -> float:
    """Fused log-sum-exp softmax + entropy. No intermediate prob vector."""
    return _logsumexp_entropy_bits(logits)


def _numpy_configurational_entropy(log_weights: np.ndarray) -> float:
    """Log-sum-exp Shannon configurational entropy from unnormalized log-weights."""
    return _logsumexp_entropy_bits(log_weights)


def _numpy_from_logprobs(logprobs: np.ndarray) -> float:
    """Compute entropy from log-probabilities (base e)."""
    LOG2E = 1.44269504088896340736
    p = np.exp(logprobs)
    mask = p > 1e-300
    if not np.any(mask):
        return 0.0
    h = -np.sum(p[mask] * logprobs[mask] * LOG2E)
    return float(max(0.0, h))


# ── Tier 1: Numba JIT-compiled (if available) ────────────────────────────────

_USE_NUMBA = False

if not _USE_CPP:
    try:
        import numba
        from numba import njit  # type: ignore[import-untyped]

        # No fastmath anywhere in this tier. These kernels' correctness rests
        # on IEEE semantics that the flag licenses LLVM to discard (nnan, ninf,
        # reassoc): exp(-inf) -> +0 for a masked vocabulary, and the p > 1e-300
        # guard that keeps 0 * log(0) out of the sum. The C++ side goes further
        # and turns fp-contract off outright in collapse_detector.cpp:92; the
        # Python tier must not be looser than the thing it falls back for.
        #
        # prange is gone too: without parallel=True numba degrades it to range,
        # so the loops below got no parallelism while looking like they carried
        # racy reductions.
        @njit(cache=True)  # type: ignore[misc]
        def _numba_from_probs_numba(probs: np.ndarray) -> float:
            n = probs.shape[0]
            if n == 0:
                return 0.0
            h = 0.0
            for i in range(n):
                if probs[i] > 1e-300:
                    h -= probs[i] * np.log2(probs[i])
            return max(0.0, h)

        @njit(cache=True)  # type: ignore[misc]
        def _numba_logsumexp_entropy_bits(x: np.ndarray) -> float:
            """Same contract as _logsumexp_entropy_bits, loop form."""
            n = x.shape[0]
            if n <= 1:
                return 0.0

            max_x = -np.inf
            any_finite = False
            for i in range(n):
                v = x[i]
                if v == np.inf:
                    return 0.0  # certain token
                if np.isfinite(v):
                    any_finite = True
                    if v > max_x:
                        max_x = v
            if not any_finite:
                return 0.0

            partition = 0.0
            weighted = 0.0
            for i in range(n):
                shifted = x[i] - max_x
                if not np.isfinite(shifted):
                    continue
                e = np.exp(shifted)
                partition += e
                weighted += shifted * e

            if not (partition > 0.0):
                return 0.0
            LN2 = 0.693147180559945309417
            h = np.log2(partition) - weighted / (partition * LN2)
            if h < 0.0:
                return 0.0
            return h

        @njit(cache=True)  # type: ignore[misc]
        def _numba_from_logits_numba(logits: np.ndarray) -> float:
            return _numba_logsumexp_entropy_bits(logits)

        @njit(cache=True)  # type: ignore[misc]
        def _numba_configurational_entropy_numba(log_weights: np.ndarray) -> float:
            return _numba_logsumexp_entropy_bits(log_weights)

        @njit(cache=True)  # type: ignore[misc]
        def _numba_from_logprobs_numba(logprobs: np.ndarray) -> float:
            n = logprobs.shape[0]
            if n == 0:
                return 0.0
            LOG2E = 1.44269504088896340736
            h = 0.0
            for i in range(n):
                p = np.exp(logprobs[i])
                if p > 1e-300:
                    h -= p * logprobs[i] * LOG2E
            return max(0.0, h)

        _USE_NUMBA = True

    except ImportError:
        pass


# ── Public API: unified dispatch across all tiers ────────────────────────────


def shannon_entropy(probs: ArrayLike) -> float:
    """Compute Shannon entropy from a normalized probability distribution."""
    if _USE_CPP:
        return float(_cpp_entropy(_ensure_float64_1d(probs)))
    arr = _ensure_float64_1d(probs)
    if _USE_NUMBA:
        return float(_numba_from_probs_numba(arr))
    return _numpy_from_probs(arr)


def shannon_entropy_from_logits(logits: ArrayLike) -> float:
    """Compute Shannon entropy from unnormalized logits (fused log-sum-exp)."""
    if _USE_CPP:
        return float(_cpp_entropy_logits(_ensure_float64_1d(logits)))
    arr = _ensure_float64_1d(logits)
    if _USE_NUMBA:
        return float(_numba_from_logits_numba(arr))
    return _numpy_from_logits(arr)


def shannon_configurational_entropy(log_weights: ArrayLike) -> float:
    """Compute Shannon configurational entropy from unnormalized log-weights.

    Uses log-sum-exp for numerical stability. Returns entropy in bits.
    """
    arr = _ensure_float64_1d(log_weights)
    if _USE_NUMBA:
        return float(_numba_configurational_entropy_numba(arr))
    return _numpy_configurational_entropy(arr)


def shannon_entropy_from_logprobs(logprobs: ArrayLike) -> float:
    """Compute Shannon entropy from log-probabilities (base e)."""
    arr = _ensure_float64_1d(logprobs)
    if _USE_NUMBA:
        return float(_numba_from_logprobs_numba(arr))
    return _numpy_from_logprobs(arr)


def get_backend() -> str:
    """Return the active computation backend name."""
    if _USE_CPP:
        return "cpp"
    if _USE_NUMBA:
        return "numba"
    return "numpy"


# Backwards compat alias
get_fallback_backend = get_backend
