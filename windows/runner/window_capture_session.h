#ifndef RUNNER_WINDOW_CAPTURE_SESSION_H_
#define RUNNER_WINDOW_CAPTURE_SESSION_H_

#include <windows.h>

#include <cstdint>
#include <string>
#include <memory>

#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/base.h>

struct WindowCaptureMetrics {
  bool running;
  bool window_closed;
  unsigned long long frames_captured;
  double frames_per_second;
  int width;
  int height;
  unsigned long long gpu_frames_queued;
  unsigned long long gpu_comparisons;
  unsigned long long gpu_motion_estimates;
  bool gpu_frame_pair_ready;
  bool gpu_motion_field_ready;
  double gpu_copy_ms;
  double gpu_difference_ms;
  double gpu_motion_ms;
  unsigned long long gpu_timing_samples;
  std::string gpu_timing_error;
  double capture_cpu_ms;
  unsigned long long capture_cpu_samples;
  bool generation_preview_running;
  unsigned long long generated_frames;
  unsigned long long presented_frames;
  unsigned long long generation_dropped_snapshots;
  unsigned int generation_refresh_rate;
  double generation_frames_per_second;
  unsigned long long generation_pacing_samples;
  double generation_pacing_jitter_ms;
  double generation_pacing_p50_jitter_ms;
  double generation_pacing_p95_jitter_ms;
  double generation_pacing_max_jitter_ms;
  double generation_pacing_multi_refresh_percent;
  double generation_cpu_ms;
  std::string generation_error;
  std::string gpu_pipeline_error;
};

enum class FrameGenerationPreset {
  kPerformance,
  kBalanced,
  kUltra,
};

class WindowCaptureSession {
 public:
  explicit WindowCaptureSession(HWND window);
  ~WindowCaptureSession();

  WindowCaptureSession(const WindowCaptureSession&) = delete;
  WindowCaptureSession& operator=(const WindowCaptureSession&) = delete;

  void Stop();
  bool StartGenerationPreview(FrameGenerationPreset preset,
                              std::string* error);
  void StopGenerationPreview();
  WindowCaptureMetrics GetMetrics() const;

 private:
  struct State;

  void RunGenerationPreviewWorker();
  void StopGenerationPreviewWorker();

  std::shared_ptr<State> state_;
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item_{nullptr};
  winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool frame_pool_{
      nullptr};
  winrt::Windows::Graphics::Capture::GraphicsCaptureSession capture_session_{
      nullptr};
  winrt::event_token frame_arrived_token_{};
  winrt::event_token closed_token_{};
};

#endif  // RUNNER_WINDOW_CAPTURE_SESSION_H_
