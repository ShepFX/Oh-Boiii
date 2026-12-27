#include <std_include.hpp>

#include "report.hpp"

#include <game/game.hpp>

#include <utils/io.hpp>

namespace fsr::report {
namespace {
constexpr uint32_t FRAMES_TO_WAIT = 600;
constexpr size_t MAX_LINES = 1500;
// Fullscreen shaders get at most a position and a texture coordinate
constexpr uint32_t MAX_SHADER_INPUTS = 2;

std::atomic_bool recording{false};
std::mutex mutex;
std::vector<std::string> lines;
std::map<std::string, uint32_t> counts;
std::unordered_map<ID3D11PixelShader *, std::vector<uint8_t>> shaders;
std::unordered_set<ID3D11PixelShader *> used_shaders;

uint32_t count_inputs(const uint8_t *data, const size_t size) {
  uint32_t chunks = 0;
  if (size < 32) {
    return UINT32_MAX;
  }
  std::memcpy(&chunks, data + 28, sizeof(chunks));
  for (size_t i = 0; i < chunks && 36 + i * 4 <= size; ++i) {
    uint32_t chunk = 0;
    std::memcpy(&chunk, data + 32 + i * 4, sizeof(chunk));
    if (static_cast<size_t>(chunk) + 12 <= size &&
        std::memcmp(data + chunk, "ISGN", 4) == 0) {
      uint32_t count = 0;
      std::memcpy(&count, data + chunk + 8, sizeof(count));
      return count;
    }
  }
  return UINT32_MAX;
}

std::string describe_view(ID3D11View *view, const DXGI_FORMAT format) {
  ID3D11Resource *resource = nullptr;
  view->GetResource(&resource);
  ID3D11Texture2D *texture = nullptr;
  std::string text = std::format("format {}", static_cast<int>(format));
  if (resource && SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&texture)))) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    text += std::format(" {}x{} texture {:x}", desc.Width, desc.Height,
                        reinterpret_cast<uintptr_t>(texture));
    texture->Release();
  }
  if (resource) {
    resource->Release();
  }
  return text;
}

void save(const std::string &name, const UINT screen_width,
          const UINT screen_height) {
  const std::filesystem::path folder = game::get_appdata_path() / "fsr";
  std::error_code error;
  std::filesystem::create_directories(folder, error);

  const std::lock_guard lock(mutex);
  const auto &config = *game::r::vidConfig;
  std::string text = std::format(
      "screen {}x{}\nscene {}x{}\ndisplay {}x{}\nview {}x{}\n", screen_width,
      screen_height, config.sceneWidth, config.sceneHeight, config.displayWidth,
      config.displayHeight, config.viewWidth, config.viewHeight);
  if (*game::r_sceneresolutionmultiplier) {
    text += std::format(
        "render resolution {} (setting type {})\n",
        game::r_sceneresolutionmultiplier->get_int(),
        static_cast<int>(game::r_sceneresolutionmultiplier->type()));
  }
  for (const auto &[call, number] : counts) {
    text += std::format("{} x {}\n", number, call);
  }
  for (const std::string &line : lines) {
    text += "\n" + line + "\n";
  }
  utils::io::write_file(folder / (name + ".txt"), text);

  for (ID3D11PixelShader *shader : used_shaders) {
    if (const auto entry = shaders.find(shader); entry != shaders.end()) {
      utils::io::write_file_bytes(
          folder / std::format("{}_{:x}.dxbc", name,
                               reinterpret_cast<uintptr_t>(shader)),
          entry->second);
    }
  }
  lines.clear();
  counts.clear();
  used_shaders.clear();
  printf("[FSR] Wrote a report to %s\n", folder.string().c_str());
}
} // namespace

bool active() { return recording; }

void count(const char *call) {
  if (recording) {
    const std::lock_guard lock(mutex);
    ++counts[call];
  }
}

void remember_shader(ID3D11PixelShader *shader, const void *bytecode,
                     const size_t size) {
  const auto *data = static_cast<const uint8_t *>(bytecode);
  if (count_inputs(data, size) <= MAX_SHADER_INPUTS) {
    const std::lock_guard lock(mutex);
    shaders[shader].assign(data, data + size);
  }
}

void add_draw(ID3D11DeviceContext *context, const std::string_view call,
              const UINT vertices, const std::string_view result) {
  std::string line = std::format("{} {} -> {}\n", call, vertices, result);

  std::array<ID3D11RenderTargetView *, 4> targets{};
  context->OMGetRenderTargets(4, targets.data(), nullptr);
  for (ID3D11RenderTargetView *target : targets) {
    if (target) {
      D3D11_RENDER_TARGET_VIEW_DESC desc{};
      target->GetDesc(&desc);
      line += "  to   " + describe_view(target, desc.Format) + "\n";
      target->Release();
    }
  }

  std::array<ID3D11ShaderResourceView *, 8> inputs{};
  context->PSGetShaderResources(0, 8, inputs.data());
  for (size_t i = 0; i < inputs.size(); ++i) {
    if (inputs[i]) {
      D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
      inputs[i]->GetDesc(&desc);
      line +=
          std::format("  in{}  {}\n", i, describe_view(inputs[i], desc.Format));
      inputs[i]->Release();
    }
  }

  D3D11_VIEWPORT viewport{};
  UINT viewports = 1;
  context->RSGetViewports(&viewports, &viewport);
  ID3D11PixelShader *shader = nullptr;
  context->PSGetShader(&shader, nullptr, nullptr);
  line += std::format("  viewport {}x{} shader {:x}", viewport.Width,
                      viewport.Height, reinterpret_cast<uintptr_t>(shader));
  if (shader) {
    shader->Release();
  }

  const std::lock_guard lock(mutex);
  if (lines.size() < MAX_LINES) {
    lines.push_back(std::move(line));
    used_shaders.insert(shader);
  }
}

void add_dispatch(ID3D11DeviceContext *context, const UINT x, const UINT y,
                  const UINT z) {
  std::string line = std::format("Dispatch {} {} {}", x, y, z);
  std::array<ID3D11ShaderResourceView *, 8> inputs{};
  context->CSGetShaderResources(0, 8, inputs.data());
  for (size_t i = 0; i < inputs.size(); ++i) {
    if (inputs[i]) {
      D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
      inputs[i]->GetDesc(&desc);
      line +=
          std::format("\n  in{}  {}", i, describe_view(inputs[i], desc.Format));
      inputs[i]->Release();
    }
  }
  std::array<ID3D11UnorderedAccessView *, 4> outputs{};
  context->CSGetUnorderedAccessViews(0, 4, outputs.data());
  for (ID3D11UnorderedAccessView *output : outputs) {
    if (output) {
      D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
      output->GetDesc(&desc);
      line += "\n  to   " + describe_view(output, desc.Format);
      output->Release();
    }
  }
  const std::lock_guard lock(mutex);
  if (lines.size() < MAX_LINES) {
    lines.push_back(std::move(line));
  }
}

void end_frame(const bool fsr_on, const UINT screen_width,
               const UINT screen_height) {
  static bool saved[2]{};
  static bool was_in_match = false;
  static uint32_t frames = 0;

  const bool in_match = game::com::Com_IsInGame();
  if (recording) {
    recording = false;
    saved[was_in_match] = true;
    save(was_in_match ? "match" : "menu", screen_width, screen_height);
  }
  if (!fsr_on || in_match != was_in_match) {
    was_in_match = in_match;
    frames = 0;
    return;
  }
  if (!saved[in_match] && ++frames >= FRAMES_TO_WAIT) {
    frames = 0;
    recording = true;
  }
}
} // namespace fsr::report
