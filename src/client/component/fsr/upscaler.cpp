#include <std_include.hpp>

#include "upscaler.hpp"

#include "shaders/fsr1_bytecode.hpp"

namespace fsr {
namespace {
using Microsoft::WRL::ComPtr;

// {6E2B1C0A-6C5B-4B7E-9E55-2B1F0D3A7C41}
constexpr GUID READS_POSITION_KEY = {
    0x6e2b1c0a,
    0x6c5b,
    0x4b7e,
    {0x9e, 0x55, 0x2b, 0x1f, 0x0d, 0x3a, 0x7c, 0x41}};

// The game may round the size of the picture to a multiple of 8 or 16
constexpr float SIZE_TOLERANCE = 16.0f;
constexpr UINT INPUT_SLOTS = 8;

struct constants {
  std::array<uint32_t, 4> easu[4];
  std::array<uint32_t, 4> rcas;
  float output_texel[2];
  uint32_t linear_output;
  uint32_t padding;
};
static_assert(sizeof(constants) % 16 == 0);

uint32_t bits(const float value) { return std::bit_cast<uint32_t>(value); }

template <typename T> T read_at(const uint8_t *data, const size_t offset) {
  T value{};
  std::memcpy(&value, data + offset, sizeof(value));
  return value;
}

// Looks through the shader's input signature for a pixel position it uses
bool bytecode_reads_position(const uint8_t *data, const size_t size) {
  constexpr size_t header_size = 32;
  constexpr size_t element_size = 24;
  constexpr uint32_t position_value = 1; // D3D_NAME_POSITION
  if (size < header_size || std::memcmp(data, "DXBC", 4) != 0) {
    return false;
  }

  const uint32_t chunk_count = read_at<uint32_t>(data, 28);
  for (size_t i = 0; i < chunk_count; ++i) {
    if (header_size + (i + 1) * 4 > size) {
      return false;
    }
    const size_t chunk = read_at<uint32_t>(data, header_size + i * 4);
    if (chunk + 16 > size) {
      return false;
    }
    if (std::memcmp(data + chunk, "ISGN", 4) != 0) {
      continue;
    }

    const size_t elements = chunk + 16;
    const uint32_t count = read_at<uint32_t>(data, chunk + 8);
    for (size_t j = 0; j < count; ++j) {
      const size_t element = elements + j * element_size;
      if (element + element_size > size) {
        return false;
      }
      if (read_at<uint32_t>(data, element + 8) == position_value &&
          data[element + 21] != 0) {
        return true;
      }
    }
    return false;
  }
  return false;
}

bool shader_reads_position(ID3D11DeviceContext *context) {
  ComPtr<ID3D11PixelShader> shader;
  context->PSGetShader(&shader, nullptr, nullptr);
  if (!shader) {
    return false;
  }
  uint8_t reads = 0;
  UINT size = sizeof(reads);
  return SUCCEEDED(shader->GetPrivateData(READS_POSITION_KEY, &size, &reads)) &&
         reads != 0;
}

std::optional<D3D11_TEXTURE2D_DESC> describe(ID3D11View *view) {
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  ComPtr<ID3D11Texture2D> texture;
  if (!resource || FAILED(resource.As(&texture))) {
    return {};
  }
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  return desc;
}

// Everything the filters change, put back when it goes out of scope. The game
// remembers what it has set, so anything left changed would break later draws.
class saved_state {
public:
  explicit saved_state(ID3D11DeviceContext *context) : context_(context) {
    context->IAGetInputLayout(&layout_);
    context->IAGetPrimitiveTopology(&topology_);
    context->VSGetShader(&vertex_, vertex_classes_.data(), &vertex_count_);
    context->HSGetShader(&hull_, hull_classes_.data(), &hull_count_);
    context->DSGetShader(&domain_, domain_classes_.data(), &domain_count_);
    context->GSGetShader(&geometry_, geometry_classes_.data(),
                         &geometry_count_);
    context->PSGetShader(&pixel_, pixel_classes_.data(), &pixel_count_);
    context->PSGetShaderResources(0, static_cast<UINT>(resources_.size()),
                                  resources_.data());
    context->PSGetSamplers(0, 1, &sampler_);
    context->PSGetConstantBuffers(0, 1, &constants_);
    context->RSGetState(&rasterizer_);
    viewport_count_ = static_cast<UINT>(viewports_.size());
    context->RSGetViewports(&viewport_count_, viewports_.data());
    context->OMGetRenderTargets(1, &target_, &depth_);
    context->OMGetDepthStencilState(&depth_state_, &stencil_);
  }

