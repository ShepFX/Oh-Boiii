#pragma once

#include <std_include.hpp>

#include <bit>
#include <wrl/client.h>

namespace fsr {
struct settings {
  // How big the game draws the 3D picture, in percent of the screen
  float render_percent = 100.0f;
  // Stops of sharpening to take away, 0 is the sharpest
  float sharpness_stops = 0.2f;
};

enum class outcome {
  not_a_match,    // Not the draw that stretches the picture to the screen
  reads_position, // It is, but it wouldn't survive being drawn smaller
  unsupported,    // It is, but its target has a format the filters can't take
  failed,         // Direct3D refused something, the game's own draw was used
  upscaled,
};

// Replaces the way the game stretches its 3D picture to the size of the screen.
// The game's own draw is sent to a target the size of the 3D picture, so that
// whatever else its shader does is kept, and FSR 1 then does the stretching.
class upscaler {
public:
  using draw_function = std::function<void()>;

  // Runs the game's draw through FSR if it's the one that stretches the
  // picture. The draw hasn't happened yet unless the result is upscaled.
  outcome draw(ID3D11DeviceContext *context, UINT screen_width,
               UINT screen_height, const settings &options,
               const draw_function &game_draw);

  // Whether the bound inputs and target look like that draw, whatever its state
  static bool stretches_picture(ID3D11DeviceContext *context, UINT screen_width,
                                UINT screen_height, const settings &options);

  // Called with every pixel shader the game makes, since Direct3D can't be
  // asked later what a shader reads
  static void remember_shader(ID3D11PixelShader *shader, const void *bytecode,
                              size_t size);

  static bool is_picture_size(const D3D11_TEXTURE2D_DESC &desc,
                              UINT screen_width, UINT screen_height,
                              float render_percent);

private:
  template <typename T> using com_ptr = Microsoft::WRL::ComPtr<T>;

  struct formats {
    DXGI_FORMAT texture; // For the small picture
    DXGI_FORMAT target;  // What the game draws the small picture with
    DXGI_FORMAT encoded; // What the filters read and write
    bool linear_output;  // The game's target encodes to sRGB by itself
  };

  struct sizes {
    UINT small_width, small_height;
    UINT screen_width, screen_height;
    DXGI_FORMAT target_format;
    bool operator==(const sizes &) const = default;
  };

  static std::optional<D3D11_TEXTURE2D_DESC>
  find_picture(ID3D11DeviceContext *context, UINT screen_width,
               UINT screen_height, const settings &options);
  static std::optional<formats> pick_formats(DXGI_FORMAT target);

  bool create_shared(ID3D11Device *device);
  bool create_targets(ID3D11Device *device, const sizes &wanted,
                      const formats &format);
  void update_constants(ID3D11DeviceContext *context, const settings &options,
                        const formats &format);
  void run_filters(ID3D11DeviceContext *context,
                   ID3D11RenderTargetView *target);

  com_ptr<ID3D11Device> device_;
  com_ptr<ID3D11VertexShader> vertex_shader_;
  com_ptr<ID3D11PixelShader> easu_;
  com_ptr<ID3D11PixelShader> rcas_;
  com_ptr<ID3D11SamplerState> sampler_;
  com_ptr<ID3D11RasterizerState> rasterizer_;
  com_ptr<ID3D11DepthStencilState> no_depth_;
  com_ptr<ID3D11Buffer> constants_;

  sizes current_{};
  com_ptr<ID3D11RenderTargetView> small_target_;
  com_ptr<ID3D11ShaderResourceView> small_view_;
  com_ptr<ID3D11RenderTargetView> big_target_;
  com_ptr<ID3D11ShaderResourceView> big_view_;
};
} // namespace fsr
