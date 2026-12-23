// config.hpp — Shannon compile-time constants and configuration
//
// Pure C++20 entropy collapse detection — Le Bonhomme Pharma / NRGlab
// Ported from FlexAIDdS configurational entropy engine
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#pragma once

#include <cstddef>
#include <cstdint>

namespace shannon {

// ─── Mathematical constants ──────────────────────────────────────────────────

inline constexpr double kLn2     = 0.693147180559945309417;    // ln(2)
inline constexpr double kLog2E   = 1.44269504088896340736;     // log₂(e) = 1/ln(2)
inline constexpr double kEpsilon = 1e-300;                      // numerical floor

// ─── Default detection parameters ────────────────────────────────────────────

inline constexpr double      kDefaultCollapseThreshold  = -3.2;  // bits (ordering)
inline constexpr double      kDefaultExpansionThreshold  = +3.2;  // bits (disordering)
inline constexpr std::size_t kDefaultWindowSize         = 8;     // sliding window
inline constexpr std::size_t kDefaultOscillationWindow  = 5;     // tokens for oscillation detection
inline constexpr int         kDefaultTurboQuantBits      = 4;    // 4-bit quantization
inline constexpr int         kDefaultSustainedCount      = 3;    // consecutive collapses for escalation
inline constexpr double      kDefaultCooldownSeconds     = 5.0;  // min time between escalated actions

// ─── Version ─────────────────────────────────────────────────────────────────
//
// This header is the single source of truth for the C++ version constants and
// is compiled by both build systems. There was a config.hpp.in alongside it
// that CMake expanded into generated/shannon/config.hpp, but
// target_include_directories listed src/ first, so the generated copy was
// never reachable and this file won the lookup — which is why these constants
// read 2.0.0 while VERSION, pyproject.toml, python/shannon/__init__.py and
// CMakeLists.txt all said 2.1.0. setup.py never saw the generated directory at
// all, so generation could not have been the answer for pip either. The
// template is gone; scripts/check_version_align.py now reads these three
// constants, so drift fails CI instead of compiling.
//
// Keep in step with VERSION, pyproject.toml, python/shannon/__init__.py,
// CMakeLists.txt project(... VERSION) and src/bindings.cpp.

inline constexpr int kVersionMajor = 2;
inline constexpr int kVersionMinor = 1;
inline constexpr int kVersionPatch = 0;

}  // namespace shannon
