#include "window_source_channel.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "window_capture_session.h"

namespace {

struct WindowSourceInfo {
  HWND window;
  std::wstring title;
  std::wstring process;
  std::wstring monitor;
  int width;
  int height;
  int refresh_rate;
};

std::string ToUtf8(const std::wstring& value) {
  if (value.empty()) {
    return {};
  }

  const int length = WideCharToMultiByte(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
      nullptr, nullptr);
  if (length <= 0) {
    return {};
  }

  std::string result(length, '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(),
                      static_cast<int>(value.size()), result.data(), length,
                      nullptr, nullptr);
  return result;
}

std::wstring GetProcessName(DWORD process_id) {
  HANDLE process =
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
  if (process == nullptr) {
    return {};
  }

  std::wstring path(32768, L'\0');
  DWORD length = static_cast<DWORD>(path.size());
  const BOOL succeeded =
      QueryFullProcessImageNameW(process, 0, path.data(), &length);
  CloseHandle(process);
  if (!succeeded) {
    return {};
  }

  path.resize(length);
  const size_t separator = path.find_last_of(L"\\/");
  return separator == std::wstring::npos ? path : path.substr(separator + 1);
}

WindowSourceInfo GetWindowSourceInfo(HWND window, std::wstring title) {
  WindowSourceInfo source{window, std::move(title), L"", L"", 0, 0, 0};

  DWORD process_id = 0;
  GetWindowThreadProcessId(window, &process_id);
  source.process = GetProcessName(process_id);

  HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  MONITORINFOEXW monitor_info{};
  monitor_info.cbSize = sizeof(monitor_info);
  if (!GetMonitorInfoW(monitor, &monitor_info)) {
    return source;
  }

  source.monitor = monitor_info.szDevice;

  DEVMODEW display_mode{};
  display_mode.dmSize = sizeof(display_mode);
  if (EnumDisplaySettingsExW(monitor_info.szDevice, ENUM_CURRENT_SETTINGS,
                             &display_mode, 0)) {
    source.width = static_cast<int>(display_mode.dmPelsWidth);
    source.height = static_cast<int>(display_mode.dmPelsHeight);
    if (display_mode.dmDisplayFrequency > 1) {
      source.refresh_rate = static_cast<int>(display_mode.dmDisplayFrequency);
    }
  }

  return source;
}

BOOL CALLBACK EnumerateWindow(HWND window, LPARAM parameter) {
  auto* windows = reinterpret_cast<std::vector<WindowSourceInfo>*>(parameter);
  if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr) {
    return TRUE;
  }

  const LONG_PTR extended_style = GetWindowLongPtrW(window, GWL_EXSTYLE);
  if ((extended_style & WS_EX_TOOLWINDOW) != 0) {
    return TRUE;
  }

  DWORD process_id = 0;
  GetWindowThreadProcessId(window, &process_id);
  if (process_id == GetCurrentProcessId()) {
    return TRUE;
  }

  const int title_length = GetWindowTextLengthW(window);
  if (title_length <= 0) {
    return TRUE;
  }

  std::wstring title(static_cast<size_t>(title_length) + 1, L'\0');
  const int copied = GetWindowTextW(window, title.data(), title_length + 1);
  if (copied <= 0) {
    return TRUE;
  }
  title.resize(static_cast<size_t>(copied));

  windows->push_back(GetWindowSourceInfo(window, std::move(title)));
  return TRUE;
}

flutter::EncodableMap ToEncodableMap(const WindowSourceInfo& source) {
  flutter::EncodableMap result;
  result[flutter::EncodableValue("id")] =
      flutter::EncodableValue(static_cast<int64_t>(
          reinterpret_cast<intptr_t>(source.window)));
  result[flutter::EncodableValue("title")] =
      flutter::EncodableValue(ToUtf8(source.title));
  result[flutter::EncodableValue("process")] =
      flutter::EncodableValue(ToUtf8(source.process));
  result[flutter::EncodableValue("monitor")] =
      flutter::EncodableValue(ToUtf8(source.monitor));
  result[flutter::EncodableValue("width")] =
      flutter::EncodableValue(source.width);
  result[flutter::EncodableValue("height")] =
      flutter::EncodableValue(source.height);
  result[flutter::EncodableValue("refreshRate")] =
      flutter::EncodableValue(source.refresh_rate);
  return result;
}

