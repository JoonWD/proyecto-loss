#include "window_capture_session.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/base.h>

#include "win32_window.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

namespace {

namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
namespace direct3d = winrt::Windows::Graphics::DirectX::Direct3D11;

constexpr auto kFrameRateWindow = std::chrono::milliseconds(500);

constexpr char kTemporalDifferenceShader[] = R"(
Texture2D<float4> PreviousFrame : register(t0);
Texture2D<float4> CurrentFrame : register(t1);
RWTexture2D<float4> DifferenceFrame : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  uint width;
  uint height;
  DifferenceFrame.GetDimensions(width, height);
  if (thread_id.x >= width || thread_id.y >= height) {
    return;
  }

  const int3 pixel = int3(thread_id.xy, 0);
  const float3 previous = PreviousFrame.Load(pixel).rgb;
  const float3 current = CurrentFrame.Load(pixel).rgb;
  DifferenceFrame[thread_id.xy] = float4(abs(current - previous), 1.0);
}
)";

constexpr char kMotionEstimationShader[] = R"(
Texture2D<float4> PreviousFrame : register(t0);
Texture2D<float4> CurrentFrame : register(t1);
RWTexture2D<float4> MotionField : register(u0);

float Luminance(float3 color) {
  return dot(color, float3(0.299, 0.587, 0.114));
}

float BlockSad(uint2 origin, int2 displacement, uint width, uint height,
               float4 current_luminance, uint4 valid_samples,
               uint sample_count) {
  float sad = 0.0;
  const int2 upper_bound = int2((int)width - 1, (int)height - 1);

  [unroll]
  for (uint sample = 0; sample < 4; ++sample) {
    if (valid_samples[sample] == 0) {
      continue;
    }

    const int2 sample_offset =
        int2((sample & 1) == 0 ? 4 : 12, (sample & 2) == 0 ? 4 : 12);
    const int2 current_coordinate = int2(origin) + sample_offset;
    const int2 previous_coordinate =
        clamp(current_coordinate - displacement, int2(0, 0), upper_bound);
    const float previous_luma =
        Luminance(PreviousFrame.Load(int3(previous_coordinate, 0)).rgb);
    sad += abs(current_luminance[sample] - previous_luma);
  }

  return sample_count == 0 ? 1.0 : sad / sample_count;
}

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  uint width;
  uint height;
  CurrentFrame.GetDimensions(width, height);
  uint field_width;
  uint field_height;
  MotionField.GetDimensions(field_width, field_height);
  if (thread_id.x >= field_width || thread_id.y >= field_height) {
    return;
  }

  const uint2 block_origin = thread_id.xy * 16;
  float4 current_luminance = 0.0;
  uint4 valid_samples = 0;
  uint sample_count = 0;
  const int2 sample_0 = int2(block_origin) + int2(4, 4);
  if (sample_0.x < (int)width && sample_0.y < (int)height) {
    current_luminance.x =
        Luminance(CurrentFrame.Load(int3(sample_0, 0)).rgb);
    valid_samples.x = 1;
    ++sample_count;
  }
  const int2 sample_1 = int2(block_origin) + int2(12, 4);
  if (sample_1.x < (int)width && sample_1.y < (int)height) {
    current_luminance.y =
        Luminance(CurrentFrame.Load(int3(sample_1, 0)).rgb);
    valid_samples.y = 1;
    ++sample_count;
  }
  const int2 sample_2 = int2(block_origin) + int2(4, 12);
  if (sample_2.x < (int)width && sample_2.y < (int)height) {
    current_luminance.z =
        Luminance(CurrentFrame.Load(int3(sample_2, 0)).rgb);
    valid_samples.z = 1;
    ++sample_count;
  }
  const int2 sample_3 = int2(block_origin) + int2(12, 12);
  if (sample_3.x < (int)width && sample_3.y < (int)height) {
    current_luminance.w =
        Luminance(CurrentFrame.Load(int3(sample_3, 0)).rgb);
    valid_samples.w = 1;
    ++sample_count;
  }

  float best_cost = 1.0e6;
  float second_best_cost = 1.0e6;
  int2 best_displacement = int2(0, 0);

  [loop]
  for (int y = -8; y <= 8; ++y) {
    [loop]
    for (int x = -8; x <= 8; ++x) {
      const int2 displacement = int2(x, y);
      const float cost =
          BlockSad(block_origin, displacement, width, height,
                   current_luminance, valid_samples, sample_count);
      const int displacement_magnitude = abs(x) + abs(y);
      const int best_magnitude =
          abs(best_displacement.x) + abs(best_displacement.y);
      if (cost < best_cost - 1.0e-6 ||
          (abs(cost - best_cost) <= 1.0e-6 &&
           displacement_magnitude < best_magnitude)) {
        second_best_cost = min(second_best_cost, best_cost);
        best_cost = cost;
        best_displacement = displacement;
      } else if (cost < second_best_cost) {
        second_best_cost = min(second_best_cost, cost);
      }
    }
  }

  const float confidence =
      saturate((second_best_cost - best_cost) / max(second_best_cost, 1.0e-5));
  // The displacement maps a point in the previous frame to the current frame.
  MotionField[thread_id.xy] =
      float4(float2(best_displacement), confidence, best_cost);
}
)";

constexpr char kGenerationPreviewShader[] = R"(
cbuffer GenerationParameters : register(b0) {
  float2 FrameSize;
  float Alpha;
  float Padding;
};

Texture2D<float4> PreviousFrame : register(t0);
Texture2D<float4> CurrentFrame : register(t1);
Texture2D<float4> MotionField : register(t2);
SamplerState LinearClamp : register(s0);

struct VertexOutput {
  float4 position : SV_POSITION;
  float2 uv : TEXCOORD0;
};

VertexOutput VertexMain(uint vertex_id : SV_VertexID) {
  const float2 positions[3] = {
      float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0),
  };
  const float2 coordinates[3] = {
      float2(0.0, 1.0), float2(0.0, -1.0), float2(2.0, 1.0),
  };

  VertexOutput output;
  output.position = float4(positions[vertex_id], 0.0, 1.0);
  output.uv = coordinates[vertex_id];
  return output;
}

