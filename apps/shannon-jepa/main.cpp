// main.cpp — shannon-jepa CLI
//
//   shannon-jepa ablation [options]
//   shannon-jepa train --entropy-collapse on|off [options]
//
// The ablation subcommand runs entropy collapse ON and OFF on identical
// complexes and an identical seed, then prints comparable metrics.
//
// Apache-2.0 © 2026 Le Bonhomme Pharma
#include "shannon/jepa.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

void print_usage(const char* prog) {
    std::fprintf(stderr,
        "shannon-jepa — Shannon_JEPA latent predictor\n"
        "\n"
        "Usage:\n"
        "  %s ablation [options]\n"
        "  %s train --entropy-collapse on|off [options]\n"
        "\n"
        "Options:\n"
        "  --seed <u64>            RNG seed (default 1)\n"
        "  --steps <n>             Optimiser steps (default 30)\n"
        "  --batch-size <n>        Complexes per step (default 4)\n"
        "  --samples <n>           Synthetic complexes (default 32)\n"
        "  --poses <n>             Poses per complex (default 64)\n"
        "  --flat-prefix <n>       Leading high-entropy complexes (default 16)\n"
        "  --temperature <K>       Thermodynamic temperature (default 298)\n"
        "  --lr <rate>             Adam learning rate (default 1e-3)\n"
        "  --loss <kind>           smooth_l1 | l2 | normalized_l2 (default smooth_l1)\n"
        "  --json                  Write JSON instead of the text table\n"
        "  --output <path>         Also write the report to this path\n"
        "  --skip-determinism      Do not repeat each arm to check the seed\n"
        "  -h, --help              Show this help\n"
        "\n"
        "Loss is a latent-space distance. It is not Cartesian RMSD.\n"
        "ΔG = ΔH - TΔS when entropy collapse is ON, and ΔG = ΔH when it is OFF.\n"
        "CF remains the primary score on both arms.\n"
        "\n"
        "Apache-2.0 © 2026 Le Bonhomme Pharma\n",
        prog, prog);
}

bool parse_u64(const char* text, std::uint64_t& out) {
    if (text == nullptr || *text == '\0') return false;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') return false;
    out = static_cast<std::uint64_t>(value);
    return true;
}

bool parse_size(const char* text, std::size_t& out) {
    std::uint64_t value = 0;
    if (!parse_u64(text, value)) return false;
    out = static_cast<std::size_t>(value);
    return true;
}

bool parse_double(const char* text, double& out) {
    if (text == nullptr || *text == '\0') return false;
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0') return false;
    out = value;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 2;
    }
    const std::string command = argv[1];
    if (command == "-h" || command == "--help") {
        print_usage(argv[0]);
        return 0;
    }
    if (command != "ablation" && command != "train") {
        std::fprintf(stderr, "unknown command '%s'\n", command.c_str());
        print_usage(argv[0]);
        return 2;
    }

    shannon::jepa::AblationConfig config;
    bool json = false;
    bool skip_determinism = false;
    std::string output;
    shannon::jepa::EntropyCollapseMode train_mode = shannon::jepa::EntropyCollapseMode::Off;
    bool train_mode_set = false;

    for (int i = 2; i < argc; ++i) {
        const char* arg = argv[i];
        auto need = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", flag);
                return nullptr;
            }
            return argv[++i];
        };
        try {
            if (std::strcmp(arg, "--json") == 0) {
                json = true;
            } else if (std::strcmp(arg, "--skip-determinism") == 0) {
                skip_determinism = true;
            } else if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
                print_usage(argv[0]);
                return 0;
            } else if (std::strcmp(arg, "--seed") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_u64(value, config.seed)) return 2;
            } else if (std::strcmp(arg, "--steps") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_size(value, config.steps)) return 2;
            } else if (std::strcmp(arg, "--batch-size") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_size(value, config.batch_size)) return 2;
            } else if (std::strcmp(arg, "--samples") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_size(value, config.n_samples)) return 2;
            } else if (std::strcmp(arg, "--poses") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_size(value, config.n_poses)) return 2;
            } else if (std::strcmp(arg, "--flat-prefix") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_size(value, config.flat_prefix)) return 2;
            } else if (std::strcmp(arg, "--temperature") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_double(value, config.temperature_K)) return 2;
            } else if (std::strcmp(arg, "--lr") == 0) {
                const char* value = need(arg);
                if (value == nullptr || !parse_double(value, config.learning_rate)) return 2;
            } else if (std::strcmp(arg, "--loss") == 0) {
                const char* value = need(arg);
                if (value == nullptr) return 2;
                config.loss = shannon::jepa::parse_loss_kind(value);
            } else if (std::strcmp(arg, "--entropy-collapse") == 0) {
                const char* value = need(arg);
                if (value == nullptr) return 2;
                train_mode = shannon::jepa::parse_entropy_collapse(value);
                train_mode_set = true;
            } else if (std::strcmp(arg, "--output") == 0) {
                const char* value = need(arg);
                if (value == nullptr) return 2;
                output = value;
            } else {
                std::fprintf(stderr, "unknown option %s\n", arg);
                return 2;
            }
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s\n", ex.what());
            return 2;
        }
    }

    if (skip_determinism) config.verify_determinism = false;

    try {
        std::string payload;
        int status = 0;
        if (command == "ablation") {
            const shannon::jepa::AblationReport report = shannon::jepa::run_ablation(config);
            payload = json ? shannon::jepa::ablation_report_json(report)
                           : shannon::jepa::ablation_report_text(report);
            if (!report.hierarchy_ok || !report.cf_best_identical || !report.delta_h_identical ||
                !report.entropy_bits_identical || !report.delta_g_differs ||
                !report.deterministic_repeat) {
                status = 1;
            }
        } else {
            if (!train_mode_set) {
                std::fprintf(stderr, "train requires --entropy-collapse on|off\n");
                return 2;
            }
            const shannon::jepa::AblationReport report = shannon::jepa::run_ablation(config);
            const shannon::jepa::ArmReport& arm =
                (train_mode == shannon::jepa::EntropyCollapseMode::On) ? report.on : report.off;
            const std::string body = json ? shannon::jepa::ablation_report_json(report)
                                         : shannon::jepa::ablation_report_text(report);
            std::ostringstream prefix;
            prefix.setf(std::ios::fmtflags(0), std::ios::floatfield);
            prefix.precision(17);
            prefix << "train entropy_collapse=" << shannon::jepa::entropy_collapse_name(train_mode)
                   << "\nselected_latent_loss=" << arm.latent_loss
                   << "\nselected_delta_g=" << arm.delta_g
                   << "\n";
            payload = prefix.str() + body;
            if (!report.hierarchy_ok || !report.deterministic_repeat) status = 1;
        }
        std::cout << payload;
        if (!output.empty()) {
            std::ofstream file(output);
            if (!file) {
                std::fprintf(stderr, "cannot write %s\n", output.c_str());
                return 2;
            }
            file << payload;
        }
        return status;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "shannon-jepa: %s\n", ex.what());
        return 2;
    }
}
