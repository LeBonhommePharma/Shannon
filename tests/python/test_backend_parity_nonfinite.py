"""Backend parity on non-finite logits — the case a masked vocabulary produces.

Before these tests, the Python tiers and the C++ kernel disagreed on the
ordinary case. ``_numpy_from_logits`` took the max over *all* entries and then
formed ``sum(x * exp(x - max))`` with the unshifted ``x``, so a single ``-inf``
logit made the term ``-inf * 0`` and the function returned NaN;
``_numpy_configurational_entropy`` had the same defect but its NaN was clamped
by ``max(0.0, ...)`` into a silent ``0.0``, which reads as total collapse. The
C++ kernel masked the lane and returned ``log2(k)`` over the k live tokens.

Nothing compared the two: ``tests/python/test_detector.py`` checks that the
detector wrapper raises on bad input, never that the entropy backends agree.

``shannon_configurational_entropy`` never takes the C++ path at all (see
``_numba_fallback.shannon_configurational_entropy``), so its answer is whatever
the Python tier says regardless of whether ``_core`` is built.
"""

from __future__ import annotations

import math

import numpy as np
import pytest

from shannon import _numba_fallback as fallback

NEG_INF = -math.inf
POS_INF = math.inf
NAN = math.nan

# log2(3): three live tokens out of four, one masked.
MASKED_VOCAB = ([0.0, NEG_INF, 0.0, 0.0], math.log2(3.0))
# A certain token collapses the distribution.
CERTAIN_TOKEN = ([1.0, POS_INF, 2.0], 0.0)
# No finite support at all.
ALL_NAN = ([NAN, NAN, NAN], 0.0)
ALL_NEG_INF = ([NEG_INF, NEG_INF, NEG_INF], 0.0)
# Non-uniform and non-degenerate, so the value differs for every Renyi order.
NON_UNIFORM = (
    [math.log(0.1), math.log(0.2), math.log(0.3), math.log(0.4)],
    1.8464393446710154,
)

CASES = [MASKED_VOCAB, CERTAIN_TOKEN, ALL_NAN, ALL_NEG_INF, NON_UNIFORM]
CASE_IDS = ["masked_vocab", "certain_token", "all_nan", "all_neg_inf", "non_uniform"]


@pytest.mark.parametrize(("logits", "expected"), CASES, ids=CASE_IDS)
def test_numpy_from_logits_matches_cpp_contract(logits, expected):
    got = fallback._numpy_from_logits(np.asarray(logits, dtype=np.float64))
    assert not math.isnan(got), "a masked or poisoned lane must not produce NaN"
    assert got == pytest.approx(expected, abs=1e-12)


@pytest.mark.parametrize(("logits", "expected"), CASES, ids=CASE_IDS)
def test_numpy_configurational_entropy_matches_cpp_contract(logits, expected):
    got = fallback._numpy_configurational_entropy(np.asarray(logits, dtype=np.float64))
    assert not math.isnan(got)
    assert got == pytest.approx(expected, abs=1e-12)


@pytest.mark.parametrize(("logits", "expected"), CASES, ids=CASE_IDS)
def test_public_api_matches_cpp_contract(logits, expected):
    """Whichever tier is active, the public entry points must agree."""
    arr = np.asarray(logits, dtype=np.float64)
    assert fallback.shannon_entropy_from_logits(arr) == pytest.approx(expected, abs=1e-12)
    assert fallback.shannon_configurational_entropy(arr) == pytest.approx(expected, abs=1e-12)


@pytest.mark.parametrize(("logits", "expected"), CASES, ids=CASE_IDS)
def test_cpp_backend_agrees_when_built(logits, expected):
    core = pytest.importorskip(
        "shannon._core", reason="C++ extension not built in this environment"
    )
    got = core.shannon_entropy_from_logits(np.asarray(logits, dtype=np.float64))
    assert got == pytest.approx(expected, abs=1e-12)


def test_no_runtime_warning_on_non_finite_logits():
    """The old implementation emitted 'invalid value encountered in multiply'."""
    arr = np.asarray([0.0, NEG_INF, 0.0, 0.0], dtype=np.float64)
    with np.errstate(all="raise"):
        fallback._numpy_from_logits(arr)
        fallback._numpy_configurational_entropy(arr)


def test_core_rejects_multidimensional_array():
    """A 2-D array used to be flattened into one distribution with no error."""
    core = pytest.importorskip(
        "shannon._core", reason="C++ extension not built in this environment"
    )
    # Two normalized 4-token distributions. Flattened, they used to come back
    # as one 8-element vector summing to 2, i.e. 4.0 bits, with no error.
    batch = np.full((2, 4), 0.25, dtype=np.float64)
    with pytest.raises(ValueError, match="1-D"):
        core.shannon_entropy(batch)
    # Each row on its own is a valid distribution and still works.
    assert core.shannon_entropy(batch[0]) == pytest.approx(2.0, abs=1e-12)


def test_no_fastmath_on_the_numba_tier():
    """fastmath licenses LLVM to assume no NaN or inf, which these kernels rely on."""
    from pathlib import Path

    source = Path(fallback.__file__).read_text(encoding="utf-8")
    assert "fastmath=True" not in source
