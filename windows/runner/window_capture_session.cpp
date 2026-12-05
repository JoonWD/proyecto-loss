#include "window_capture_session.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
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
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
namespace direct3d = winrt::Windows::Graphics::DirectX::Direct3D11;

constexpr auto kFrameRateWindow = std::chrono::milliseconds(500);
constexpr auto kFramePacingWindow = std::chrono::seconds(5);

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
cbuffer MotionParameters : register(b0) {
  uint BlockSize;
  uint SearchRadius;
  uint CoarseBlockSize;
  uint Padding;
};

Texture2D<float4> PreviousFrame : register(t0);
Texture2D<float4> CurrentFrame : register(t1);
Texture2D<float4> CoarseMotionField : register(t2);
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

    const int sample_near = max((int)BlockSize / 4, 1);
    const int sample_far = max((int)(BlockSize * 3) / 4, sample_near + 1);
    const int2 sample_offset = int2((sample & 1) == 0 ? sample_near : sample_far,
                                    (sample & 2) == 0 ? sample_near : sample_far);
    const int2 current_coordinate = int2(origin) + sample_offset;
    const int2 previous_coordinate =
        clamp(current_coordinate - displacement, int2(0, 0), upper_bound);
    const float previous_luma =
        Luminance(PreviousFrame.Load(int3(previous_coordinate, 0)).rgb);
    sad += abs(current_luminance[sample] - previous_luma);
  }

  return sample_count == 0 ? 1.0 : sad / sample_count;
}

void UpdateBestCandidate(float cost, int2 displacement,
                         inout float best_cost,
                         inout float second_best_cost,
                         inout int2 best_displacement) {
  const int displacement_magnitude =
      abs(displacement.x) + abs(displacement.y);
  const int best_magnitude =
      abs(best_displacement.x) + abs(best_displacement.y);
  if (cost < best_cost - 1.0e-6 ||
      (abs(cost - best_cost) <= 1.0e-6 &&
       displacement_magnitude < best_magnitude)) {
    second_best_cost = min(second_best_cost, best_cost);
    best_cost = cost;
    best_displacement = displacement;
  } else if (cost < second_best_cost) {
    second_best_cost = cost;
  }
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

  const uint2 block_origin = thread_id.xy * BlockSize;
  float4 current_luminance = 0.0;
  uint4 valid_samples = 0;
  uint sample_count = 0;
  const int sample_near = max((int)BlockSize / 4, 1);
  const int sample_far = max((int)(BlockSize * 3) / 4, sample_near + 1);
  const int2 sample_0 = int2(block_origin) + int2(sample_near, sample_near);
  if (sample_0.x < (int)width && sample_0.y < (int)height) {
    current_luminance.x =
        Luminance(CurrentFrame.Load(int3(sample_0, 0)).rgb);
    valid_samples.x = 1;
    ++sample_count;
  }
  const int2 sample_1 = int2(block_origin) + int2(sample_far, sample_near);
  if (sample_1.x < (int)width && sample_1.y < (int)height) {
    current_luminance.y =
        Luminance(CurrentFrame.Load(int3(sample_1, 0)).rgb);
    valid_samples.y = 1;
    ++sample_count;
  }
  const int2 sample_2 = int2(block_origin) + int2(sample_near, sample_far);
  if (sample_2.x < (int)width && sample_2.y < (int)height) {
    current_luminance.z =
        Luminance(CurrentFrame.Load(int3(sample_2, 0)).rgb);
    valid_samples.z = 1;
    ++sample_count;
  }
  const int2 sample_3 = int2(block_origin) + int2(sample_far, sample_far);
  if (sample_3.x < (int)width && sample_3.y < (int)height) {
    current_luminance.w =
        Luminance(CurrentFrame.Load(int3(sample_3, 0)).rgb);
    valid_samples.w = 1;
    ++sample_count;
  }

  float best_cost = 1.0e6;
  float second_best_cost = 1.0e6;
  int2 best_displacement = int2(0, 0);
  int2 search_center = int2(0, 0);
  float4 coarse_motion = 0.0;
  if (CoarseBlockSize > 0) {
    uint coarse_width;
    uint coarse_height;
    CoarseMotionField.GetDimensions(coarse_width, coarse_height);
    const uint2 coarse_cell =
        min(block_origin / CoarseBlockSize,
            uint2(coarse_width - 1, coarse_height - 1));
    coarse_motion = CoarseMotionField.Load(int3(coarse_cell, 0));
    search_center = int2(round(coarse_motion.xy));
  }

  [loop]
  for (int y = -(int)SearchRadius; y <= (int)SearchRadius; ++y) {
    [loop]
    for (int x = -(int)SearchRadius; x <= (int)SearchRadius; ++x) {
      const int2 displacement = search_center + int2(x, y);
      const float cost =
          BlockSad(block_origin, displacement, width, height,
                   current_luminance, valid_samples, sample_count);
      UpdateBestCandidate(cost, displacement, best_cost, second_best_cost,
                          best_displacement);
    }
  }

  const float confidence =
      saturate((second_best_cost - best_cost) / max(second_best_cost, 1.0e-5));
  const float final_confidence =
      CoarseBlockSize > 0 ? min(confidence, coarse_motion.z) : confidence;
  const float final_error =
      CoarseBlockSize > 0
          ? max(max(best_cost, coarse_motion.w),
                coarse_motion.z < 0.25 ? 0.2 : 0.0)
          : best_cost;
  // The displacement maps a point in the previous frame to the current frame.
  MotionField[thread_id.xy] =
      float4(float2(best_displacement), final_confidence, final_error);
}
)";