float4 PixelMain(VertexOutput input) : SV_TARGET {
  const float2 uv = saturate(input.uv);
  const uint2 pixel = min(uint2(uv * FrameSize), uint2(FrameSize) - 1);
  const float4 motion = MotionField.Load(int3(pixel / 16, 0));
  const float2 displacement = motion.xy / FrameSize;
  const float4 previous = PreviousFrame.SampleLevel(
      LinearClamp, uv - Alpha * displacement, 0.0);
  const float4 current = CurrentFrame.SampleLevel(
      LinearClamp, uv + (1.0 - Alpha) * displacement, 0.0);
  const float4 blended = lerp(
      PreviousFrame.SampleLevel(LinearClamp, uv, 0.0),
      CurrentFrame.SampleLevel(LinearClamp, uv, 0.0), Alpha);
  const float confidence = smoothstep(0.05, 0.25, motion.z);
  const float error_weight = 1.0 - smoothstep(0.15, 0.35, motion.w);
  return lerp(blended, lerp(previous, current, Alpha),
              confidence * error_weight);
}
)";

struct CaptureDevice {
  direct3d::IDirect3DDevice winrt_device{nullptr};
  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
};

struct GpuTimingQueries {
  Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
  Microsoft::WRL::ComPtr<ID3D11Query> copy_start;
  Microsoft::WRL::ComPtr<ID3D11Query> copy_end;
  Microsoft::WRL::ComPtr<ID3D11Query> difference_start;
  Microsoft::WRL::ComPtr<ID3D11Query> difference_end;
  Microsoft::WRL::ComPtr<ID3D11Query> motion_start;
  Microsoft::WRL::ComPtr<ID3D11Query> motion_end;
  bool enabled = false;
  bool pending = false;
};

struct GpuTimingMetrics {
  double copy_ms = 0;
  double difference_ms = 0;
  double motion_ms = 0;
  unsigned long long samples = 0;
};

class GenerationPreviewWindow final : public Win32Window {
 public:
  explicit GenerationPreviewWindow(std::function<void()> on_back)
      : on_back_(std::move(on_back)) {}

 protected:
  bool OnCreate() override {
    back_button_ = CreateWindowW(
        L"BUTTON", L"Volver", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 20, 20,
        112, 40, GetHandle(),
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBackButtonId)),
        GetModuleHandle(nullptr), nullptr);
    return back_button_ != nullptr;
  }

  LRESULT MessageHandler(HWND window, UINT message, WPARAM wparam,
                         LPARAM lparam) noexcept override {
    if (message == WM_COMMAND && LOWORD(wparam) == kBackButtonId &&
        HIWORD(wparam) == BN_CLICKED) {
      if (on_back_) {
        on_back_();
      }
      ShowWindow(window, SW_HIDE);
      return 0;
    }

    if (message == WM_SIZE && back_button_) {
      const bool maximized = wparam == SIZE_MAXIMIZED;
      ShowWindow(back_button_, maximized ? SW_SHOW : SW_HIDE);
      SetWindowPos(back_button_, nullptr, 20, 20, 112, 40,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    }

    return Win32Window::MessageHandler(window, message, wparam, lparam);
  }

 private:
  static constexpr int kBackButtonId = 1001;
  std::function<void()> on_back_;
  HWND back_button_ = nullptr;
};

struct GenerationPreview {
  std::unique_ptr<GenerationPreviewWindow> window;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> render_target;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> previous_frame;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> current_frame;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> motion_field;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> previous_frame_view;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> current_frame_view;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> motion_field_view;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader;
  Microsoft::WRL::ComPtr<ID3D11Buffer> parameters;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
  UINT output_width = 0;
  UINT output_height = 0;
  bool running = false;
  unsigned long long generated_frames = 0;
  unsigned long long presented_frames = 0;
  double frames_per_second = 0;
  double cpu_ms = 0;
  std::deque<std::chrono::steady_clock::time_point> present_times;
  std::string error;
};

struct GenerationParameters {
  float frame_width;
  float frame_height;
  float alpha;
  float padding;
};

void ReleaseGenerationResources(GenerationPreview& preview) {
  preview.running = false;
  preview.swap_chain.Reset();
  preview.render_target.Reset();
  preview.previous_frame.Reset();
  preview.current_frame.Reset();
  preview.motion_field.Reset();
  preview.previous_frame_view.Reset();
  preview.current_frame_view.Reset();
  preview.motion_field_view.Reset();
  preview.vertex_shader.Reset();
  preview.pixel_shader.Reset();
  preview.parameters.Reset();
  preview.sampler.Reset();
}

void ReleaseGenerationPreview(GenerationPreview& preview) {
  ReleaseGenerationResources(preview);
  if (preview.window) {
    preview.window->Destroy();
    preview.window.reset();
  }
}