  ~saved_state() {
    // The targets go first, so none of them is still bound as an input
    ID3D11RenderTargetView *target = target_;
    context_->OMSetRenderTargets(1, &target, depth_);
    context_->OMSetDepthStencilState(depth_state_, stencil_);
    context_->RSSetViewports(viewport_count_, viewports_.data());
    context_->RSSetState(rasterizer_);
    context_->PSSetConstantBuffers(0, 1, &constants_);
    context_->PSSetSamplers(0, 1, &sampler_);
    context_->PSSetShaderResources(0, static_cast<UINT>(resources_.size()),
                                   resources_.data());
    context_->PSSetShader(pixel_, pixel_classes_.data(), pixel_count_);
    context_->GSSetShader(geometry_, geometry_classes_.data(), geometry_count_);
    context_->DSSetShader(domain_, domain_classes_.data(), domain_count_);
    context_->HSSetShader(hull_, hull_classes_.data(), hull_count_);
    context_->VSSetShader(vertex_, vertex_classes_.data(), vertex_count_);
    context_->IASetPrimitiveTopology(topology_);
    context_->IASetInputLayout(layout_);

    release(layout_, vertex_, hull_, domain_, geometry_, pixel_, sampler_,
            constants_, rasterizer_, target_, depth_, depth_state_,
            resources_[0], resources_[1]);
    release_all(vertex_classes_, vertex_count_);
    release_all(hull_classes_, hull_count_);
    release_all(domain_classes_, domain_count_);
    release_all(geometry_classes_, geometry_count_);
    release_all(pixel_classes_, pixel_count_);
  }

  saved_state(const saved_state &) = delete;
  saved_state &operator=(const saved_state &) = delete;

  ID3D11RenderTargetView *target() const { return target_; }

private:
  using class_list = std::array<ID3D11ClassInstance *, 256>;

  template <typename... T> static void release(T *...objects) {
    ((objects ? static_cast<void>(objects->Release()) : void()), ...);
  }
  static void release_all(const class_list &classes, const UINT count) {
    for (UINT i = 0; i < count; ++i) {
      release(classes[i]);
    }
  }