constexpr char kGenerationPreviewShader[] = R"(
cbuffer GenerationParameters : register(b0) {
  float2 FrameSize;
  float Alpha;
  float MotionBlockSize;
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
  const float4 motion =
      MotionField.Load(int3(pixel / (uint)MotionBlockSize, 0));
  uint motion_width;
  uint motion_height;
  MotionField.GetDimensions(motion_width, motion_height);
  const int2 motion_cell = int2(pixel / (uint)MotionBlockSize);
  const int2 motion_offsets[4] = {
      int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1),
  };
  float coherent_neighbors = 0.0;
  [unroll]
  for (uint neighbor_index = 0; neighbor_index < 4; ++neighbor_index) {
    const int2 neighbor_cell =
        clamp(motion_cell + motion_offsets[neighbor_index], int2(0, 0),
              int2(motion_width - 1, motion_height - 1));
    const float2 neighbor_motion =
        MotionField.Load(int3(neighbor_cell, 0)).xy;
    coherent_neighbors +=
        all(abs(neighbor_motion - motion.xy) <= 1.0) ? 1.0 : 0.0;
  }
  const float2 displacement = motion.xy / FrameSize;
  const float4 previous = PreviousFrame.SampleLevel(
      LinearClamp, uv - Alpha * displacement, 0.0);
  const float4 current = CurrentFrame.SampleLevel(
      LinearClamp, uv + (1.0 - Alpha) * displacement, 0.0);
  const float4 source_previous =
      PreviousFrame.SampleLevel(LinearClamp, uv, 0.0);
  const float4 source_current =
      CurrentFrame.SampleLevel(LinearClamp, uv, 0.0);
  const float4 nearest_source =
      Alpha < 0.5 ? source_previous : source_current;
  if ((motion.z < 0.25 && motion.w > 0.15) || coherent_neighbors < 2.0) {
    return nearest_source;
  }
  const float photometric_disagreement =
      dot(abs(previous.rgb - current.rgb), float3(0.299, 0.587, 0.114));
  const float occlusion_weight =
      smoothstep(0.08, 0.24, photometric_disagreement);
  const float4 blended = lerp(source_previous, source_current, Alpha);
  const float confidence = smoothstep(0.05, 0.25, motion.z);
  const float error_weight = 1.0 - smoothstep(0.15, 0.35, motion.w);
  const float4 motion_interpolated = lerp(
      blended, lerp(previous, current, Alpha), confidence * error_weight);
  return lerp(motion_interpolated, nearest_source, occlusion_weight);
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

  void SetResizeCallback(std::function<void()> on_resize) {
    on_resize_ = std::move(on_resize);
  }

 protected:
  bool OnCreate() override {
    back_button_ =
        CreateOverlayButton(L"Volver", kBackButtonWidth, kBackButtonHeight);
    fullscreen_button_ = CreateOverlayButton(
        L"Pantalla completa", kFullscreenButtonSize, kFullscreenButtonSize);
    if (back_button_ == nullptr || fullscreen_button_ == nullptr) {
      return false;
    }

    if (!AttachButtonHandler(back_button_) ||
        !AttachButtonHandler(fullscreen_button_)) {
      return false;
    }
    ShowWindow(fullscreen_button_, SW_SHOW);
    ShowWindow(back_button_, SW_HIDE);
    PositionButtons(GetHandle());
    return true;
  }

  void OnDestroy() override {
    DestroyOverlayButton(back_button_);
    DestroyOverlayButton(fullscreen_button_);
    Win32Window::OnDestroy();
  }

  LRESULT MessageHandler(HWND window, UINT message, WPARAM wparam,
                         LPARAM lparam) noexcept override {
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE && is_fullscreen_) {
      LeaveFullscreen(window);
      return 0;
    }

    if ((message == WM_SIZE || message == WM_MOVE) && fullscreen_button_ &&
        back_button_) {
      const bool show_back = is_fullscreen_ || IsZoomed(window);
      ShowWindow(fullscreen_button_, SW_SHOW);
      ShowWindow(back_button_, show_back ? SW_SHOW : SW_HIDE);
      SetWindowTextW(fullscreen_button_,
                     is_fullscreen_ ? L"Salir de pantalla completa"
                                    : L"Pantalla completa");
      InvalidateRect(fullscreen_button_, nullptr, FALSE);
      InvalidateRect(back_button_, nullptr, FALSE);
      PositionButtons(window);
      if (on_resize_) {
        on_resize_();
      }
    }

    return Win32Window::MessageHandler(window, message, wparam, lparam);
  }

 private:
  static constexpr int kBackButtonWidth = 112;
  static constexpr int kBackButtonHeight = 40;
  static constexpr int kFullscreenButtonSize = 48;
  static constexpr int kOverlayMargin = 20;
  static constexpr wchar_t kOwnerProperty[] =
      L"FPSvideo.GenerationPreview.Owner";

  static LRESULT CALLBACK OverlayButtonProcedure(HWND button, UINT message,
                                                  WPARAM wparam,
                                                  LPARAM lparam) {
    auto* owner = reinterpret_cast<GenerationPreviewWindow*>(
        GetPropW(button, kOwnerProperty));
    if (owner == nullptr || owner->button_window_proc_ == nullptr) {
      return DefWindowProcW(button, message, wparam, lparam);
    }

    if (message == WM_PAINT) {
      owner->PaintOverlayButton(button);
      return 0;
    }
    if (message == WM_ERASEBKGND) {
      return 1;
    }
    if (message == WM_MOUSEMOVE) {
      owner->SetButtonHover(button, true);
      TRACKMOUSEEVENT tracking{};
      tracking.cbSize = sizeof(tracking);
      tracking.dwFlags = TME_LEAVE;
      tracking.hwndTrack = button;
      TrackMouseEvent(&tracking);
      return 0;
    }
    if (message == WM_MOUSELEAVE) {
      owner->SetButtonHover(button, false);
      return 0;
    }
    if (message == WM_CAPTURECHANGED) {
      owner->SetButtonPressed(button, false);
      return 0;
    }
    if (message == WM_LBUTTONDOWN) {
      SetCapture(button);
      owner->SetButtonPressed(button, true);
      return 0;
    }
    if (message == WM_LBUTTONUP) {
      const bool was_pressed = GetCapture() == button;
      if (was_pressed) {
        ReleaseCapture();
      }
      owner->SetButtonPressed(button, false);
      POINT point{static_cast<SHORT>(LOWORD(lparam)),
                  static_cast<SHORT>(HIWORD(lparam))};
      RECT client_area{};
      if (was_pressed && GetClientRect(button, &client_area) &&
          PtInRect(&client_area, point)) {
        owner->NotifyButtonClicked(button);
      }
      return 0;
    }
    if (message == BM_CLICK) {
      owner->NotifyButtonClicked(button);
      return 0;
    }
    return CallWindowProcW(owner->button_window_proc_, button, message, wparam,
                           lparam);
  }

  bool AttachButtonHandler(HWND button) {
    if (!SetPropW(button, kOwnerProperty, this)) {
      return false;
    }

    const LONG_PTR previous_procedure = SetWindowLongPtr(
        button, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(&OverlayButtonProcedure));
    if (previous_procedure == 0) {
      RemovePropW(button, kOwnerProperty);
      return false;
    }

    button_window_proc_ = reinterpret_cast<WNDPROC>(previous_procedure);
    return true;
  }

  void SetButtonHover(HWND button, bool hovered) {
    bool& current_state =
        button == fullscreen_button_ ? fullscreen_hovered_ : back_hovered_;
    if (current_state == hovered) {
      return;
    }

    current_state = hovered;
    InvalidateRect(button, nullptr, FALSE);
  }

  void SetButtonPressed(HWND button, bool pressed) {
    bool& current_state =
        button == fullscreen_button_ ? fullscreen_pressed_ : back_pressed_;
    if (current_state == pressed) {
      return;
    }

    current_state = pressed;
    InvalidateRect(button, nullptr, FALSE);
  }

  void PaintOverlayButton(HWND button) {
    PAINTSTRUCT paint{};
    HDC device_context = BeginPaint(button, &paint);
    RECT bounds{};
    GetClientRect(button, &bounds);
    const bool is_fullscreen_button = button == fullscreen_button_;
    const bool hovered =
        is_fullscreen_button ? fullscreen_hovered_ : back_hovered_;
    const bool pressed =
        is_fullscreen_button ? fullscreen_pressed_ : back_pressed_;
    const COLORREF background =
        pressed ? RGB(68, 68, 68)
                : hovered ? RGB(48, 48, 48) : RGB(24, 24, 24);
    HBRUSH background_brush = CreateSolidBrush(background);
    FillRect(device_context, &bounds, background_brush);
    DeleteObject(background_brush);

    HPEN icon_pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    HGDIOBJ previous_pen = SelectObject(device_context, icon_pen);
    if (is_fullscreen_button) {
      DrawFullscreenIcon(device_context, is_fullscreen_);
    } else {
      DrawBackButton(device_context, bounds);
    }
    SelectObject(device_context, previous_pen);
    DeleteObject(icon_pen);
    EndPaint(button, &paint);
  }

  static void DrawFullscreenIcon(HDC device_context, bool is_fullscreen) {
    const int left = 13;
    const int top = 13;
    const int right = 35;
    const int bottom = 35;
    const int arm = 7;

    if (is_fullscreen) {
      MoveToEx(device_context, left + arm, top, nullptr);
      LineTo(device_context, left + arm, top + arm);
      LineTo(device_context, left, top + arm);
      MoveToEx(device_context, right - arm, top, nullptr);
      LineTo(device_context, right - arm, top + arm);
      LineTo(device_context, right, top + arm);
      MoveToEx(device_context, left + arm, bottom, nullptr);
      LineTo(device_context, left + arm, bottom - arm);
      LineTo(device_context, left, bottom - arm);
      MoveToEx(device_context, right - arm, bottom, nullptr);
      LineTo(device_context, right - arm, bottom - arm);
      LineTo(device_context, right, bottom - arm);
      return;
    }

    MoveToEx(device_context, left, top + arm, nullptr);
    LineTo(device_context, left, top);
    LineTo(device_context, left + arm, top);
    MoveToEx(device_context, right - arm, top, nullptr);
    LineTo(device_context, right, top);
    LineTo(device_context, right, top + arm);
    MoveToEx(device_context, left, bottom - arm, nullptr);
    LineTo(device_context, left, bottom);
    LineTo(device_context, left + arm, bottom);
    MoveToEx(device_context, right - arm, bottom, nullptr);
    LineTo(device_context, right, bottom);
    LineTo(device_context, right, bottom - arm);
  }

  static void DrawBackButton(HDC device_context, const RECT& bounds) {
    SetBkMode(device_context, TRANSPARENT);
    SetTextColor(device_context, RGB(255, 255, 255));
    MoveToEx(device_context, 28, 20, nullptr);
    LineTo(device_context, 17, 20);
    LineTo(device_context, 23, 14);
    MoveToEx(device_context, 17, 20, nullptr);
    LineTo(device_context, 23, 26);

    HFONT font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    if (font != nullptr) {
      HGDIOBJ previous_font = SelectObject(device_context, font);
      RECT text_bounds = bounds;
      text_bounds.left = 38;
      DrawTextW(device_context, L"Volver", -1, &text_bounds,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE);
      SelectObject(device_context, previous_font);
      DeleteObject(font);
    }
  }

  void DestroyOverlayButton(HWND& button) {
    if (button != nullptr) {
      DestroyWindow(button);
      button = nullptr;
    }
  }

  HWND CreateOverlayButton(const wchar_t* accessible_name, int width,
                           int height) {
    HWND button = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"BUTTON",
        accessible_name, WS_POPUP | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, width,
        height, GetHandle(), nullptr, GetModuleHandle(nullptr), nullptr);
    if (button == nullptr) {
      return nullptr;
    }

    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, 10, 10);
    if (region == nullptr || SetWindowRgn(button, region, TRUE) == 0) {
      if (region != nullptr) {
        DeleteObject(region);
      }
      DestroyWindow(button);
      return nullptr;
    }
    return button;
  }

  void NotifyButtonClicked(HWND button) {
    if (button == fullscreen_button_) {
      if (is_fullscreen_) {
        LeaveFullscreen(GetHandle());
      } else {
        EnterFullscreen(GetHandle());
      }
      return;
    }

    if (button == back_button_) {
      if (on_back_) {
        on_back_();
      }
      ShowWindow(back_button_, SW_HIDE);
      ShowWindow(fullscreen_button_, SW_HIDE);
      ShowWindow(GetHandle(), SW_HIDE);
    }
  }

  void PositionButtons(HWND window) {
    RECT client_area{};
    if (!GetClientRect(window, &client_area)) {
      return;
    }

    POINT back_origin{kOverlayMargin, kOverlayMargin};
    POINT fullscreen_origin{
        client_area.right - kOverlayMargin - kFullscreenButtonSize,
        client_area.bottom - kOverlayMargin - kFullscreenButtonSize};
    if (!ClientToScreen(window, &back_origin) ||
        !ClientToScreen(window, &fullscreen_origin)) {
      return;
    }

    SetWindowPos(back_button_, HWND_TOP, back_origin.x, back_origin.y,
                 kBackButtonWidth, kBackButtonHeight, SWP_NOACTIVATE);
    SetWindowPos(fullscreen_button_, HWND_TOP, fullscreen_origin.x,
                 fullscreen_origin.y, kFullscreenButtonSize,
                 kFullscreenButtonSize, SWP_NOACTIVATE);
  }

  void EnterFullscreen(HWND window) {
    if (is_fullscreen_) {
      return;
    }

    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!GetWindowPlacement(window, &placement)) {
      return;
    }

    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    if (!GetMonitorInfo(monitor, &monitor_info)) {
      return;
    }

    windowed_placement_ = placement;
    windowed_style_ = GetWindowLongPtr(window, GWL_STYLE);
    is_fullscreen_ = true;
    SetWindowLongPtr(window, GWL_STYLE,
                     (windowed_style_ & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
    const RECT& bounds = monitor_info.rcMonitor;
    if (!SetWindowPos(window, HWND_TOP, bounds.left, bounds.top,
                      bounds.right - bounds.left, bounds.bottom - bounds.top,
                      SWP_FRAMECHANGED | SWP_NOOWNERZORDER)) {
      is_fullscreen_ = false;
      SetWindowLongPtr(window, GWL_STYLE, windowed_style_);
      SetWindowPlacement(window, &windowed_placement_);
    }
  }

  void LeaveFullscreen(HWND window) {
    if (!is_fullscreen_) {
      return;
    }

    is_fullscreen_ = false;
    SetWindowLongPtr(window, GWL_STYLE, windowed_style_);
    SetWindowPlacement(window, &windowed_placement_);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                     SWP_FRAMECHANGED);
  }

  std::function<void()> on_back_;
  std::function<void()> on_resize_;
  WNDPROC button_window_proc_ = nullptr;
  HWND fullscreen_button_ = nullptr;
  HWND back_button_ = nullptr;
  LONG_PTR windowed_style_ = 0;
  WINDOWPLACEMENT windowed_placement_{};
  bool is_fullscreen_ = false;
  bool fullscreen_hovered_ = false;
  bool fullscreen_pressed_ = false;
  bool back_hovered_ = false;
  bool back_pressed_ = false;
};