bool CreateGenerationPreview(ID3D11Device* device, int frame_width,
                             int frame_height, DXGI_FORMAT frame_format,
                             GenerationPreview& preview,
                             std::string* error,
                             std::function<void()> on_back) {
  ReleaseGenerationPreview(preview);
  preview.error.clear();
  preview.generated_frames = 0;
  preview.presented_frames = 0;
  preview.frames_per_second = 0;
  preview.cpu_ms = 0;
  preview.present_times.clear();

  preview.window = std::make_unique<GenerationPreviewWindow>(
      std::move(on_back));
  if (!preview.window->Create(
          L"FPSvideo - Generación experimental",
          Win32Window::Point(100, 100),
          Win32Window::Size(static_cast<unsigned int>(frame_width),
                            static_cast<unsigned int>(frame_height)))) {
    preview.error = "No se pudo crear la ventana de generación.";
    *error = preview.error;
    ReleaseGenerationPreview(preview);
    return false;
  }
  preview.window->Show();

  const RECT client_area = preview.window->GetClientArea();
  preview.output_width =
      static_cast<UINT>(client_area.right - client_area.left);
  preview.output_height =
      static_cast<UINT>(client_area.bottom - client_area.top);
  if (preview.output_width == 0 || preview.output_height == 0) {
    preview.error = "La ventana de generación no tiene un área visible.";
    *error = preview.error;
    ReleaseGenerationPreview(preview);
    return false;
  }

  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  HRESULT result = device->QueryInterface(IID_PPV_ARGS(&dxgi_device));
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (SUCCEEDED(result)) {
    result = dxgi_device->GetAdapter(&adapter);
  }
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  if (SUCCEEDED(result)) {
    result = adapter->GetParent(IID_PPV_ARGS(&factory));
  }

  DXGI_SWAP_CHAIN_DESC1 swap_chain_description{};
  swap_chain_description.Width = preview.output_width;
  swap_chain_description.Height = preview.output_height;
  swap_chain_description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  swap_chain_description.SampleDesc.Count = 1;
  swap_chain_description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  swap_chain_description.BufferCount = 2;
  swap_chain_description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  swap_chain_description.Scaling = DXGI_SCALING_STRETCH;
  swap_chain_description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  if (SUCCEEDED(result)) {
    result = factory->CreateSwapChainForHwnd(
        device, preview.window->GetHandle(), &swap_chain_description, nullptr,
        nullptr, &preview.swap_chain);
  }
  if (SUCCEEDED(result)) {
    result = factory->MakeWindowAssociation(
        preview.window->GetHandle(), DXGI_MWA_NO_ALT_ENTER);
  }

  Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
  if (SUCCEEDED(result)) {
    result = preview.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
  }
  if (SUCCEEDED(result)) {
    result = device->CreateRenderTargetView(
        back_buffer.Get(), nullptr, &preview.render_target);
  }

  D3D11_TEXTURE2D_DESC frame_description{};
  frame_description.Width = static_cast<UINT>(frame_width);
  frame_description.Height = static_cast<UINT>(frame_height);
  frame_description.MipLevels = 1;
  frame_description.ArraySize = 1;
  frame_description.Format = frame_format;
  frame_description.SampleDesc.Count = 1;
  frame_description.Usage = D3D11_USAGE_DEFAULT;
  frame_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (SUCCEEDED(result)) {
    result = device->CreateTexture2D(&frame_description, nullptr,
                                     &preview.previous_frame);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateTexture2D(&frame_description, nullptr,
                                     &preview.current_frame);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateShaderResourceView(
        preview.previous_frame.Get(), nullptr, &preview.previous_frame_view);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateShaderResourceView(
        preview.current_frame.Get(), nullptr, &preview.current_frame_view);
  }

  D3D11_TEXTURE2D_DESC motion_description{};
  motion_description.Width =
      (static_cast<UINT>(frame_width) + 15) / 16;
  motion_description.Height =
      (static_cast<UINT>(frame_height) + 15) / 16;
  motion_description.MipLevels = 1;
  motion_description.ArraySize = 1;
  motion_description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  motion_description.SampleDesc.Count = 1;
  motion_description.Usage = D3D11_USAGE_DEFAULT;
  motion_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (SUCCEEDED(result)) {
    result = device->CreateTexture2D(&motion_description, nullptr,
                                     &preview.motion_field);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateShaderResourceView(
        preview.motion_field.Get(), nullptr, &preview.motion_field_view);
  }

  Microsoft::WRL::ComPtr<ID3DBlob> vertex_bytecode;
  if (SUCCEEDED(result)) {
    result = D3DCompile(
        kGenerationPreviewShader, sizeof(kGenerationPreviewShader) - 1,
        "generation_preview.hlsl", nullptr, nullptr, "VertexMain", "vs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &vertex_bytecode, nullptr);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateVertexShader(
        vertex_bytecode->GetBufferPointer(), vertex_bytecode->GetBufferSize(),
        nullptr, &preview.vertex_shader);
  }

  Microsoft::WRL::ComPtr<ID3DBlob> pixel_bytecode;
  if (SUCCEEDED(result)) {
    result = D3DCompile(
        kGenerationPreviewShader, sizeof(kGenerationPreviewShader) - 1,
        "generation_preview.hlsl", nullptr, nullptr, "PixelMain", "ps_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &pixel_bytecode, nullptr);
  }
  if (SUCCEEDED(result)) {
    result = device->CreatePixelShader(
        pixel_bytecode->GetBufferPointer(), pixel_bytecode->GetBufferSize(),
        nullptr, &preview.pixel_shader);
  }

  D3D11_BUFFER_DESC parameter_description{};
  parameter_description.ByteWidth =
      static_cast<UINT>(sizeof(GenerationParameters));
  parameter_description.Usage = D3D11_USAGE_DEFAULT;
  parameter_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (SUCCEEDED(result)) {
    result =
        device->CreateBuffer(&parameter_description, nullptr, &preview.parameters);
  }

  D3D11_SAMPLER_DESC sampler_description{};
  sampler_description.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sampler_description.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.MaxLOD = D3D11_FLOAT32_MAX;
  if (SUCCEEDED(result)) {
    result =
        device->CreateSamplerState(&sampler_description, &preview.sampler);
  }

  if (FAILED(result)) {
    preview.error = "No se pudo preparar la salida D3D11 de generación.";
    *error = preview.error;
    ReleaseGenerationPreview(preview);
    return false;
  }

  preview.running = true;
  return true;
}

void RenderGenerationFrame(ID3D11DeviceContext* context,
                           GenerationPreview& preview,
                           ID3D11ShaderResourceView* previous_frame,
                           ID3D11ShaderResourceView* current_frame,
                           ID3D11ShaderResourceView* motion_field,
                           int frame_width, int frame_height, float alpha) {
  const GenerationParameters parameters{
      static_cast<float>(frame_width), static_cast<float>(frame_height), alpha,
      0.0f};
  context->UpdateSubresource(preview.parameters.Get(), 0, nullptr, &parameters,
                             0, 0);

  const D3D11_VIEWPORT viewport{
      0.0f,
      0.0f,
      static_cast<float>(preview.output_width),
      static_cast<float>(preview.output_height),
      0.0f,
      1.0f,
  };
  context->OMSetRenderTargets(1, preview.render_target.GetAddressOf(), nullptr);
  context->RSSetViewports(1, &viewport);
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(preview.vertex_shader.Get(), nullptr, 0);
  context->PSSetShader(preview.pixel_shader.Get(), nullptr, 0);
  ID3D11Buffer* parameter_buffers[] = {preview.parameters.Get()};
  context->PSSetConstantBuffers(0, 1, parameter_buffers);
  ID3D11SamplerState* samplers[] = {preview.sampler.Get()};
  context->PSSetSamplers(0, 1, samplers);
  ID3D11ShaderResourceView* inputs[] = {
      previous_frame, current_frame, motion_field,
  };
  context->PSSetShaderResources(0, 3, inputs);
  context->Draw(3, 0);

  ID3D11ShaderResourceView* null_inputs[] = {nullptr, nullptr, nullptr};
  context->PSSetShaderResources(0, 3, null_inputs);
  context->OMSetRenderTargets(0, nullptr, nullptr);
}

HRESULT PresentGenerationFrame(IDXGISwapChain1* swap_chain) {
  return swap_chain->Present(1, 0);
}

void RecordPresentedFrame(GenerationPreview& preview) {
  ++preview.presented_frames;
  const auto presented_at = std::chrono::steady_clock::now();
  preview.present_times.push_back(presented_at);
  while (!preview.present_times.empty() &&
         presented_at - preview.present_times.front() > kFrameRateWindow) {
    preview.present_times.pop_front();
  }
  if (preview.present_times.size() > 1) {
    const auto duration = std::chrono::duration<double>(
        preview.present_times.back() - preview.present_times.front());
    preview.frames_per_second =
        duration.count() > 0
            ? static_cast<double>(preview.present_times.size() - 1) /
                  duration.count()
            : 0;
  }
}

bool CreateGpuTimingQueries(ID3D11Device* device, GpuTimingQueries& queries) {
  D3D11_QUERY_DESC description{};
  description.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
  HRESULT result = device->CreateQuery(&description, &queries.disjoint);
  description.Query = D3D11_QUERY_TIMESTAMP;
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.copy_start);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.copy_end);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.difference_start);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.difference_end);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.motion_start);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateQuery(&description, &queries.motion_end);
  }
  queries.enabled = SUCCEEDED(result);
  return queries.enabled;
}

