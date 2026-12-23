#!/usr/bin/env bash
# test_neon_qemu.sh — Cross-compile and validate the NEON entropy kernels
# under qemu-aarch64 on an x86_64 host.
#
# This makes the NEON transcendental kernels (simd_exp.hpp / simd_log2.hpp
# NEON sections, entropy_neon.cpp) testable in CI without ARM hardware:
# accuracy vs libm, equivalence vs the scalar reference kernels, and analytic
# ground truths all run under emulation. QEMU emulates instruction semantics
# faithfully, so accuracy/correctness results transfer to real hardware;
# PERFORMANCE numbers under QEMU are meaningless — benchmark on real Apple
# Silicon / Graviton for those.
#
# Requirements (Ubuntu/Debian):
#   apt-get install g++-aarch64-linux-gnu qemu-user-static
#
# Usage: scripts/test_neon_qemu.sh
#
# Apache-2.0 © 2026 Le Bonhomme Pharma
set -euo pipefail

cd "$(dirname "$0")/.."

CXX=${CROSS_CXX:-aarch64-linux-gnu-g++}
QEMU=${QEMU:-qemu-aarch64-static}

command -v "$CXX"  >/dev/null || { echo "missing $CXX (apt-get install g++-aarch64-linux-gnu)"; exit 2; }
command -v "$QEMU" >/dev/null || { echo "missing $QEMU (apt-get install qemu-user-static)"; exit 2; }

# src/shannon/config.hpp is checked in and is the only config header, so -I src
# below is all this needs. This block used to sed src/shannon/config.hpp.in into
# a temporary directory; that template was deleted along with the configure_file()
# that consumed it, and because the build/generated tree no longer exists either,
# the branch was always taken and `set -euo pipefail` aborted the script on the
# missing input. No workflow runs this script, so nothing caught it.

OUT=$(mktemp -d)
STD="${SHANNON_CXX_STANDARD:-23}"
echo "cross-compiling NEON kernel tests ($CXX, -std=c++${STD})..."
"$CXX" -std="c++${STD}" -O2 -static \
    -DSHANNON_USE_NEON \
    -I src \
    tests/cpp/test_neon_kernels.cpp \
    src/shannon/entropy_neon.cpp \
    src/shannon/entropy_scalar.cpp \
    -o "$OUT/test_neon_kernels"

echo "running under $QEMU..."
"$QEMU" "$OUT/test_neon_kernels"
