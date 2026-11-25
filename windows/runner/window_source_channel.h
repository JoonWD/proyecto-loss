#ifndef RUNNER_WINDOW_SOURCE_CHANNEL_H_
#define RUNNER_WINDOW_SOURCE_CHANNEL_H_

#include <flutter/binary_messenger.h>
#include <flutter/method_channel.h>
#include <flutter/standard_method_codec.h>

#include <memory>

class WindowCaptureSession;

class WindowSourceChannel {
 public:
  explicit WindowSourceChannel(flutter::BinaryMessenger* messenger);
  ~WindowSourceChannel();

 private:
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;
  std::unique_ptr<WindowCaptureSession> capture_session_;
};

#endif  // RUNNER_WINDOW_SOURCE_CHANNEL_H_