template <typename T>
HRESULT ReadGpuQuery(ID3D11DeviceContext* context, ID3D11Query* query,
                     T* result) {
  return context->GetData(query, result, sizeof(T),
                          D3D11_ASYNC_GETDATA_DONOTFLUSH);
}

void TryCollectGpuTimingSample(ID3D11DeviceContext* context,
                               GpuTimingQueries& queries,
                               GpuTimingMetrics& metrics,
                               std::string& timing_error) {
  if (!queries.enabled || !queries.pending) {
    return;
  }

  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
  HRESULT result = ReadGpuQuery(context, queries.disjoint.Get(), &disjoint);
  if (result == S_FALSE) {
    return;
  }
  if (FAILED(result)) {
    queries.enabled = false;
    queries.pending = false;
    timing_error = "No se pudieron consultar los tiempos de GPU.";
    return;
  }

  UINT64 timestamps[6]{};
  ID3D11Query* timestamp_queries[] = {
      queries.copy_start.Get(),       queries.copy_end.Get(),
      queries.difference_start.Get(), queries.difference_end.Get(),
      queries.motion_start.Get(),     queries.motion_end.Get(),
  };
  for (size_t index = 0; index < 6; ++index) {
    result = ReadGpuQuery(context, timestamp_queries[index],
                          &timestamps[index]);
    if (result == S_FALSE) {
      return;
    }
    if (FAILED(result)) {
      queries.enabled = false;
      queries.pending = false;
      timing_error = "No se pudieron consultar los tiempos de GPU.";
      return;
    }
  }

  queries.pending = false;
  if (disjoint.Disjoint || disjoint.Frequency == 0 ||
      timestamps[1] < timestamps[0] || timestamps[3] < timestamps[2] ||
      timestamps[5] < timestamps[4]) {
    return;
  }

  const double milliseconds_per_tick =
      1000.0 / static_cast<double>(disjoint.Frequency);
  metrics.copy_ms =
      static_cast<double>(timestamps[1] - timestamps[0]) *
      milliseconds_per_tick;
  metrics.difference_ms =
      static_cast<double>(timestamps[3] - timestamps[2]) *
      milliseconds_per_tick;
  metrics.motion_ms =
      static_cast<double>(timestamps[5] - timestamps[4]) *
      milliseconds_per_tick;
  ++metrics.samples;
}

Microsoft::WRL::ComPtr<IDXGIAdapter> FindAdapterForMonitor(HMONITOR monitor) {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  winrt::check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));

  for (UINT adapter_index = 0;; ++adapter_index) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    const HRESULT adapter_result =
        factory->EnumAdapters1(adapter_index, &adapter);
    if (adapter_result == DXGI_ERROR_NOT_FOUND) {
      break;
    }
    winrt::check_hresult(adapter_result);

    for (UINT output_index = 0;; ++output_index) {
      Microsoft::WRL::ComPtr<IDXGIOutput> output;
      const HRESULT output_result = adapter->EnumOutputs(output_index, &output);
      if (output_result == DXGI_ERROR_NOT_FOUND) {
        break;
      }
      winrt::check_hresult(output_result);

      DXGI_OUTPUT_DESC description{};
      if (SUCCEEDED(output->GetDesc(&description)) &&
          description.Monitor == monitor) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> result;
        winrt::check_hresult(adapter.As(&result));
        return result;
      }
    }
  }

  return nullptr;
}

CaptureDevice CreateCaptureDevice(HMONITOR monitor) {
  auto adapter = FindAdapterForMonitor(monitor);

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  winrt::check_hresult(D3D11CreateDevice(
      adapter.Get(), adapter.Get() != nullptr ? D3D_DRIVER_TYPE_UNKNOWN
                                              : D3D_DRIVER_TYPE_HARDWARE,
      nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
      D3D11_SDK_VERSION, &d3d_device, nullptr, &context));

  Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
  if (SUCCEEDED(d3d_device.As(&multithread))) {
    multithread->SetMultithreadProtected(TRUE);
  }

  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  winrt::check_hresult(d3d_device.As(&dxgi_device));

  winrt::com_ptr<::IInspectable> inspectable;
  winrt::check_hresult(
      CreateDirect3D11DeviceFromDXGIDevice(dxgi_device.Get(),
                                           inspectable.put()));
  return {
      inspectable.as<direct3d::IDirect3DDevice>(),
      std::move(d3d_device),
      std::move(context),
  };
}

}  // namespace

struct WindowCaptureSession::State {
  struct FrameSample {
    winrt::Windows::Foundation::TimeSpan compositor_time;
    std::chrono::steady_clock::time_point received_at;
  };