flutter::EncodableMap ToEncodableMap(const WindowCaptureMetrics& metrics) {
  flutter::EncodableMap result;
  result[flutter::EncodableValue("running")] =
      flutter::EncodableValue(metrics.running);
  result[flutter::EncodableValue("windowClosed")] =
      flutter::EncodableValue(metrics.window_closed);
  result[flutter::EncodableValue("framesCaptured")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.frames_captured));
  result[flutter::EncodableValue("framesPerSecond")] =
      flutter::EncodableValue(metrics.frames_per_second);
  result[flutter::EncodableValue("width")] =
      flutter::EncodableValue(metrics.width);
  result[flutter::EncodableValue("height")] =
      flutter::EncodableValue(metrics.height);
  result[flutter::EncodableValue("gpuFramesQueued")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.gpu_frames_queued));
  result[flutter::EncodableValue("gpuComparisons")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.gpu_comparisons));
  result[flutter::EncodableValue("gpuMotionEstimates")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.gpu_motion_estimates));
  result[flutter::EncodableValue("gpuFramePairReady")] =
      flutter::EncodableValue(metrics.gpu_frame_pair_ready);
  result[flutter::EncodableValue("gpuMotionFieldReady")] =
      flutter::EncodableValue(metrics.gpu_motion_field_ready);
  result[flutter::EncodableValue("gpuCopyMs")] =
      flutter::EncodableValue(metrics.gpu_copy_ms);
  result[flutter::EncodableValue("gpuDifferenceMs")] =
      flutter::EncodableValue(metrics.gpu_difference_ms);
  result[flutter::EncodableValue("gpuMotionMs")] =
      flutter::EncodableValue(metrics.gpu_motion_ms);
  result[flutter::EncodableValue("gpuTimingSamples")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.gpu_timing_samples));
  result[flutter::EncodableValue("gpuTimingError")] =
      metrics.gpu_timing_error.empty()
          ? flutter::EncodableValue()
          : flutter::EncodableValue(metrics.gpu_timing_error);
  result[flutter::EncodableValue("captureCpuMs")] =
      flutter::EncodableValue(metrics.capture_cpu_ms);
  result[flutter::EncodableValue("captureCpuSamples")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.capture_cpu_samples));
  result[flutter::EncodableValue("generationPreviewRunning")] =
      flutter::EncodableValue(metrics.generation_preview_running);
  result[flutter::EncodableValue("generatedFrames")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.generated_frames));
  result[flutter::EncodableValue("presentedFrames")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.presented_frames));
  result[flutter::EncodableValue("generationDroppedSnapshots")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.generation_dropped_snapshots));
  result[flutter::EncodableValue("generationRefreshRateHz")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.generation_refresh_rate));
  result[flutter::EncodableValue("generationFramesPerSecond")] =
      flutter::EncodableValue(metrics.generation_frames_per_second);
  result[flutter::EncodableValue("generationPacingSamples")] =
      flutter::EncodableValue(
          static_cast<int64_t>(metrics.generation_pacing_samples));
  result[flutter::EncodableValue("generationPacingJitterMs")] =
      flutter::EncodableValue(metrics.generation_pacing_jitter_ms);
  result[flutter::EncodableValue("generationPacingP50JitterMs")] =
      flutter::EncodableValue(metrics.generation_pacing_p50_jitter_ms);
  result[flutter::EncodableValue("generationPacingP95JitterMs")] =
      flutter::EncodableValue(metrics.generation_pacing_p95_jitter_ms);
  result[flutter::EncodableValue("generationPacingMaxJitterMs")] =
      flutter::EncodableValue(metrics.generation_pacing_max_jitter_ms);
  result[flutter::EncodableValue("generationPacingMultiRefreshPercent")] =
      flutter::EncodableValue(
          metrics.generation_pacing_multi_refresh_percent);
  result[flutter::EncodableValue("generationCpuMs")] =
      flutter::EncodableValue(metrics.generation_cpu_ms);
  result[flutter::EncodableValue("generationError")] =
      metrics.generation_error.empty()
          ? flutter::EncodableValue()
          : flutter::EncodableValue(metrics.generation_error);
  result[flutter::EncodableValue("gpuPipelineError")] =
      metrics.gpu_pipeline_error.empty()
          ? flutter::EncodableValue()
          : flutter::EncodableValue(metrics.gpu_pipeline_error);
  return result;
}

bool GetWindowId(const flutter::EncodableValue* arguments, int64_t* id) {
  if (arguments == nullptr) {
    return false;
  }

  const auto* map = std::get_if<flutter::EncodableMap>(arguments);
  if (map == nullptr) {
    return false;
  }

  const auto it = map->find(flutter::EncodableValue("id"));
  if (it == map->end()) {
    return false;
  }

  if (const auto* value = std::get_if<int64_t>(&it->second)) {
    *id = *value;
    return true;
  }

  if (const auto* value = std::get_if<int32_t>(&it->second)) {
    *id = *value;
    return true;
  }

  return false;
}