  ID3D11DeviceContext *context_;
  ID3D11InputLayout *layout_ = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY topology_{};
  ID3D11VertexShader *vertex_ = nullptr;
  ID3D11HullShader *hull_ = nullptr;
  ID3D11DomainShader *domain_ = nullptr;
  ID3D11GeometryShader *geometry_ = nullptr;
  ID3D11PixelShader *pixel_ = nullptr;
  class_list vertex_classes_{}, hull_classes_{}, domain_classes_{},
      geometry_classes_{}, pixel_classes_{};
  UINT vertex_count_ = 256, hull_count_ = 256, domain_count_ = 256,
       geometry_count_ = 256, pixel_count_ = 256;
  std::array<ID3D11ShaderResourceView *, 2> resources_{};
  ID3D11SamplerState *sampler_ = nullptr;
  ID3D11Buffer *constants_ = nullptr;
  ID3D11RasterizerState *rasterizer_ = nullptr;
  std::array<D3D11_VIEWPORT,
             D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE>
      viewports_{};
  UINT viewport_count_ = 0;
  ID3D11RenderTargetView *target_ = nullptr;
  ID3D11DepthStencilView *depth_ = nullptr;
  ID3D11DepthStencilState *depth_state_ = nullptr;
  UINT stencil_ = 0;
};

// A stretch to the screen replaces every pixel, so it neither blends nor tests
bool blends_or_tests_depth(ID3D11DeviceContext *context) {
  ComPtr<ID3D11BlendState> blend;
  float factor[4]{};
  UINT mask = 0;
  context->OMGetBlendState(&blend, factor, &mask);
  if (blend) {
    D3D11_BLEND_DESC desc{};
    blend->GetDesc(&desc);
    if (desc.RenderTarget[0].BlendEnable) {
      return true;
    }
  }

  ComPtr<ID3D11DepthStencilView> depth_view;
  context->OMGetRenderTargets(0, nullptr, &depth_view);
  if (!depth_view) {
    return false;
  }
  ComPtr<ID3D11DepthStencilState> depth;
  UINT stencil = 0;
  context->OMGetDepthStencilState(&depth, &stencil);
  if (!depth) {
    return true; // The default state tests depth
  }
  D3D11_DEPTH_STENCIL_DESC desc{};
  depth->GetDesc(&desc);
  return (desc.DepthEnable && desc.DepthFunc != D3D11_COMPARISON_ALWAYS) ||
         desc.StencilEnable;
}

bool covers_target(ID3D11DeviceContext *context, const UINT width,
                   const UINT height) {
  D3D11_VIEWPORT viewport{};
  UINT count = 1;
  context->RSGetViewports(&count, &viewport);
  return count >= 1 && std::abs(viewport.TopLeftX) < 1.0f &&
         std::abs(viewport.TopLeftY) < 1.0f &&
         std::abs(viewport.Width - static_cast<float>(width)) < 1.0f &&
         std::abs(viewport.Height - static_cast<float>(height)) < 1.0f;
}

void set_viewport(ID3D11DeviceContext *context, const UINT width,
                  const UINT height) {
  const D3D11_VIEWPORT viewport{
      0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
      0.0f, 1.0f};
  context->RSSetViewports(1, &viewport);
}

template <typename Target, typename View>
bool create_texture(ID3D11Device *device, const UINT width, const UINT height,
                    const DXGI_FORMAT texture_format,
                    const DXGI_FORMAT target_format,
                    const DXGI_FORMAT view_format, Target &target, View &view) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = texture_format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) {
    return false;
  }

  const CD3D11_RENDER_TARGET_VIEW_DESC target_desc(
      D3D11_RTV_DIMENSION_TEXTURE2D, target_format);
  const CD3D11_SHADER_RESOURCE_VIEW_DESC view_desc(
      D3D11_SRV_DIMENSION_TEXTURE2D, view_format, 0, 1);
  return SUCCEEDED(device->CreateRenderTargetView(texture.Get(), &target_desc,
                                                  &target)) &&
         SUCCEEDED(device->CreateShaderResourceView(texture.Get(), &view_desc,
                                                    &view));
}
} // namespace

void upscaler::remember_shader(ID3D11PixelShader *shader, const void *bytecode,
                               const size_t size) {
  if (bytecode_reads_position(static_cast<const uint8_t *>(bytecode), size)) {
    constexpr uint8_t reads = 1;
    shader->SetPrivateData(READS_POSITION_KEY, sizeof(reads), &reads);
  }
}

bool upscaler::is_picture_size(const D3D11_TEXTURE2D_DESC &desc,
                               const UINT screen_width,
                               const UINT screen_height,
                               const float render_percent) {
  const auto near_size = [&](const UINT size, const UINT screen) {
    const float wanted = static_cast<float>(screen) * render_percent / 100.0f;
    return size < screen &&
           std::abs(static_cast<float>(size) - wanted) <= SIZE_TOLERANCE;
  };
  return desc.SampleDesc.Count == 1 && near_size(desc.Width, screen_width) &&
         near_size(desc.Height, screen_height);
}

std::optional<upscaler::formats>
upscaler::pick_formats(const DXGI_FORMAT target) {
  switch (target) {
  case DXGI_FORMAT_R8G8B8A8_UNORM:
  case DXGI_FORMAT_B8G8R8A8_UNORM:
  case DXGI_FORMAT_R10G10B10A2_UNORM:
  case DXGI_FORMAT_R16G16B16A16_UNORM:
    return formats{target, target, target, false};
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    return formats{DXGI_FORMAT_R8G8B8A8_TYPELESS, target,
                   DXGI_FORMAT_R8G8B8A8_UNORM, true};
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    return formats{DXGI_FORMAT_B8G8R8A8_TYPELESS, target,
                   DXGI_FORMAT_B8G8R8A8_UNORM, true};
  default:
    // FSR 1 needs a finished picture, and these may still hold linear light
    return {};
  }
}