  mutable std::mutex mutex;
  std::condition_variable generation_condition;
  std::thread generation_thread;
  bool generation_thread_stop = false;
  unsigned long long generation_frame_version = 0;
  bool running = false;
  bool window_closed = false;
  unsigned long long frames_captured = 0;
  unsigned long long gpu_frames_queued = 0;
  unsigned long long gpu_comparisons = 0;
  unsigned long long gpu_motion_estimates = 0;
  unsigned int gpu_frames_ready = 0;
  bool gpu_motion_field_ready = false;
  GpuTimingQueries gpu_timing_queries;
  GpuTimingMetrics gpu_timing_metrics;
  std::string gpu_timing_error;
  GenerationPreview generation_preview;
  double capture_cpu_ms = 0;
  unsigned long long capture_cpu_samples = 0;
  int width = 0;
  int height = 0;
  int gpu_resource_width = 0;
  int gpu_resource_height = 0;
  DXGI_FORMAT gpu_resource_format = DXGI_FORMAT_UNKNOWN;
  bool gpu_resource_setup_attempted = false;
  size_t next_gpu_texture_index = 0;
  std::string gpu_pipeline_error;
  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> gpu_frame_textures;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2>
      gpu_frame_views;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> difference_texture;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> difference_view;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> temporal_difference_shader;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> motion_field_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> motion_field_view;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> motion_field_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> motion_estimation_shader;
  std::deque<FrameSample> recent_frames;
};