struct GenerationPreview {
  std::unique_ptr<GenerationPreviewWindow> window;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
  HANDLE frame_latency_waitable_object = nullptr;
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
  UINT display_refresh_rate = 60;
  unsigned long long window_size_version = 0;
  UINT motion_block_size = 16;
  bool running = false;
  unsigned long long generated_frames = 0;
  unsigned long long presented_frames = 0;
  unsigned long long dropped_snapshots = 0;
  UINT previous_present_count = 0;
  UINT previous_present_refresh_count = 0;
  LONGLONG previous_present_qpc_time = 0;
  LONGLONG qpc_frequency = 0;
  bool pacing_baseline_valid = false;
  double frames_per_second = 0;
  double cpu_ms = 0;
  struct PacingSample {
    std::chrono::steady_clock::time_point sampled_at;
    double absolute_jitter_ms;
    UINT refresh_delta;
  };
  std::deque<std::chrono::steady_clock::time_point> present_times;
  std::deque<PacingSample> pacing_samples;
  std::string error;
};

constexpr size_t kGenerationSnapshotCount = 2;
constexpr UINT kGenerationSwapChainFlags =
    DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

struct GenerationFrameSnapshot {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> previous_frame;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> current_frame;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> motion_field;
  std::chrono::steady_clock::time_point current_frame_received_at;
  std::chrono::steady_clock::duration source_interval{};
};