bool GetFrameGenerationPreset(const flutter::EncodableValue* arguments,
                             FrameGenerationPreset* preset) {
  const auto* map = arguments == nullptr
                        ? nullptr
                        : std::get_if<flutter::EncodableMap>(arguments);
  if (map == nullptr) {
    return false;
  }

  const auto it = map->find(flutter::EncodableValue("preset"));
  if (it == map->end()) {
    return false;
  }
  const auto* value = std::get_if<std::string>(&it->second);
  if (value == nullptr) {
    return false;
  }

  if (*value == "performance") {
    *preset = FrameGenerationPreset::kPerformance;
    return true;
  }
  if (*value == "balanced") {
    *preset = FrameGenerationPreset::kBalanced;
    return true;
  }
  if (*value == "ultra") {
    *preset = FrameGenerationPreset::kUltra;
    return true;
  }
  return false;
}

}  // namespace

WindowSourceChannel::WindowSourceChannel(
    flutter::BinaryMessenger* messenger) {
  channel_ =
      std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
          messenger, "fpsvideo/window_sources",
          &flutter::StandardMethodCodec::GetInstance());
  channel_->SetMethodCallHandler(
      [this](const auto& call, auto result) {
        const auto& method = call.method_name();
        if (method == "listWindows") {
          std::vector<WindowSourceInfo> windows;
          EnumWindows(EnumerateWindow, reinterpret_cast<LPARAM>(&windows));

          std::sort(windows.begin(), windows.end(),
                    [](const auto& left, const auto& right) {
                      return _wcsicmp(left.title.c_str(), right.title.c_str()) <
                             0;
                    });

          flutter::EncodableList response;
          response.reserve(windows.size());
          for (const auto& window : windows) {
            response.emplace_back(ToEncodableMap(window));
          }

          result->Success(flutter::EncodableValue(std::move(response)));
          return;
        }

        if (method == "startCapture") {
          int64_t window_id = 0;
          if (!GetWindowId(call.arguments(), &window_id)) {
            result->Error("invalid_arguments",
                          "No se recibió el identificador de la ventana.");
            return;
          }

          try {
            capture_session_.reset();
            const auto window = reinterpret_cast<HWND>(
                static_cast<intptr_t>(window_id));
            capture_session_ = std::make_unique<WindowCaptureSession>(window);
            result->Success(flutter::EncodableValue(
                ToEncodableMap(capture_session_->GetMetrics())));
          } catch (const winrt::hresult_error& error) {
            result->Error("capture_failed",
                          ToUtf8(error.message().c_str()));
          } catch (const std::exception& error) {
            result->Error("capture_failed", error.what());
          }
          return;
        }

        if (method == "getCaptureStatus") {
          if (!capture_session_) {
            result->Error("capture_not_started",
                          "No hay una captura activa.");
            return;
          }

          const auto metrics = capture_session_->GetMetrics();
          result->Success(flutter::EncodableValue(ToEncodableMap(metrics)));
          if (metrics.window_closed) {
            capture_session_.reset();
          }
          return;
        }

        if (method == "startGenerationPreview") {
          if (!capture_session_) {
            result->Error("capture_not_started",
                          "Inicia una captura antes de generar frames.");
            return;
          }

          FrameGenerationPreset preset;
          if (!GetFrameGenerationPreset(call.arguments(), &preset)) {
            result->Error("invalid_generation_preset",
                          "Selecciona un perfil de generación válido.");
            return;
          }

          std::string error;
          if (!capture_session_->StartGenerationPreview(preset, &error)) {
            result->Error("generation_preview_failed", error);
            return;
          }

          result->Success(flutter::EncodableValue(
              ToEncodableMap(capture_session_->GetMetrics())));
          return;
        }

        if (method == "stopGenerationPreview") {
          if (capture_session_) {
            capture_session_->StopGenerationPreview();
            result->Success(flutter::EncodableValue(
                ToEncodableMap(capture_session_->GetMetrics())));
          } else {
            result->Error("capture_not_started",
                          "No hay una captura activa.");
          }
          return;
        }

        if (method == "stopCapture") {
          capture_session_.reset();
          result->Success(flutter::EncodableValue(true));
          return;
        }

        result->NotImplemented();
      });
}

WindowSourceChannel::~WindowSourceChannel() {
  capture_session_.reset();
  channel_->SetMethodCallHandler(nullptr);
}