WindowCaptureSession::WindowCaptureSession(HWND window)
    : state_(std::make_shared<State>()) {
  if (!IsWindow(window)) {
    throw winrt::hresult_invalid_argument(L"The selected window is no longer available.");
  }

  if (!capture::GraphicsCaptureSession::IsSupported()) {
    throw winrt::hresult_error(
        HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),
        L"Windows Graphics Capture is not supported on this device.");
  }

  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  auto capture_device = CreateCaptureDevice(monitor);
  auto device = capture_device.winrt_device;
  state_->d3d_device = capture_device.d3d_device;
  state_->context = capture_device.context;
  if (!CreateGpuTimingQueries(state_->d3d_device.Get(),
                              state_->gpu_timing_queries)) {
    state_->gpu_timing_error =
        "Este dispositivo no permite consultar tiempos de GPU.";
  }

  Microsoft::WRL::ComPtr<ID3DBlob> shader_bytecode;
  HRESULT shader_result = D3DCompile(
      kTemporalDifferenceShader, sizeof(kTemporalDifferenceShader) - 1,
      "temporal_difference.hlsl", nullptr, nullptr, "main", "cs_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
      &shader_bytecode, nullptr);
  if (SUCCEEDED(shader_result)) {
    shader_result = state_->d3d_device->CreateComputeShader(
        shader_bytecode->GetBufferPointer(), shader_bytecode->GetBufferSize(),
        nullptr, &state_->temporal_difference_shader);
  }
  if (FAILED(shader_result)) {
    state_->gpu_pipeline_error =
        "No se pudo preparar el shader de comparación temporal en GPU.";
  }

  Microsoft::WRL::ComPtr<ID3DBlob> motion_shader_bytecode;
  HRESULT motion_shader_result = D3DCompile(
      kMotionEstimationShader, sizeof(kMotionEstimationShader) - 1,
      "motion_estimation.hlsl", nullptr, nullptr, "main", "cs_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
      &motion_shader_bytecode, nullptr);
  if (SUCCEEDED(motion_shader_result)) {
    motion_shader_result = state_->d3d_device->CreateComputeShader(
        motion_shader_bytecode->GetBufferPointer(),
        motion_shader_bytecode->GetBufferSize(), nullptr,
        &state_->motion_estimation_shader);
  }
  if (FAILED(motion_shader_result)) {
    state_->gpu_pipeline_error =
        "No se pudo preparar el shader de estimación de movimiento en GPU.";
  }

  auto interop = winrt::get_activation_factory<capture::GraphicsCaptureItem,
                                                IGraphicsCaptureItemInterop>();
  winrt::check_hresult(interop->CreateForWindow(
      window, winrt::guid_of<capture::GraphicsCaptureItem>(),
      winrt::put_abi(item_)));

  const auto size = item_.Size();
  if (size.Width <= 0 || size.Height <= 0) {
    throw winrt::hresult_invalid_argument(L"The selected window has no capturable content.");
  }

  frame_pool_ = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
      device, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
  capture_session_ = frame_pool_.CreateCaptureSession(item_);
  constexpr auto capture_session_runtime_class =
      L"Windows.Graphics.Capture.GraphicsCaptureSession";
  if (winrt::Windows::Foundation::Metadata::ApiInformation::
          IsPropertyPresent(capture_session_runtime_class,
                            L"IsCursorCaptureEnabled")) {
    capture_session_.IsCursorCaptureEnabled(false);
  }
  if (winrt::Windows::Foundation::Metadata::ApiInformation::
          IsPropertyPresent(capture_session_runtime_class,
                            L"MinUpdateInterval")) {
    capture_session_.MinUpdateInterval(
        winrt::Windows::Foundation::TimeSpan::zero());
  }

  const auto state = state_;
  frame_arrived_token_ = frame_pool_.FrameArrived(
      [state, device](const auto& sender, const auto&) {
        while (true) {
          const auto callback_started_at = std::chrono::steady_clock::now();
          auto frame = sender.TryGetNextFrame();
          if (!frame) {
            break;
          }
          const auto content_size = frame.ContentSize();
          const auto received_at = std::chrono::steady_clock::now();
          const auto compositor_time = frame.SystemRelativeTime();
          bool size_changed = false;
          {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->running) {
              break;
            }
            TryCollectGpuTimingSample(
                state->context.Get(), state->gpu_timing_queries,
                state->gpu_timing_metrics, state->gpu_timing_error);
            size_changed = state->width != content_size.Width ||
                           state->height != content_size.Height;
            ++state->frames_captured;
            state->width = content_size.Width;
            state->height = content_size.Height;
            if (compositor_time.count() > 0) {
              state->recent_frames.push_back(
                  {compositor_time, received_at});
            }
            while (!state->recent_frames.empty() &&
                   received_at - state->recent_frames.front().received_at >
                       kFrameRateWindow) {
              state->recent_frames.pop_front();
            }
          }

          if (size_changed) {
            frame = nullptr;
            sender.Recreate(
                device, directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                2, content_size);
            break;
          }

          try {
            const auto surface = frame.Surface();
            Microsoft::WRL::ComPtr<
                ::Windows::Graphics::DirectX::Direct3D11::
                    IDirect3DDxgiInterfaceAccess>
                access;
            winrt::check_hresult(winrt::get_unknown(surface)->QueryInterface(
                IID_PPV_ARGS(&access)));
            Microsoft::WRL::ComPtr<ID3D11Texture2D> source_texture;
            winrt::check_hresult(
                access->GetInterface(IID_PPV_ARGS(&source_texture)));

            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->running) {
              continue;
            }
            D3D11_TEXTURE2D_DESC source_description{};
            source_texture->GetDesc(&source_description);
            D3D11_TEXTURE2D_DESC processing_description =
                source_description;
            processing_description.Usage = D3D11_USAGE_DEFAULT;
            processing_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            processing_description.CPUAccessFlags = 0;
            processing_description.MiscFlags = 0;

            const bool resource_size_changed =
                !state->gpu_resource_setup_attempted ||
                state->gpu_resource_width !=
                    static_cast<int>(processing_description.Width) ||
                state->gpu_resource_height !=
                    static_cast<int>(processing_description.Height) ||
                state->gpu_resource_format != processing_description.Format;
            if (resource_size_changed) {
              if (state->generation_preview.running) {
                state->generation_preview.running = false;
                state->generation_thread_stop = true;
                state->generation_condition.notify_all();
              }
              state->gpu_resource_setup_attempted = true;
              state->gpu_resource_width =
                  static_cast<int>(processing_description.Width);
              state->gpu_resource_height =
                  static_cast<int>(processing_description.Height);
              state->gpu_resource_format = processing_description.Format;
              state->gpu_frames_ready = 0;
              state->gpu_motion_field_ready = false;
              state->next_gpu_texture_index = 0;
              state->gpu_frame_textures = {};
              state->gpu_frame_views = {};
              state->difference_texture.Reset();
              state->difference_view.Reset();
              state->motion_field_texture.Reset();
              state->motion_field_view.Reset();
              state->motion_field_uav.Reset();
              HRESULT create_result = state->d3d_device->CreateTexture2D(
                  &processing_description, nullptr,
                  &state->gpu_frame_textures[0]);
              if (SUCCEEDED(create_result)) {
                create_result = state->d3d_device->CreateTexture2D(
                    &processing_description, nullptr,
                    &state->gpu_frame_textures[1]);
              }
              if (SUCCEEDED(create_result) &&
                  (state->temporal_difference_shader ||
                   state->motion_estimation_shader)) {
                create_result = state->d3d_device->CreateShaderResourceView(
                    state->gpu_frame_textures[0].Get(), nullptr,
                    &state->gpu_frame_views[0]);
              }
              if (SUCCEEDED(create_result) &&
                  (state->temporal_difference_shader ||
                   state->motion_estimation_shader)) {
                create_result = state->d3d_device->CreateShaderResourceView(
                    state->gpu_frame_textures[1].Get(), nullptr,
                    &state->gpu_frame_views[1]);
              }
              if (SUCCEEDED(create_result) &&
                  state->temporal_difference_shader) {
                D3D11_TEXTURE2D_DESC difference_description{};
                difference_description.Width =
                    processing_description.Width;
                difference_description.Height =
                    processing_description.Height;
                difference_description.MipLevels = 1;
                difference_description.ArraySize = 1;
                difference_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                difference_description.SampleDesc.Count = 1;
                difference_description.Usage = D3D11_USAGE_DEFAULT;
                difference_description.BindFlags =
                    D3D11_BIND_UNORDERED_ACCESS;
                create_result = state->d3d_device->CreateTexture2D(
                    &difference_description, nullptr,
                    &state->difference_texture);
              }
              if (SUCCEEDED(create_result) &&
                  state->temporal_difference_shader) {
                create_result = state->d3d_device->CreateUnorderedAccessView(
                    state->difference_texture.Get(), nullptr,
                    &state->difference_view);
              }
              if (SUCCEEDED(create_result) &&
                  state->motion_estimation_shader) {
                D3D11_TEXTURE2D_DESC motion_field_description{};
                motion_field_description.Width =
                    (processing_description.Width + 15) / 16;
                motion_field_description.Height =
                    (processing_description.Height + 15) / 16;
                motion_field_description.MipLevels = 1;
                motion_field_description.ArraySize = 1;
                motion_field_description.Format =
                    DXGI_FORMAT_R32G32B32A32_FLOAT;
                motion_field_description.SampleDesc.Count = 1;
                motion_field_description.Usage = D3D11_USAGE_DEFAULT;
                motion_field_description.BindFlags =
                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                create_result = state->d3d_device->CreateTexture2D(
                    &motion_field_description, nullptr,
                    &state->motion_field_texture);
              }
              if (SUCCEEDED(create_result) &&
                  state->motion_estimation_shader) {
                create_result = state->d3d_device->CreateShaderResourceView(
                    state->motion_field_texture.Get(), nullptr,
                    &state->motion_field_view);
              }
              if (SUCCEEDED(create_result) &&
                  state->motion_estimation_shader) {
                create_result = state->d3d_device->CreateUnorderedAccessView(
                    state->motion_field_texture.Get(), nullptr,
                    &state->motion_field_uav);
              }
              if (FAILED(create_result)) {
                state->gpu_frame_textures = {};
                state->gpu_frame_views = {};
                state->difference_texture.Reset();
                state->difference_view.Reset();
                state->motion_field_texture.Reset();
                state->motion_field_view.Reset();
                state->motion_field_uav.Reset();
                state->gpu_pipeline_error =
                    "No se pudieron crear los recursos de procesamiento GPU.";
              } else if (state->temporal_difference_shader &&
                         state->motion_estimation_shader) {
                state->gpu_pipeline_error.clear();
              } else if (!state->temporal_difference_shader &&
                         !state->motion_estimation_shader) {
                state->gpu_pipeline_error =
                    "No se pudieron preparar los shaders de procesamiento en GPU.";
              } else if (!state->temporal_difference_shader) {
                state->gpu_pipeline_error =
                    "No se pudo preparar el shader de comparación temporal en GPU.";
              } else {
                state->gpu_pipeline_error =
                    "No se pudo preparar el shader de estimación de movimiento en GPU.";
              }
            }

            if (state->gpu_frame_textures[0] &&
                state->gpu_frame_textures[1]) {
              const auto write_index = state->next_gpu_texture_index;
              const bool measure_gpu_work =
                  state->gpu_timing_queries.enabled &&
                  !state->gpu_timing_queries.pending &&
                  state->gpu_frames_ready >= 1 &&
                  state->temporal_difference_shader &&
                  state->motion_estimation_shader &&
                  state->gpu_frame_views[0] && state->gpu_frame_views[1] &&
                  state->difference_view && state->motion_field_uav;
              if (measure_gpu_work) {
                state->context->Begin(
                    state->gpu_timing_queries.disjoint.Get());
                state->context->End(
                    state->gpu_timing_queries.copy_start.Get());
              }
              state->context->CopyResource(
                  state->gpu_frame_textures[write_index].Get(),
                  source_texture.Get());
              if (measure_gpu_work) {
                state->context->End(
                    state->gpu_timing_queries.copy_end.Get());
              }
              state->next_gpu_texture_index = 1 - write_index;
              state->gpu_frames_ready =
                  std::min(state->gpu_frames_ready + 1, 2u);
              ++state->gpu_frames_queued;
              bool difference_dispatched = false;
              bool motion_dispatched = false;
              if (state->gpu_frames_ready >= 2 &&
                  state->temporal_difference_shader &&
                  state->gpu_frame_views[0] && state->gpu_frame_views[1] &&
                  state->difference_view) {
                ID3D11ShaderResourceView* input_views[] = {
                    state->gpu_frame_views[1 - write_index].Get(),
                    state->gpu_frame_views[write_index].Get(),
                };
                ID3D11UnorderedAccessView* output_views[] = {
                    state->difference_view.Get(),
                };
                state->context->CSSetShader(
                    state->temporal_difference_shader.Get(), nullptr, 0);
                state->context->CSSetShaderResources(0, 2, input_views);
                state->context->CSSetUnorderedAccessViews(
                    0, 1, output_views, nullptr);
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.difference_start.Get());
                }
                state->context->Dispatch(
                    (processing_description.Width + 7) / 8,
                    (processing_description.Height + 7) / 8, 1);
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.difference_end.Get());
                }
                ID3D11ShaderResourceView* null_input_views[] = {
                    nullptr, nullptr,
                };
                ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
                state->context->CSSetShaderResources(0, 2, null_input_views);
                state->context->CSSetUnorderedAccessViews(
                    0, 1, null_output_views, nullptr);
                state->context->CSSetShader(nullptr, nullptr, 0);
                ++state->gpu_comparisons;
                difference_dispatched = true;
              }
              if (state->gpu_frames_ready >= 2 &&
                  state->motion_estimation_shader &&
                  state->gpu_frame_views[0] && state->gpu_frame_views[1] &&
                  state->motion_field_uav) {
                ID3D11ShaderResourceView* input_views[] = {
                    state->gpu_frame_views[1 - write_index].Get(),
                    state->gpu_frame_views[write_index].Get(),
                };
                ID3D11UnorderedAccessView* output_views[] = {
                    state->motion_field_uav.Get(),
                };
                state->context->CSSetShader(
                    state->motion_estimation_shader.Get(), nullptr, 0);
                state->context->CSSetShaderResources(0, 2, input_views);
                state->context->CSSetUnorderedAccessViews(
                    0, 1, output_views, nullptr);
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.motion_start.Get());
                }
                state->context->Dispatch(
                    (processing_description.Width + 127) / 128,
                    (processing_description.Height + 127) / 128, 1);
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.motion_end.Get());
                }
                ID3D11ShaderResourceView* null_input_views[] = {
                    nullptr, nullptr,
                };
                ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
                state->context->CSSetShaderResources(0, 2, null_input_views);
                state->context->CSSetUnorderedAccessViews(
                    0, 1, null_output_views, nullptr);
                state->context->CSSetShader(nullptr, nullptr, 0);
                ++state->gpu_motion_estimates;
                state->gpu_motion_field_ready = true;
                motion_dispatched = true;
              }
              if (difference_dispatched && motion_dispatched) {
                state->gpu_pipeline_error.clear();
              }
              if (state->generation_preview.running &&
                  difference_dispatched && motion_dispatched) {
                ++state->generation_frame_version;
                state->generation_condition.notify_one();
              }
              if (measure_gpu_work && difference_dispatched &&
                  motion_dispatched) {
                state->context->End(
                    state->gpu_timing_queries.disjoint.Get());
                state->gpu_timing_queries.pending = true;
              }
            }
            state->capture_cpu_ms =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - callback_started_at)
                    .count();
            ++state->capture_cpu_samples;
          } catch (const winrt::hresult_error&) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->gpu_pipeline_error =
                "No se pudo acceder al fotograma GPU capturado.";
          }
        }
      });

  closed_token_ = item_.Closed([state](const auto&, const auto&) {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->running = false;
    state->window_closed = true;
    state->generation_preview.running = false;
    state->generation_thread_stop = true;
    state->generation_condition.notify_all();
  });

  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->width = size.Width;
    state_->height = size.Height;
    state_->running = true;
  }

  try {
    capture_session_.StartCapture();
  } catch (const winrt::hresult_error&) {
    Stop();
    throw;
  }
}