bool upscaler::create_shared(ID3D11Device *device) {
  if (device_.Get() == device) {
    return vertex_shader_ && easu_ && rcas_ && sampler_ && rasterizer_ &&
           no_depth_ && constants_;
  }
  *this = {};
  device_ = device;

  CD3D11_SAMPLER_DESC sampler{CD3D11_DEFAULT{}};
  sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  CD3D11_RASTERIZER_DESC rasterizer{CD3D11_DEFAULT{}};
  rasterizer.CullMode = D3D11_CULL_NONE;
  rasterizer.DepthClipEnable = FALSE;
  CD3D11_DEPTH_STENCIL_DESC no_depth{CD3D11_DEFAULT{}};
  no_depth.DepthEnable = FALSE;
  const CD3D11_BUFFER_DESC buffer(sizeof(constants),
                                  D3D11_BIND_CONSTANT_BUFFER);

  return SUCCEEDED(device->CreateVertexShader(shaders::vs_main,
                                              sizeof(shaders::vs_main), nullptr,
                                              &vertex_shader_)) &&
         SUCCEEDED(device->CreatePixelShader(
             shaders::ps_easu, sizeof(shaders::ps_easu), nullptr, &easu_)) &&
         SUCCEEDED(device->CreatePixelShader(
             shaders::ps_rcas, sizeof(shaders::ps_rcas), nullptr, &rcas_)) &&
         SUCCEEDED(device->CreateSamplerState(&sampler, &sampler_)) &&
         SUCCEEDED(device->CreateRasterizerState(&rasterizer, &rasterizer_)) &&
         SUCCEEDED(device->CreateDepthStencilState(&no_depth, &no_depth_)) &&
         SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &constants_));
}

bool upscaler::create_targets(ID3D11Device *device, const sizes &wanted,
                              const formats &format) {
  if (current_ == wanted) {
    return small_view_ && big_view_;
  }
  small_target_.Reset();
  small_view_.Reset();
  big_target_.Reset();
  big_view_.Reset();
  // Remembered even if this fails, so a failure isn't retried on every frame
  current_ = wanted;

  return create_texture(device, wanted.small_width, wanted.small_height,
                        format.texture, format.target, format.encoded,
                        small_target_, small_view_) &&
         create_texture(device, wanted.screen_width, wanted.screen_height,
                        format.encoded, format.encoded, format.encoded,
                        big_target_, big_view_);
}

// The same values as AMD's ffxFsrPopulateEasuConstants and FsrRcasCon
void upscaler::update_constants(ID3D11DeviceContext *context,
                                const settings &options,
                                const formats &format) {
  const float in_x = static_cast<float>(current_.small_width);
  const float in_y = static_cast<float>(current_.small_height);
  const float out_x = static_cast<float>(current_.screen_width);
  const float out_y = static_cast<float>(current_.screen_height);

  constants values{};
  values.easu[0] = {bits(in_x / out_x), bits(in_y / out_y),
                    bits(0.5f * in_x / out_x - 0.5f),
                    bits(0.5f * in_y / out_y - 0.5f)};
  values.easu[1] = {bits(1.0f / in_x), bits(1.0f / in_y), bits(1.0f / in_x),
                    bits(-1.0f / in_y)};
  values.easu[2] = {bits(-1.0f / in_x), bits(2.0f / in_y), bits(1.0f / in_x),
                    bits(2.0f / in_y)};
  values.easu[3] = {bits(0.0f), bits(4.0f / in_y), 0, 0};
  values.rcas = {bits(std::exp2(-options.sharpness_stops)), 0, 0, 0};
  values.output_texel[0] = 1.0f / out_x;
  values.output_texel[1] = 1.0f / out_y;
  values.linear_output = format.linear_output ? 1 : 0;
  context->UpdateSubresource(constants_.Get(), 0, nullptr, &values, 0, 0);
}

