// Translates every shader in a dump to SPIR-V and writes the modules out,
// for checking with the Vulkan SDK's spirv-val (docs/RENDERER_REWRITE.md,
// milestone 3):
//
//   t3r_sm1_check <dump.txt> <out dir>
//
// The dump has one shader per line: "VS" or "PS", then the bytecode as hex
// dwords (the d3d8 probe's shader dump). Each distinct shader is written as
// vs_NN.spv / ps_NN.spv, and pixel shaders a second time with the alpha
// test on (ps_NN_at.spv). A pixel shader that samples a reflection
// (texm3x3vspec / texm3x3tex) gets a cube texture on that stage.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "render/vulkan/sm1.h"

namespace {
bool WriteFile(const std::string& path, const std::vector<uint32_t>& words) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
  return static_cast<bool>(out);
}
}  // namespace

int main(int argc, char** argv) {
  using namespace t3r::render;
  if (argc != 3) {
    std::fprintf(stderr, "usage: t3r_sm1_check <dump.txt> <out dir>\n");
    return 2;
  }
  std::ifstream in(argv[1]);
  if (!in) {
    std::fprintf(stderr, "cannot read %s\n", argv[1]);
    return 2;
  }
  const std::string dir = argv[2];
  std::set<std::vector<uint32_t>> seen;
  int counts[2] = {}, failed = 0;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    std::string kind;
    ls >> kind;
    if (kind != "VS" && kind != "PS") continue;
    std::vector<uint32_t> code;
    std::string hex;
    while (ls >> hex) code.push_back(static_cast<uint32_t>(std::strtoul(hex.c_str(), nullptr, 16)));
    if (code.empty() || !seen.insert(code).second) continue;
    const bool pixel = kind == "PS";
    const int n = counts[pixel]++;

    sm1::Options options;
    if (pixel) {
      // The stage after two texm3x3pads samples a cube map.
      for (size_t i = 1; i < code.size(); ++i) {
        const uint32_t op = code[i] & 0xFFFF;
        if ((op == 0x4A || op == 0x4D) && i + 1 < code.size()) {
          const uint32_t stage = code[i + 1] & 0x7FF;
          if (stage < sm1::kStages) options.texture[stage] = sm1::TextureKind::kCube;
        }
      }
    }
    char name[64];
    std::snprintf(name, sizeof name, "%s_%02d", pixel ? "ps" : "vs", n);
    for (int variant = 0; variant < (pixel ? 2 : 1); ++variant) {
      sm1::Options o = options;
      if (variant == 1) o.alphaFunc = 5;  // GREATER, as the game uses it
      std::vector<uint32_t> spirv;
      std::string error;
      const std::string path = dir + "/" + name + (variant ? "_at" : "") + ".spv";
      if (!sm1::Translate(code.data(), code.size(), o, &spirv, &error)) {
        std::printf("%s: %s\n", name, error.c_str());
        ++failed;
      } else if (!WriteFile(path, spirv)) {
        std::printf("%s: cannot write %s\n", name, path.c_str());
        ++failed;
      }
    }
  }
  std::printf("%d vertex and %d pixel shaders, %d failed\n", counts[0], counts[1], failed);
  return failed ? 1 : 0;
}
