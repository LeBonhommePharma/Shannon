# Copyright 2024-2026 Louis-Philippe Morency & Contributors
# SPDX-License-Identifier: Apache-2.0

"""The benchmark scripts must keep up with the API they measure.

Both crashed for months behind a green CI job: one called a binding that did
not exist, the other imported names a refactor had renamed.
"""

import importlib.util
import json
import sys
from pathlib import Path

import numpy as np
import pytest

BENCHMARKS = Path(__file__).resolve().parents[2] / "benchmarks"


def _load(name):
    spec = importlib.util.spec_from_file_location(name, BENCHMARKS / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_sensitivity_bench_sees_the_collapse_it_plants():
    result = _load("bench_sensitivity").bench_collapse_sensitivity(n_trials=2)
    assert result["any_token"] == {
        "fired_after_onset": 2,
        "fired_before_onset": 0,
        "fired_without_collapse": 0,
        "sensitivity": 1.0,
        "fpr": 0.0,
    }


def test_sensitivity_bench_times_the_numpy_kernel():
    bench = _load("bench_sensitivity")
    timings = bench.bench_entropy_throughput(bench._numpy_from_logits, [100], n_iters=1)
    assert list(timings) == [100]


def test_matrix_bench_fails_when_there_is_nothing_to_measure(monkeypatch, capsys):
    monkeypatch.setitem(sys.modules, "shannon._core", None)
    monkeypatch.setattr(sys, "argv", ["bench_matrix.py", "--json"])
    with pytest.raises(SystemExit) as exit_info:
        _load("bench_matrix").main()
    assert exit_info.value.code == 1
    assert "error" in json.loads(capsys.readouterr().out)


def test_soft_contact_binding_reads_the_live_matrix():
    core = pytest.importorskip("shannon._core", reason="C++ extension not built")
    matrix = core.ShannonEnergyMatrix.instance()
    if matrix.source() != "soft_contact":
        pytest.skip("matrix came from the closed form, so soft_contact() is empty")
    types_i = np.arange(256, dtype=np.uint8)
    types_j = types_i[::-1].copy()
    expected = [matrix.energy(int(i), int(j)) for i, j in zip(types_i, types_j, strict=True)]
    np.testing.assert_allclose(matrix.soft_contact().batch_lookup(types_i, types_j), expected)
