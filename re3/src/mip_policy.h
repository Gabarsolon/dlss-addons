#pragma once
#include <array>
#include <bitset>
#include <regex>
#include <sstream>
#include <string>

namespace mip {
// CPU-only information about every resource sampled by each pixel sampler.
// A sampler shared with an explicit-LOD, comparison or non-2D read is excluded.
struct Plan {
    std::array<std::bitset<128>, 16> textures{};
    std::bitset<16> blocked{};
    bool valid = false;
    bool allows(unsigned sampler, const std::bitset<128> &materials) const {
        return valid && sampler < 16 && !blocked[sampler] && textures[sampler].any() &&
            (textures[sampler] & ~materials).none();
    }
};

inline Plan analyze(const std::string &assembly) {
    Plan result;
    std::bitset<128> textures2d;
    static const std::regex declaration(R"(^\s*dcl_resource_texture2d\s+\([^)]*\)\s+t(\d+)\s*$)");
    static const std::regex operands(R"(\bt(\d+)(?:\.[xyzw]+)?\s*,\s*s(\d+)(?:\.[xyzw]+)?(?:\s*,|\s*$))");
    std::istringstream input(assembly);
    std::string line;
    std::smatch match;
    bool pixel = false;
    while (std::getline(input, line)) {
        std::istringstream tokens(line);
        std::string op;
        tokens >> op;
        if (op == "ps_5_0" || op == "ps_4_0" || op == "ps_4_1") pixel = true;
        if (std::regex_match(line, match, declaration)) {
            const auto resource = std::stoul(match[1]);
            if (resource >= 128) return {};
            textures2d.set(resource);
        }
        if (op.rfind("sample", 0) != 0 && op.rfind("gather", 0) != 0) continue;
        // Dynamic resource/sampler indexing or an unfamiliar instruction fails closed.
        if (!std::regex_search(line, match, operands)) return {};
        const auto texture = std::stoul(match[1]), sampler = std::stoul(match[2]);
        if (texture >= 128 || sampler >= 16) return {};
        result.textures[sampler].set(texture);
        const auto suffix = op.find("_indexable");
        const auto instruction = op.substr(0, suffix);
        if ((instruction != "sample" && instruction != "sample_b") || !textures2d[texture])
            result.blocked.set(sampler);
    }
    result.valid = pixel;
    return result;
}
}
