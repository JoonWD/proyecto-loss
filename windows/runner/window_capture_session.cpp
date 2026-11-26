#include "window_capture_session.h"

#include <d3d11.h>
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

#include <chrono>
#include <deque>
#include <mutex>

namespace {

namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
namespace direct3d = winrt::Windows::Graphics::DirectX::Direct3D11;

constexpr auto kFrameRateWindow = std::chrono::milliseconds(500);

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

direct3d::IDirect3DDevice CreateCaptureDevice(HMONITOR monitor) {
  auto adapter = FindAdapterForMonitor(monitor);

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  winrt::check_hresult(D3D11CreateDevice(
      adapter.Get(), adapter.Get() != nullptr ? D3D_DRIVER_TYPE_UNKNOWN
                                              : D3D_DRIVER_TYPE_HARDWARE,
      nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
      D3D11_SDK_VERSION, &d3d_device, nullptr, &context));

  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  winrt::check_hresult(d3d_device.As(&dxgi_device));

  winrt::com_ptr<::IInspectable> inspectable;
  winrt::check_hresult(
      CreateDirect3D11DeviceFromDXGIDevice(dxgi_device.Get(),
                                           inspectable.put()));
  return inspectable.as<direct3d::IDirect3DDevice>();
}

}  // namespace

struct WindowCaptureSession::State {
  struct FrameSample {
    winrt::Windows::Foundation::TimeSpan compositor_time;
    std::chrono::steady_clock::time_point received_at;
  };

  mutable std::mutex mutex;
  bool running = false;
  bool window_closed = false;
  unsigned long long frames_captured = 0;
  int width = 0;
  int height = 0;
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
  auto device = CreateCaptureDevice(monitor);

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
        while (auto frame = sender.TryGetNextFrame()) {
          const auto content_size = frame.ContentSize();
          const auto received_at = std::chrono::steady_clock::now();
          const auto compositor_time = frame.SystemRelativeTime();
          bool size_changed = false;
          {
            std::lock_guard<std::mutex> lock(state->mutex);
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
        }
      });

  closed_token_ = item_.Closed([state](const auto&, const auto&) {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->running = false;
    state->window_closed = true;
  });

  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->width = size.Width;
    state_->height = size.Height;
    state_->running = true;
  }

  capture_session_.StartCapture();
}

WindowCaptureSession::~WindowCaptureSession() { Stop(); }

void WindowCaptureSession::Stop() {
  if (!capture_session_) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->running = false;
  }

  frame_pool_.FrameArrived(frame_arrived_token_);
  item_.Closed(closed_token_);
  capture_session_.Close();
  frame_pool_.Close();

  capture_session_ = nullptr;
  frame_pool_ = nullptr;
  item_ = nullptr;
}

WindowCaptureMetrics WindowCaptureSession::GetMetrics() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto now = std::chrono::steady_clock::now();
  while (!state_->recent_frames.empty() &&
         now - state_->recent_frames.front().received_at >
             kFrameRateWindow) {
    state_->recent_frames.pop_front();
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
  };
}