WindowCaptureSession::~WindowCaptureSession() { Stop(); }

void WindowCaptureSession::RunGenerationPreviewWorker() {
  const auto state = state_;
  std::unique_lock<std::mutex> lock(state->mutex);
  unsigned long long processed_version = 0;

  while (true) {
    state->generation_condition.wait(lock, [&] {
      return state->generation_thread_stop ||
             (state->generation_preview.running &&
              state->generation_frame_version > processed_version);
    });
    if (state->generation_thread_stop ||
        !state->generation_preview.running) {
      break;
    }

    processed_version = state->generation_frame_version;
    const size_t current_index = 1 - state->next_gpu_texture_index;
    const size_t previous_index = state->next_gpu_texture_index;
    auto& preview = state->generation_preview;
    const auto copy_and_render_started = std::chrono::steady_clock::now();
    state->context->CopyResource(
        preview.previous_frame.Get(),
        state->gpu_frame_textures[previous_index].Get());
    state->context->CopyResource(
        preview.current_frame.Get(),
        state->gpu_frame_textures[current_index].Get());
    state->context->CopyResource(preview.motion_field.Get(),
                                 state->motion_field_texture.Get());
    RenderGenerationFrame(
        state->context.Get(), preview, preview.previous_frame_view.Get(),
        preview.current_frame_view.Get(), preview.motion_field_view.Get(),
        state->gpu_resource_width, state->gpu_resource_height, 0.0f);
    const double first_render_cpu_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - copy_and_render_started)
            .count();
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain = preview.swap_chain;

    lock.unlock();
    HRESULT present_result = PresentGenerationFrame(swap_chain.Get());
    lock.lock();
    if (FAILED(present_result)) {
      preview.running = false;
      state->generation_thread_stop = true;
      preview.error = "La ventana de generación dejó de presentar frames.";
      break;
    }
    RecordPresentedFrame(preview);
    if (state->generation_thread_stop || !preview.running) {
      break;
    }

    const auto intermediate_render_started = std::chrono::steady_clock::now();
    RenderGenerationFrame(
        state->context.Get(), preview, preview.previous_frame_view.Get(),
        preview.current_frame_view.Get(), preview.motion_field_view.Get(),
        state->gpu_resource_width, state->gpu_resource_height, 0.5f);
    const double intermediate_render_cpu_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - intermediate_render_started)
            .count();

    lock.unlock();
    present_result = PresentGenerationFrame(swap_chain.Get());
    lock.lock();
    if (FAILED(present_result)) {
      preview.running = false;
      state->generation_thread_stop = true;
      preview.error = "La ventana de generación dejó de presentar frames.";
      break;
    }

    RecordPresentedFrame(preview);
    ++preview.generated_frames;
    preview.cpu_ms = first_render_cpu_ms + intermediate_render_cpu_ms;
  }
}