UINT GetMonitorRefreshRate(HWND window);

struct GenerationParameters {
  float frame_width;
  float frame_height;
  float alpha;
  float motion_block_size;
};

struct MotionEstimationParameters {
  UINT block_size;
  UINT search_radius;
  UINT coarse_block_size;
  UINT padding;
};

HRESULT CreateMotionFieldResources(
    ID3D11Device* device, UINT frame_width, UINT frame_height,
    UINT block_size,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& motion_field_texture,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& motion_field_view,
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>& motion_field_uav) {
  motion_field_texture.Reset();
  motion_field_view.Reset();
  motion_field_uav.Reset();

  D3D11_TEXTURE2D_DESC description{};
  description.Width = (frame_width + block_size - 1) / block_size;
  description.Height = (frame_height + block_size - 1) / block_size;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

  HRESULT result = device->CreateTexture2D(
      &description, nullptr, &motion_field_texture);
  if (SUCCEEDED(result)) {
    result = device->CreateShaderResourceView(
        motion_field_texture.Get(), nullptr, &motion_field_view);
  }
  if (SUCCEEDED(result)) {
    result = device->CreateUnorderedAccessView(
        motion_field_texture.Get(), nullptr, &motion_field_uav);
  }
  if (FAILED(result)) {
    motion_field_texture.Reset();
    motion_field_view.Reset();
    motion_field_uav.Reset();
  }
  return result;
}

HRESULT CreateSnapshotTexture(
    ID3D11Device* device, ID3D11Texture2D* source,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& snapshot) {
  D3D11_TEXTURE2D_DESC description{};
  source->GetDesc(&description);
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = 0;
  description.CPUAccessFlags = 0;
  description.MiscFlags = 0;
  return device->CreateTexture2D(&description, nullptr, &snapshot);
}

HRESULT CreateGenerationFrameSnapshots(
    ID3D11Device* device, ID3D11Texture2D* previous_frame,
    ID3D11Texture2D* current_frame, ID3D11Texture2D* motion_field,
    std::array<GenerationFrameSnapshot, kGenerationSnapshotCount>& snapshots) {
  for (auto& snapshot : snapshots) {
    HRESULT result = CreateSnapshotTexture(device, previous_frame,
                                           snapshot.previous_frame);
    if (SUCCEEDED(result)) {
      result = CreateSnapshotTexture(device, current_frame,
                                     snapshot.current_frame);
    }
    if (SUCCEEDED(result)) {
      result = CreateSnapshotTexture(device, motion_field,
                                     snapshot.motion_field);
    }
    if (FAILED(result)) {
      for (auto& created_snapshot : snapshots) {
        created_snapshot.previous_frame.Reset();
        created_snapshot.current_frame.Reset();
        created_snapshot.motion_field.Reset();
      }
      return result;
    }
  }
  return S_OK;
}