void upscaler::run_filters(ID3D11DeviceContext *context,
                           ID3D11RenderTargetView *target) {
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vertex_shader_.Get(), nullptr, 0);
  context->HSSetShader(nullptr, nullptr, 0);
  context->DSSetShader(nullptr, nullptr, 0);
  context->GSSetShader(nullptr, nullptr, 0);
  context->RSSetState(rasterizer_.Get());
  context->OMSetDepthStencilState(no_depth_.Get(), 0);
  context->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
  context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
  set_viewport(context, current_.screen_width, current_.screen_height);

  ID3D11ShaderResourceView *const small_input[] = {small_view_.Get(), nullptr};
  context->OMSetRenderTargets(1, big_target_.GetAddressOf(), nullptr);
  context->PSSetShaderResources(0, 2, small_input);
  context->PSSetShader(easu_.Get(), nullptr, 0);
  context->Draw(3, 0);

  ID3D11ShaderResourceView *const both_inputs[] = {big_view_.Get(),
                                                   small_view_.Get()};
  context->OMSetRenderTargets(1, &target, nullptr);
  context->PSSetShaderResources(0, 2, both_inputs);
  context->PSSetShader(rcas_.Get(), nullptr, 0);
  context->Draw(3, 0);

  ID3D11ShaderResourceView *const nothing[] = {nullptr, nullptr};
  context->PSSetShaderResources(0, 2, nothing);
}

// The small picture, if the bound inputs hold it and the target is the screen's
// size
std::optional<D3D11_TEXTURE2D_DESC>
upscaler::find_picture(ID3D11DeviceContext *context, const UINT screen_width,
                       const UINT screen_height, const settings &options) {
  std::array<ComPtr<ID3D11RenderTargetView>, 2> targets;
  context->OMGetRenderTargets(2, targets[0].GetAddressOf(), nullptr);
  if (!targets[0] || targets[1]) {
    return {};
  }
  const std::optional<D3D11_TEXTURE2D_DESC> target = describe(targets[0].Get());
  if (!target || target->Width != screen_width ||
      target->Height != screen_height || target->SampleDesc.Count != 1) {
    return {};
  }

  std::array<ComPtr<ID3D11ShaderResourceView>, INPUT_SLOTS> inputs;
  context->PSGetShaderResources(0, INPUT_SLOTS, inputs[0].GetAddressOf());
  for (const auto &input : inputs) {
    const std::optional<D3D11_TEXTURE2D_DESC> desc =
        input ? describe(input.Get()) : std::nullopt;
    if (desc && is_picture_size(*desc, screen_width, screen_height,
                                options.render_percent)) {
      return desc;
    }
  }
  return {};
}

bool upscaler::stretches_picture(ID3D11DeviceContext *context,
                                 const UINT screen_width,
                                 const UINT screen_height,
                                 const settings &options) {
  return find_picture(context, screen_width, screen_height, options)
      .has_value();
}

outcome upscaler::draw(ID3D11DeviceContext *context, const UINT screen_width,
                       const UINT screen_height, const settings &options,
                       const draw_function &game_draw) {
  const std::optional<D3D11_TEXTURE2D_DESC> picture =
      find_picture(context, screen_width, screen_height, options);
  if (!picture || !covers_target(context, screen_width, screen_height) ||
      blends_or_tests_depth(context)) {
    return outcome::not_a_match;
  }

  ComPtr<ID3D11RenderTargetView> target;
  context->OMGetRenderTargets(1, &target, nullptr);
  D3D11_RENDER_TARGET_VIEW_DESC target_view{};
  target->GetDesc(&target_view);
  const std::optional<formats> format = pick_formats(target_view.Format);
  if (!format) {
    return outcome::unsupported;
  }
  if (shader_reads_position(context)) {
    return outcome::reads_position;
  }

  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  if (!create_shared(device.Get()) ||
      !create_targets(device.Get(),
                      {picture->Width, picture->Height, screen_width,
                       screen_height, target_view.Format},
                      *format)) {
    return outcome::failed;
  }

  const saved_state state(context);
  set_viewport(context, picture->Width, picture->Height);
  context->OMSetRenderTargets(1, small_target_.GetAddressOf(), nullptr);
  game_draw();

  update_constants(context, options, *format);
  run_filters(context, state.target());
  return outcome::upscaled;
}
} // namespace fsr