void WindowCaptureSession::StopGenerationPreviewWorker() {
  std::thread generation_thread;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->generation_thread_stop = true;
    state_->generation_preview.running = false;
    state_->generation_condition.notify_all();
    if (state_->generation_thread.joinable()) {
      generation_thread = std::move(state_->generation_thread);
    }
  }
  if (generation_thread.joinable()) {
    generation_thread.join();
  }
}

void WindowCaptureSession::Stop() {
  StopGenerationPreviewWorker();
  if (!capture_session_) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->running = false;
    state_->gpu_frame_textures = {};
    state_->gpu_frame_views = {};
    state_->difference_texture.Reset();
    state_->difference_view.Reset();
    state_->motion_field_texture.Reset();
    state_->motion_field_view.Reset();
    state_->motion_field_uav.Reset();
    state_->gpu_frames_ready = 0;
    state_->gpu_motion_field_ready = false;
    ReleaseGenerationPreview(state_->generation_preview);
  }

  if (frame_pool_) {
    frame_pool_.FrameArrived(frame_arrived_token_);
  }
  if (item_) {
    item_.Closed(closed_token_);
  }
  if (capture_session_) {
    capture_session_.Close();
  }
  if (frame_pool_) {
    frame_pool_.Close();
  }

  capture_session_ = nullptr;
  frame_pool_ = nullptr;
  item_ = nullptr;
}

bool WindowCaptureSession::StartGenerationPreview(std::string* error) {
  StopGenerationPreviewWorker();
  std::lock_guard<std::mutex> lock(state_->mutex);
  if (!state_->running) {
    *error = "Inicia la captura antes de abrir la prueba de generación.";
    return false;
  }
  if (state_->gpu_resource_width <= 0 || state_->gpu_resource_height <= 0) {
    *error = "La captura aún no ha recibido un frame para generar.";
    return false;
  }
  if (!state_->temporal_difference_shader ||
      !state_->motion_estimation_shader ||
      !state_->motion_field_view || !state_->motion_field_uav) {
    *error = "No están disponibles los shaders de generación de movimiento.";
    return false;
  }

  state_->generation_thread_stop = false;
  state_->generation_frame_version = 0;
  const auto state = state_;
  if (!CreateGenerationPreview(
      state->d3d_device.Get(), state->gpu_resource_width,
      state->gpu_resource_height, state->gpu_resource_format,
      state->generation_preview, error, [state] {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->generation_preview.running = false;
        state->generation_thread_stop = true;
        state->generation_condition.notify_all();
      })) {
    return false;
  }
  try {
    state_->generation_thread =
        std::thread([this] { RunGenerationPreviewWorker(); });
  } catch (const std::system_error&) {
    *error = "No se pudo iniciar el hilo de presentación de generación.";
    ReleaseGenerationPreview(state_->generation_preview);
    return false;
  }
  return true;
}

void WindowCaptureSession::StopGenerationPreview() {
  StopGenerationPreviewWorker();
  std::lock_guard<std::mutex> lock(state_->mutex);
  ReleaseGenerationPreview(state_->generation_preview);
  state_->generation_thread_stop = false;
}

WindowCaptureMetrics WindowCaptureSession::GetMetrics() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto now = std::chrono::steady_clock::now();
  while (!state_->recent_frames.empty() &&
         now - state_->recent_frames.front().received_at >
             kFrameRateWindow) {
    state_->recent_frames.pop_front();
  }
  while (!state_->generation_preview.present_times.empty() &&
         now - state_->generation_preview.present_times.front() >
             kFrameRateWindow) {
    state_->generation_preview.present_times.pop_front();
  }
  if (state_->generation_preview.present_times.size() > 1) {
    const auto output_duration = std::chrono::duration<double>(
        state_->generation_preview.present_times.back() -
        state_->generation_preview.present_times.front());
    state_->generation_preview.frames_per_second =
        output_duration.count() > 0
            ? static_cast<double>(
                  state_->generation_preview.present_times.size() - 1) /
                  output_duration.count()
            : 0;
  } else {
    state_->generation_preview.frames_per_second = 0;
  }

  double frames_per_second = 0;
  if (state_->recent_frames.size() > 1) {
    const auto sample_duration = std::chrono::duration<double>(
        state_->recent_frames.back().compositor_time -
        state_->recent_frames.front().compositor_time);
    if (sample_duration.count() > 0) {
      frames_per_second =
          static_cast<double>(state_->recent_frames.size() - 1) /
          sample_duration.count();
    }
  }
  return {
      state_->running,
      state_->window_closed,
      state_->frames_captured,
      frames_per_second,
      state_->width,
      state_->height,
      state_->gpu_frames_queued,
      state_->gpu_comparisons,
      state_->gpu_motion_estimates,
      state_->gpu_frames_ready >= 2,
      state_->gpu_motion_field_ready,
      state_->gpu_timing_metrics.copy_ms,
      state_->gpu_timing_metrics.difference_ms,
      state_->gpu_timing_metrics.motion_ms,
      state_->gpu_timing_metrics.samples,
      state_->gpu_timing_error,
      state_->capture_cpu_ms,
      state_->capture_cpu_samples,
      state_->generation_preview.running,
      state_->generation_preview.generated_frames,
      state_->generation_preview.presented_frames,
      state_->generation_preview.frames_per_second,
      state_->generation_preview.cpu_ms,
      state_->generation_preview.error,
      state_->gpu_pipeline_error,
  };
}
