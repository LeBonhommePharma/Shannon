#!/usr/bin/env python3
"""Assert product version is consistent across packaging sources.

Exit 0 when VERSION, pyproject.toml [project].version, python/shannon
__version__, CMake project VERSION, the C++ constants in
src/shannon/config.hpp and the __version__ attribute set in src/bindings.cpp
all match. Optional --expect X.Y.Z.

The last two were added after they were found disagreeing with the other four:
config.hpp read 2.0.0 and bindings.cpp read 0.2.0 while this script reported
"aligned" on 2.1.0, because it did not look at either of the two files that
actually compile into the library and the Python extension.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read_version_file() -> str:
    return (ROOT / "VERSION").read_text(encoding="utf-8").strip()


def read_pyproject() -> str:
    text = (ROOT / "pyproject.toml").read_text(encoding="utf-8")
    in_project = False
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("[") and s.endswith("]"):
            in_project = s == "[project]"
            continue
        if in_project and s.startswith("version") and "=" in s:
            return s.split("=", 1)[1].strip().strip("\"'")
    raise SystemExit("pyproject.toml [project].version not found")


def read_init() -> str:
    text = (ROOT / "python" / "shannon" / "__init__.py").read_text(encoding="utf-8")
    m = re.search(r'^__version__\s*=\s*["\']([^"\']+)["\']', text, re.M)
    if not m:
        raise SystemExit("python/shannon/__init__.py __version__ not found")
    return m.group(1)


def read_cmake() -> str:
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"project\s*\(\s*shannon\s+VERSION\s+([0-9][^)\s]*)", text, re.I)
    if not m:
        raise SystemExit("CMakeLists.txt project VERSION not found")
    return m.group(1)


def read_config_hpp() -> str:
    """The C++ constants that compile into the library and into _core."""
    text = (ROOT / "src" / "shannon" / "config.hpp").read_text(encoding="utf-8")
    parts = []
    for field in ("kVersionMajor", "kVersionMinor", "kVersionPatch"):
        m = re.search(rf"{field}\s*=\s*(\d+)\s*;", text)
        if not m:
            raise SystemExit(f"src/shannon/config.hpp {field} not found")
        parts.append(m.group(1))
    return ".".join(parts)


def read_bindings() -> str:
    """What `shannon._core.__version__` reports.

    Accepts the derived form (built from the config.hpp constants) as well as a
    string literal, so this check keeps working if the expression changes shape.
    """
    text = (ROOT / "src" / "bindings.cpp").read_text(encoding="utf-8")
    m = re.search(r'm\.attr\("__version__"\)\s*=\s*"([^"]+)"\s*;', text)
    if m:
        return m.group(1)
    if re.search(
        r'm\.attr\("__version__"\)\s*=(?:[^;]*?)kVersionMajor(?:[^;]*?)'
        r"kVersionMinor(?:[^;]*?)kVersionPatch",
        text,
        re.S,
    ):
        return read_config_hpp()
    raise SystemExit("src/bindings.cpp __version__ assignment not recognised")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--expect", default=None, help="Expected version (e.g. 2.1.0)")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    versions = {
        "VERSION": read_version_file(),
        "pyproject": read_pyproject(),
        "init": read_init(),
        "cmake": read_cmake(),
        "config.hpp": read_config_hpp(),
        "bindings.cpp": read_bindings(),
    }
    unique = set(versions.values())
    ok = len(unique) == 1
    expected = args.expect
    if expected is not None:
        ok = ok and unique == {expected}

    if args.json:
        import json

        print(json.dumps({"ok": ok, "versions": versions, "expect": expected}, indent=2))
    else:
        for k, v in versions.items():
            print(f"{k:13} {v}")
        if expected:
            print(f"{'expect':13} {expected}")
        print("aligned" if ok else "MISMATCH")

    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