void ReleaseGenerationResources(GenerationPreview& preview) {
  preview.running = false;
  if (preview.frame_latency_waitable_object) {
    CloseHandle(preview.frame_latency_waitable_object);
    preview.frame_latency_waitable_object = nullptr;
  }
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
                             UINT motion_block_size,
                             GenerationPreview& preview,
                             std::string* error,
                             std::function<void()> on_back,
                             std::function<void()> on_resize) {
  ReleaseGenerationPreview(preview);
  preview.error.clear();
  preview.generated_frames = 0;
  preview.presented_frames = 0;
  preview.dropped_snapshots = 0;
  preview.previous_present_count = 0;
  preview.previous_present_refresh_count = 0;
  preview.previous_present_qpc_time = 0;
  preview.pacing_baseline_valid = false;
  LARGE_INTEGER qpc_frequency{};
  if (!QueryPerformanceFrequency(&qpc_frequency) ||
      qpc_frequency.QuadPart <= 0) {
    preview.error = "No se pudo consultar la frecuencia del reloj de Windows.";
    *error = preview.error;
    return false;
  }
  preview.qpc_frequency = qpc_frequency.QuadPart;
  preview.frames_per_second = 0;
  preview.cpu_ms = 0;
  preview.motion_block_size = motion_block_size;
  preview.present_times.clear();
  preview.pacing_samples.clear();

  preview.window = std::make_unique<GenerationPreviewWindow>(
      std::move(on_back));
  if (!preview.window->Create(
          L"FPSvideo - Generaci\u00F3n experimental",
          Win32Window::Point(100, 100),
          Win32Window::Size(static_cast<unsigned int>(frame_width),
                            static_cast<unsigned int>(frame_height)))) {
    preview.error = "No se pudo crear la ventana de generación.";
    *error = preview.error;
    ReleaseGenerationPreview(preview);
    return false;
  }
  preview.window->Show();
  preview.window->SetResizeCallback(std::move(on_resize));
  preview.display_refresh_rate =
      GetMonitorRefreshRate(preview.window->GetHandle());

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
  swap_chain_description.Flags = kGenerationSwapChainFlags;
  if (SUCCEEDED(result)) {
    result = factory->CreateSwapChainForHwnd(
        device, preview.window->GetHandle(), &swap_chain_description, nullptr,
        nullptr, &preview.swap_chain);
  }
  Microsoft::WRL::ComPtr<IDXGISwapChain2> swap_chain2;
  if (SUCCEEDED(result)) {
    result = preview.swap_chain.As(&swap_chain2);
  }
  if (SUCCEEDED(result)) {
    result = swap_chain2->SetMaximumFrameLatency(1);
  }
  if (SUCCEEDED(result)) {
    preview.frame_latency_waitable_object =
        swap_chain2->GetFrameLatencyWaitableObject();
    if (!preview.frame_latency_waitable_object) {
      result = DXGI_ERROR_INVALID_CALL;
    }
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
      (static_cast<UINT>(frame_width) + motion_block_size - 1) /
      motion_block_size;
  motion_description.Height =
      (static_cast<UINT>(frame_height) + motion_block_size - 1) /
      motion_block_size;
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

HRESULT ResizeGenerationPreview(ID3D11Device* device,
                                GenerationPreview& preview,
                                bool* output_ready) {
  *output_ready = false;
  const RECT client_area = preview.window->GetClientArea();
  const UINT width =
      static_cast<UINT>(client_area.right - client_area.left);
  const UINT height =
      static_cast<UINT>(client_area.bottom - client_area.top);
  if (width == 0 || height == 0) {
    return S_OK;
  }
  if (width == preview.output_width && height == preview.output_height &&
      preview.render_target) {
    *output_ready = true;
    return S_OK;
  }

  preview.render_target.Reset();
  HRESULT result = preview.swap_chain->ResizeBuffers(
      0, width, height, DXGI_FORMAT_UNKNOWN, kGenerationSwapChainFlags);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
  if (SUCCEEDED(result)) {
    result = preview.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
  }
  if (SUCCEEDED(result)) {
    result = device->CreateRenderTargetView(
        back_buffer.Get(), nullptr, &preview.render_target);
  }
  if (FAILED(result)) {
    return result;
  }

  preview.output_width = width;
  preview.output_height = height;
  *output_ready = true;
  return S_OK;
}

void RenderGenerationFrame(ID3D11DeviceContext* context,
                           GenerationPreview& preview,
                           ID3D11ShaderResourceView* previous_frame,
                           ID3D11ShaderResourceView* current_frame,
                           ID3D11ShaderResourceView* motion_field,
                           int frame_width, int frame_height, float alpha) {
  const GenerationParameters parameters{
      static_cast<float>(frame_width), static_cast<float>(frame_height), alpha,
      static_cast<float>(preview.motion_block_size)};
  context->UpdateSubresource(preview.parameters.Get(), 0, nullptr, &parameters,
                             0, 0);

  const float scale = std::min(
      static_cast<float>(preview.output_width) / frame_width,
      static_cast<float>(preview.output_height) / frame_height);
  const float viewport_width = frame_width * scale;
  const float viewport_height = frame_height * scale;
  const float clear_color[] = {0.0f, 0.0f, 0.0f, 1.0f};
  context->ClearRenderTargetView(preview.render_target.Get(), clear_color);
  const D3D11_VIEWPORT viewport{
      (static_cast<float>(preview.output_width) - viewport_width) / 2.0f,
      (static_cast<float>(preview.output_height) - viewport_height) / 2.0f,
      viewport_width,
      viewport_height,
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

UINT GetMonitorRefreshRate(HWND window) {
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  MONITORINFOEXW monitor_info{};
  monitor_info.cbSize = sizeof(monitor_info);
  if (!GetMonitorInfoW(monitor,
                       reinterpret_cast<MONITORINFO*>(&monitor_info))) {
    return 60;
  }

  DEVMODEW display_mode{};
  display_mode.dmSize = sizeof(display_mode);
  if (!EnumDisplaySettingsW(monitor_info.szDevice, ENUM_CURRENT_SETTINGS,
                            &display_mode) ||
      display_mode.dmDisplayFrequency < 24 ||
      display_mode.dmDisplayFrequency > 1000) {
    return 60;
  }
  return display_mode.dmDisplayFrequency;
}

std::chrono::steady_clock::duration GetRefreshInterval(
    const GenerationPreview& preview) {
  const double refresh_rate =
      std::max(static_cast<double>(preview.display_refresh_rate), 1.0);
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
      std::chrono::duration<double>(1.0 / refresh_rate));
}

void RecordPresentedFrame(GenerationPreview& preview,
                          IDXGISwapChain* swap_chain) {
  ++preview.presented_frames;
  const auto presented_at = std::chrono::steady_clock::now();
  preview.present_times.push_back(presented_at);
  while (!preview.present_times.empty() &&
         presented_at - preview.present_times.front() > kFrameRateWindow) {
    preview.present_times.pop_front();
  }
  while (!preview.pacing_samples.empty() &&
         presented_at - preview.pacing_samples.front().sampled_at >
             kFramePacingWindow) {
    preview.pacing_samples.pop_front();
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

  DXGI_FRAME_STATISTICS statistics{};
  if (FAILED(swap_chain->GetFrameStatistics(&statistics))) {
    preview.pacing_baseline_valid = false;
    return;
  }
  if (statistics.PresentCount == 0) {
    preview.pacing_baseline_valid = false;
    return;
  }
  LARGE_INTEGER present_qpc_time{};
  if (!QueryPerformanceCounter(&present_qpc_time)) {
    preview.pacing_baseline_valid = false;
    return;
  }
  if (!preview.pacing_baseline_valid) {
    preview.previous_present_count = statistics.PresentCount;
    preview.previous_present_refresh_count = statistics.PresentRefreshCount;
    preview.previous_present_qpc_time = present_qpc_time.QuadPart;
    preview.pacing_baseline_valid = true;
    return;
  }

  if (statistics.PresentCount <= preview.previous_present_count) {
    return;
  }
  if (present_qpc_time.QuadPart <= preview.previous_present_qpc_time ||
      statistics.PresentRefreshCount <
          preview.previous_present_refresh_count) {
    preview.pacing_baseline_valid = false;
    return;
  }

  const UINT refresh_delta =
      statistics.PresentRefreshCount - preview.previous_present_refresh_count;
  const double elapsed_ms =
      static_cast<double>(present_qpc_time.QuadPart -
                          preview.previous_present_qpc_time) *
      1000.0 / static_cast<double>(preview.qpc_frequency);
  const double refresh_rate =
      std::max(static_cast<double>(preview.display_refresh_rate), 1.0);
  const double max_plausible_refresh_delta =
      std::ceil(elapsed_ms * refresh_rate / 1000.0) + 2.0;
  if (refresh_delta > 0 &&
      static_cast<double>(refresh_delta) <= max_plausible_refresh_delta) {
    const double expected_ms =
        static_cast<double>(refresh_delta) * 1000.0 / refresh_rate;
    preview.pacing_samples.push_back(
        {presented_at, std::abs(elapsed_ms - expected_ms), refresh_delta});
  }
  preview.previous_present_count = statistics.PresentCount;
  preview.previous_present_refresh_count = statistics.PresentRefreshCount;
  preview.previous_present_qpc_time = present_qpc_time.QuadPart;
  preview.pacing_baseline_valid = true;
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
  std::array<GenerationFrameSnapshot, kGenerationSnapshotCount>
      generation_snapshots;
  std::deque<size_t> pending_generation_frames;
  size_t next_generation_snapshot = 0;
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
  UINT motion_block_size = 16;
  bool ultra_motion_enabled = false;
  DXGI_FORMAT gpu_resource_format = DXGI_FORMAT_UNKNOWN;
  bool gpu_resource_setup_attempted = false;
  size_t next_gpu_texture_index = 0;
  std::string gpu_pipeline_error;
  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 2> gpu_frame_textures;
  std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2>
      gpu_frame_views;
  std::array<winrt::Windows::Foundation::TimeSpan, 2>
      gpu_frame_compositor_times{};
  std::array<std::chrono::steady_clock::time_point, 2>
      gpu_frame_received_times{};
  Microsoft::WRL::ComPtr<ID3D11Texture2D> difference_texture;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> difference_view;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> temporal_difference_shader;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> motion_field_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> motion_field_view;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> motion_field_uav;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> coarse_motion_field_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> coarse_motion_field_view;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> coarse_motion_field_uav;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> wide_motion_field_texture;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> wide_motion_field_view;
  Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> wide_motion_field_uav;
  Microsoft::WRL::ComPtr<ID3D11ComputeShader> motion_estimation_shader;
  Microsoft::WRL::ComPtr<ID3D11Buffer> motion_estimation_parameters;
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
  if (SUCCEEDED(motion_shader_result)) {
    D3D11_BUFFER_DESC parameters_description{};
    parameters_description.ByteWidth = sizeof(MotionEstimationParameters);
    parameters_description.Usage = D3D11_USAGE_DEFAULT;
    parameters_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    motion_shader_result = state_->d3d_device->CreateBuffer(
        &parameters_description, nullptr,
        &state_->motion_estimation_parameters);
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
              state->pending_generation_frames.clear();
              state->next_generation_snapshot = 0;
              for (auto& snapshot : state->generation_snapshots) {
                snapshot.previous_frame.Reset();
                snapshot.current_frame.Reset();
                snapshot.motion_field.Reset();
              }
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
              state->coarse_motion_field_texture.Reset();
              state->coarse_motion_field_view.Reset();
              state->coarse_motion_field_uav.Reset();
              state->wide_motion_field_texture.Reset();
              state->wide_motion_field_view.Reset();
              state->wide_motion_field_uav.Reset();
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
                  state->motion_estimation_shader &&
                  state->motion_estimation_parameters) {
                create_result = CreateMotionFieldResources(
                    state->d3d_device.Get(), processing_description.Width,
                    processing_description.Height, state->motion_block_size,
                    state->motion_field_texture, state->motion_field_view,
                    state->motion_field_uav);
              }
              if (SUCCEEDED(create_result) && state->ultra_motion_enabled) {
                create_result = CreateMotionFieldResources(
                    state->d3d_device.Get(), processing_description.Width,
                    processing_description.Height, 8,
                    state->coarse_motion_field_texture,
                    state->coarse_motion_field_view,
                    state->coarse_motion_field_uav);
              }
              if (SUCCEEDED(create_result) && state->ultra_motion_enabled) {
                create_result = CreateMotionFieldResources(
                    state->d3d_device.Get(), processing_description.Width,
                    processing_description.Height, 16,
                    state->wide_motion_field_texture,
                    state->wide_motion_field_view,
                    state->wide_motion_field_uav);
              }
              if (FAILED(create_result)) {
                state->gpu_frame_textures = {};
                state->gpu_frame_views = {};
                state->difference_texture.Reset();
                state->difference_view.Reset();
                state->motion_field_texture.Reset();
                state->motion_field_view.Reset();
                state->motion_field_uav.Reset();
                state->coarse_motion_field_texture.Reset();
                state->coarse_motion_field_view.Reset();
                state->coarse_motion_field_uav.Reset();
                state->wide_motion_field_texture.Reset();
                state->wide_motion_field_view.Reset();
                state->wide_motion_field_uav.Reset();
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
              state->gpu_frame_compositor_times[write_index] =
                  compositor_time;
              state->gpu_frame_received_times[write_index] = received_at;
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
                  state->motion_estimation_parameters &&
                  state->gpu_frame_views[0] && state->gpu_frame_views[1] &&
                  state->motion_field_uav &&
                  (!state->ultra_motion_enabled ||
                   (state->coarse_motion_field_view &&
                    state->coarse_motion_field_uav &&
                    state->wide_motion_field_view &&
                    state->wide_motion_field_uav))) {
                state->context->CSSetShader(
                    state->motion_estimation_shader.Get(), nullptr, 0);
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.motion_start.Get());
                }
                const auto dispatch_motion_pass =
                    [&](UINT block_size, UINT search_radius,
                        UINT coarse_block_size,
                        ID3D11UnorderedAccessView* output_view,
                        ID3D11ShaderResourceView* coarse_view) {
                      const MotionEstimationParameters parameters{
                          block_size, search_radius, coarse_block_size, 0};
                      state->context->UpdateSubresource(
                          state->motion_estimation_parameters.Get(), 0,
                          nullptr, &parameters, 0, 0);
                      ID3D11Buffer* parameter_buffers[] = {
                          state->motion_estimation_parameters.Get()};
                      state->context->CSSetConstantBuffers(
                          0, 1, parameter_buffers);
                      ID3D11ShaderResourceView* input_views[] = {
                          state->gpu_frame_views[1 - write_index].Get(),
                          state->gpu_frame_views[write_index].Get(),
                          coarse_view};
                      state->context->CSSetShaderResources(0, 3, input_views);
                      ID3D11UnorderedAccessView* output_views[] = {
                          output_view};
                      state->context->CSSetUnorderedAccessViews(
                          0, 1, output_views, nullptr);
                      const UINT field_width =
                          (processing_description.Width + block_size - 1) /
                          block_size;
                      const UINT field_height =
                          (processing_description.Height + block_size - 1) /
                          block_size;
                      state->context->Dispatch((field_width + 7) / 8,
                                                (field_height + 7) / 8, 1);
                      ID3D11ShaderResourceView* null_input_views[] = {
                          nullptr, nullptr, nullptr};
                      ID3D11UnorderedAccessView* null_output_views[] = {
                          nullptr};
                      ID3D11Buffer* null_parameter_buffers[] = {nullptr};
                      state->context->CSSetShaderResources(
                          0, 3, null_input_views);
                      state->context->CSSetUnorderedAccessViews(
                          0, 1, null_output_views, nullptr);
                      state->context->CSSetConstantBuffers(
                          0, 1, null_parameter_buffers);
                    };
                if (state->ultra_motion_enabled) {
                  dispatch_motion_pass(
                      16, 8, 0, state->wide_motion_field_uav.Get(), nullptr);
                  dispatch_motion_pass(
                      8, 4, 16, state->coarse_motion_field_uav.Get(),
                      state->wide_motion_field_view.Get());
                  dispatch_motion_pass(
                      state->motion_block_size, 2, 8,
                      state->motion_field_uav.Get(),
                      state->coarse_motion_field_view.Get());
                } else {
                  dispatch_motion_pass(state->motion_block_size, 8, 0,
                                       state->motion_field_uav.Get(), nullptr);
                }
                if (measure_gpu_work) {
                  state->context->End(
                      state->gpu_timing_queries.motion_end.Get());
                }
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
                size_t snapshot_index = state->next_generation_snapshot;
                if (state->pending_generation_frames.size() ==
                    kGenerationSnapshotCount) {
                  snapshot_index = state->pending_generation_frames.front();
                  state->pending_generation_frames.pop_front();
                  ++state->generation_preview.dropped_snapshots;
                }
                state->next_generation_snapshot =
                    (snapshot_index + 1) % kGenerationSnapshotCount;
                auto& snapshot =
                    state->generation_snapshots[snapshot_index];
                state->context->CopyResource(
                    snapshot.previous_frame.Get(),
                    state->gpu_frame_textures[1 - write_index].Get());
                state->context->CopyResource(
                    snapshot.current_frame.Get(),
                    state->gpu_frame_textures[write_index].Get());
                state->context->CopyResource(snapshot.motion_field.Get(),
                                             state->motion_field_texture.Get());
                snapshot.current_frame_received_at = received_at;
                const auto previous_compositor_time =
                    state->gpu_frame_compositor_times[1 - write_index];
                const auto compositor_interval =
                    compositor_time - previous_compositor_time;
                if (compositor_interval.count() > 0) {
                  snapshot.source_interval =
                      std::chrono::duration_cast<
                          std::chrono::steady_clock::duration>(
                          compositor_interval);
                }
                if (snapshot.source_interval <=
                        std::chrono::steady_clock::duration::zero() ||
                    snapshot.source_interval > std::chrono::milliseconds(100)) {
                  snapshot.source_interval =
                      state->gpu_frame_received_times[write_index] -
                      state->gpu_frame_received_times[1 - write_index];
                }
                if (snapshot.source_interval <=
                        std::chrono::steady_clock::duration::zero() ||
                    snapshot.source_interval > std::chrono::milliseconds(100)) {
                  snapshot.source_interval = std::chrono::milliseconds(16);
                }
                state->pending_generation_frames.push_back(snapshot_index);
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
  unsigned long long processed_window_size_version =
      state->generation_preview.window_size_version;
  bool active_pair_ready = false;
  bool endpoint_presented = false;
  std::chrono::steady_clock::time_point active_pair_started_at{};
  std::chrono::steady_clock::duration active_pair_interval{};
  float last_alpha = 0.0f;

  while (true) {
    auto& preview = state->generation_preview;
    if (!active_pair_ready || endpoint_presented) {
      state->generation_condition.wait(lock, [&] {
        return state->generation_thread_stop || !preview.running ||
               !state->pending_generation_frames.empty() ||
               preview.window_size_version > processed_window_size_version;
      });
    }
    if (state->generation_thread_stop ||
        !preview.running) {
      break;
    }

    const bool window_changed =
        preview.window_size_version > processed_window_size_version;
    processed_window_size_version =
        preview.window_size_version;
    if (window_changed) {
      const UINT refresh_rate =
          GetMonitorRefreshRate(preview.window->GetHandle());
      if (refresh_rate != preview.display_refresh_rate) {
        preview.display_refresh_rate = refresh_rate;
        preview.pacing_baseline_valid = false;
        preview.pacing_samples.clear();
      }
    }
    bool output_ready = false;
    const HRESULT resize_result =
        ResizeGenerationPreview(state->d3d_device.Get(), preview,
                                &output_ready);
    if (FAILED(resize_result)) {
      preview.running = false;
      state->generation_thread_stop = true;
      preview.error = "No se pudo ajustar el tamaño de la vista previa.";
      break;
    }
    if (!output_ready) {
      state->generation_condition.wait(lock, [&] {
        return state->generation_thread_stop || !preview.running ||
               preview.window_size_version > processed_window_size_version;
      });
      continue;
    }

    if (state->pending_generation_frames.empty() &&
        (!active_pair_ready || endpoint_presented)) {
      continue;
    }

    const HANDLE frame_latency_waitable_object =
        preview.frame_latency_waitable_object;
    lock.unlock();
    const DWORD wait_result = WaitForSingleObjectEx(
        frame_latency_waitable_object, 100, FALSE);
    const DWORD wait_error =
        wait_result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    lock.lock();
    if (state->generation_thread_stop || !preview.running) {
      break;
    }
    if (wait_result == WAIT_TIMEOUT) {
      continue;
    }
    if (wait_result != WAIT_OBJECT_0) {
      preview.running = false;
      state->generation_thread_stop = true;
      preview.error = wait_result == WAIT_FAILED
                          ? "Falló la sincronización de salida con DXGI (" +
                                std::to_string(wait_error) + ")."
                          : "La espera de salida de DXGI terminó inesperadamente.";
      break;
    }

    const auto next_display_time =
        std::chrono::steady_clock::now() + GetRefreshInterval(preview);
    const bool has_new_snapshot =
        !state->pending_generation_frames.empty();
    size_t snapshot_index = 0;
    while (state->pending_generation_frames.size() > 1) {
      state->pending_generation_frames.pop_front();
      ++preview.dropped_snapshots;
    }
    while (!state->pending_generation_frames.empty()) {
      snapshot_index = state->pending_generation_frames.front();
      state->pending_generation_frames.pop_front();
    }
    if (has_new_snapshot) {
      const auto& snapshot = state->generation_snapshots[snapshot_index];
      state->context->CopyResource(
          preview.previous_frame.Get(), snapshot.previous_frame.Get());
      state->context->CopyResource(
          preview.current_frame.Get(), snapshot.current_frame.Get());
      state->context->CopyResource(preview.motion_field.Get(),
                                   snapshot.motion_field.Get());
      active_pair_started_at = snapshot.current_frame_received_at;
      active_pair_interval = snapshot.source_interval;
      active_pair_ready = true;
      endpoint_presented = false;
      last_alpha = 0.0f;
    }
    if (!active_pair_ready || endpoint_presented) {
      continue;
    }

    const double interval_seconds = std::max(
        std::chrono::duration<double>(active_pair_interval).count(),
        std::chrono::duration<double>(std::chrono::milliseconds(1)).count());
    const double elapsed_seconds =
        std::chrono::duration<double>(next_display_time -
                                      active_pair_started_at)
            .count();
    const float alpha = static_cast<float>(std::clamp(
        elapsed_seconds / interval_seconds, 0.0, 1.0));

    const auto render_started = std::chrono::steady_clock::now();
    RenderGenerationFrame(
        state->context.Get(), preview, preview.previous_frame_view.Get(),
        preview.current_frame_view.Get(), preview.motion_field_view.Get(),
        state->gpu_resource_width, state->gpu_resource_height, alpha);
    preview.cpu_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - render_started)
                         .count();

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain = preview.swap_chain;
    lock.unlock();
    const HRESULT present_result = PresentGenerationFrame(swap_chain.Get());
    lock.lock();
    if (FAILED(present_result)) {
      preview.running = false;
      state->generation_thread_stop = true;
      preview.error = "La ventana de generación dejó de presentar frames.";
      break;
    }

    RecordPresentedFrame(preview, swap_chain.Get());
    if (alpha > last_alpha && alpha < 1.0f) {
      ++preview.generated_frames;
    }
    last_alpha = alpha;
    endpoint_presented = alpha >= 1.0f;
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
    state_->coarse_motion_field_texture.Reset();
    state_->coarse_motion_field_view.Reset();
    state_->coarse_motion_field_uav.Reset();
    state_->wide_motion_field_texture.Reset();
    state_->wide_motion_field_view.Reset();
    state_->wide_motion_field_uav.Reset();
    state_->ultra_motion_enabled = false;
    state_->pending_generation_frames.clear();
    state_->next_generation_snapshot = 0;
    for (auto& snapshot : state_->generation_snapshots) {
      snapshot.previous_frame.Reset();
      snapshot.current_frame.Reset();
      snapshot.motion_field.Reset();
    }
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

bool WindowCaptureSession::StartGenerationPreview(
    FrameGenerationPreset preset, std::string* error) {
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
      !state_->motion_estimation_parameters ||
      !state_->motion_field_view || !state_->motion_field_uav) {
    *error = "No están disponibles los shaders de generación de movimiento.";
    return false;
  }

  const UINT requested_block_size =
      preset == FrameGenerationPreset::kPerformance
          ? 16
          : preset == FrameGenerationPreset::kUltra ? 4 : 8;
  const bool requested_ultra_motion =
      preset == FrameGenerationPreset::kUltra;
  if (state_->motion_block_size != requested_block_size) {
    const HRESULT result = CreateMotionFieldResources(
        state_->d3d_device.Get(),
        static_cast<UINT>(state_->gpu_resource_width),
        static_cast<UINT>(state_->gpu_resource_height), requested_block_size,
        state_->motion_field_texture, state_->motion_field_view,
        state_->motion_field_uav);
    if (FAILED(result)) {
      state_->gpu_pipeline_error =
          "No se pudo crear el campo de movimiento para este perfil.";
      *error = state_->gpu_pipeline_error;
      return false;
    }
    state_->motion_block_size = requested_block_size;
    state_->gpu_motion_field_ready = false;
  }
  if (requested_ultra_motion &&
      (!state_->coarse_motion_field_view ||
       !state_->coarse_motion_field_uav)) {
    const HRESULT result = CreateMotionFieldResources(
        state_->d3d_device.Get(),
        static_cast<UINT>(state_->gpu_resource_width),
        static_cast<UINT>(state_->gpu_resource_height), 8,
        state_->coarse_motion_field_texture,
        state_->coarse_motion_field_view,
        state_->coarse_motion_field_uav);
    if (FAILED(result)) {
      state_->gpu_pipeline_error =
          "No se pudo crear el campo auxiliar para el perfil Ultra.";
      *error = state_->gpu_pipeline_error;
      return false;
    }
  }
  if (requested_ultra_motion &&
      (!state_->wide_motion_field_view || !state_->wide_motion_field_uav)) {
    const HRESULT result = CreateMotionFieldResources(
        state_->d3d_device.Get(),
        static_cast<UINT>(state_->gpu_resource_width),
        static_cast<UINT>(state_->gpu_resource_height), 16,
        state_->wide_motion_field_texture, state_->wide_motion_field_view,
        state_->wide_motion_field_uav);
    if (FAILED(result)) {
      state_->gpu_pipeline_error =
          "No se pudo crear el campo auxiliar grueso para el perfil Ultra.";
      *error = state_->gpu_pipeline_error;
      return false;
    }
  }
  state_->ultra_motion_enabled = requested_ultra_motion;
  if (!requested_ultra_motion) {
    state_->coarse_motion_field_texture.Reset();
    state_->coarse_motion_field_view.Reset();
    state_->coarse_motion_field_uav.Reset();
    state_->wide_motion_field_texture.Reset();
    state_->wide_motion_field_view.Reset();
    state_->wide_motion_field_uav.Reset();
  }

  state_->generation_thread_stop = false;
  state_->pending_generation_frames.clear();
  state_->next_generation_snapshot = 0;
  const HRESULT snapshot_result = CreateGenerationFrameSnapshots(
      state_->d3d_device.Get(), state_->gpu_frame_textures[0].Get(),
      state_->gpu_frame_textures[1].Get(),
      state_->motion_field_texture.Get(), state_->generation_snapshots);
  if (FAILED(snapshot_result)) {
    *error = "No se pudieron reservar snapshots GPU para la cola de generación.";
    state_->gpu_pipeline_error = *error;
    return false;
  }
  const auto state = state_;
  if (!CreateGenerationPreview(
      state->d3d_device.Get(), state->gpu_resource_width,
      state->gpu_resource_height, state->gpu_resource_format,
      requested_block_size,
      state->generation_preview, error, [state] {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->generation_preview.running = false;
        state->generation_thread_stop = true;
        state->generation_condition.notify_all();
      }, [state] {
        std::lock_guard<std::mutex> lock(state->mutex);
        ++state->generation_preview.window_size_version;
        state->generation_condition.notify_all();
      })) {
    for (auto& snapshot : state_->generation_snapshots) {
      snapshot.previous_frame.Reset();
      snapshot.current_frame.Reset();
      snapshot.motion_field.Reset();
    }
    return false;
  }
  try {
    state_->generation_thread =
        std::thread([this] { RunGenerationPreviewWorker(); });
  } catch (const std::system_error&) {
    *error = "No se pudo iniciar el hilo de presentación de generación.";
    ReleaseGenerationPreview(state_->generation_preview);
    for (auto& snapshot : state_->generation_snapshots) {
      snapshot.previous_frame.Reset();
      snapshot.current_frame.Reset();
      snapshot.motion_field.Reset();
    }
    return false;
  }
  return true;
}

void WindowCaptureSession::StopGenerationPreview() {
  StopGenerationPreviewWorker();
  std::lock_guard<std::mutex> lock(state_->mutex);
  ReleaseGenerationPreview(state_->generation_preview);
  state_->pending_generation_frames.clear();
  state_->next_generation_snapshot = 0;
  state_->ultra_motion_enabled = false;
  state_->coarse_motion_field_texture.Reset();
  state_->coarse_motion_field_view.Reset();
  state_->coarse_motion_field_uav.Reset();
  state_->wide_motion_field_texture.Reset();
  state_->wide_motion_field_view.Reset();
  state_->wide_motion_field_uav.Reset();
  for (auto& snapshot : state_->generation_snapshots) {
    snapshot.previous_frame.Reset();
    snapshot.current_frame.Reset();
    snapshot.motion_field.Reset();
  }
  state_->generation_thread_stop = false;
  if (state_->motion_block_size != 16 && state_->d3d_device &&
      state_->gpu_resource_width > 0 && state_->gpu_resource_height > 0) {
    const HRESULT result = CreateMotionFieldResources(
        state_->d3d_device.Get(),
        static_cast<UINT>(state_->gpu_resource_width),
        static_cast<UINT>(state_->gpu_resource_height), 16,
        state_->motion_field_texture, state_->motion_field_view,
        state_->motion_field_uav);
    if (FAILED(result)) {
      state_->gpu_pipeline_error =
          "No se pudo restaurar el campo de movimiento base.";
    } else {
      state_->motion_block_size = 16;
      state_->gpu_motion_field_ready = false;
    }
  }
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
  auto& preview = state_->generation_preview;
  while (!preview.pacing_samples.empty() &&
         now - preview.pacing_samples.front().sampled_at >
             kFramePacingWindow) {
    preview.pacing_samples.pop_front();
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
  std::vector<double> pacing_jitter_values;
  pacing_jitter_values.reserve(preview.pacing_samples.size());
  double pacing_jitter_sum = 0;
  size_t multi_refresh_intervals = 0;
  for (const auto& sample : preview.pacing_samples) {
    pacing_jitter_values.push_back(sample.absolute_jitter_ms);
    pacing_jitter_sum += sample.absolute_jitter_ms;
    multi_refresh_intervals += sample.refresh_delta > 1 ? 1u : 0u;
  }
  std::sort(pacing_jitter_values.begin(), pacing_jitter_values.end());
  const auto pacing_percentile = [&](double percentile) {
    if (pacing_jitter_values.empty()) {
      return 0.0;
    }
    const size_t rank = std::clamp(
        static_cast<size_t>(
            std::ceil(percentile * pacing_jitter_values.size())),
        size_t{1}, pacing_jitter_values.size());
    return pacing_jitter_values[rank - 1];
  };
  const size_t pacing_sample_count = pacing_jitter_values.size();
  const double pacing_average_ms =
      pacing_sample_count > 0
          ? pacing_jitter_sum / static_cast<double>(pacing_sample_count)
          : 0.0;
  const double multi_refresh_percent =
      pacing_sample_count > 0
          ? static_cast<double>(multi_refresh_intervals) * 100.0 /
                static_cast<double>(pacing_sample_count)
          : 0.0;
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
      state_->generation_preview.dropped_snapshots,
      state_->generation_preview.display_refresh_rate,
      state_->generation_preview.frames_per_second,
      static_cast<unsigned long long>(pacing_sample_count),
      pacing_average_ms,
      pacing_percentile(0.50),
      pacing_percentile(0.95),
      pacing_percentile(1.0),
      multi_refresh_percent,
      preview.cpu_ms,
      state_->generation_preview.error,
      state_->gpu_pipeline_error,
  };
}
