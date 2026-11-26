#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

struct Pixel {
  std::uint8_t r;
  std::uint8_t g;
  std::uint8_t b;
  std::uint8_t a;
};

struct MotionSample {
  float x;
  float y;
  float confidence;
  float error;
};

void Check(HRESULT result, const char* operation) {
  if (FAILED(result)) {
    throw std::runtime_error(std::string(operation) + " failed with HRESULT " +
                             std::to_string(static_cast<unsigned long>(result)));
  }
}

std::string ReadMotionShader(const std::string& source_path) {
  std::ifstream source_file(source_path, std::ios::binary);
  if (!source_file) {
    throw std::runtime_error("Could not open " + source_path);
  }
  const std::string source(std::istreambuf_iterator<char>(source_file), {});
  const std::string marker =
      "constexpr char kMotionEstimationShader[] = R\"(";
  const auto shader_start = source.find(marker);
  if (shader_start == std::string::npos) {
    throw std::runtime_error("Could not locate the embedded motion shader.");
  }

  const auto body_start = shader_start + marker.size();
  const auto body_end = source.find(")\";", body_start);
  if (body_end == std::string::npos) {
    throw std::runtime_error("Could not locate the end of the motion shader.");
  }
  return source.substr(body_start, body_end - body_start);
}

std::vector<Pixel> MakePattern(unsigned int width, unsigned int height,
                               bool flat = false) {
  std::vector<Pixel> pixels(static_cast<size_t>(width) * height);
  std::mt19937 generator(1234567u);
  std::uniform_int_distribution<unsigned int> distribution(26, 230);
  for (unsigned int y = 0; y < height; ++y) {
    for (unsigned int x = 0; x < width; ++x) {
      const auto luminance =
          static_cast<std::uint8_t>(flat ? 128 : distribution(generator));
      pixels[static_cast<size_t>(y) * width + x] =
          {luminance, luminance, luminance, 255};
    }
  }
  return pixels;
}

std::vector<Pixel> Translate(const std::vector<Pixel>& previous,
                             unsigned int width, unsigned int height,
                             int dx, int dy) {
  std::vector<Pixel> current(static_cast<size_t>(width) * height);
  for (unsigned int y = 0; y < height; ++y) {
    for (unsigned int x = 0; x < width; ++x) {
      const int previous_x = static_cast<int>(x) - dx;
      const int previous_y = static_cast<int>(y) - dy;
      const bool in_bounds =
          previous_x >= 0 && previous_x < static_cast<int>(width) &&
          previous_y >= 0 && previous_y < static_cast<int>(height);
      current[static_cast<size_t>(y) * width + x] =
          in_bounds
              ? previous[static_cast<size_t>(previous_y) * width + previous_x]
              : Pixel{242, 242, 242, 255};
    }
  }
  return current;
}

float BlockSad(const std::vector<Pixel>& previous,
               const std::vector<Pixel>& current, unsigned int width,
               unsigned int height, unsigned int block_x,
               unsigned int block_y, int dx, int dy) {
  float sad = 0.0f;
  unsigned int sample_count = 0;
  for (int y = 4; y < 16; y += 8) {
    for (int x = 4; x < 16; x += 8) {
      const int current_x = static_cast<int>(block_x * 16) + x;
      const int current_y = static_cast<int>(block_y * 16) + y;
      if (current_x >= static_cast<int>(width) ||
          current_y >= static_cast<int>(height)) {
        continue;
      }

      const int previous_x =
          std::clamp(current_x - dx, 0, static_cast<int>(width) - 1);
      const int previous_y =
          std::clamp(current_y - dy, 0, static_cast<int>(height) - 1);
      const auto& current_pixel =
          current[static_cast<size_t>(current_y) * width + current_x];
      const auto& previous_pixel =
          previous[static_cast<size_t>(previous_y) * width + previous_x];
      const float current_luma =
          (current_pixel.r * 0.299f + current_pixel.g * 0.587f +
           current_pixel.b * 0.114f) /
          255.0f;
      const float previous_luma =
          (previous_pixel.r * 0.299f + previous_pixel.g * 0.587f +
           previous_pixel.b * 0.114f) /
          255.0f;
      sad += std::abs(current_luma - previous_luma);
      ++sample_count;
    }
  }
  return sample_count == 0 ? 1.0f : sad / sample_count;
}

ComPtr<ID3D11Texture2D> CreateFrameTexture(
    ID3D11Device* device, unsigned int width, unsigned int height,
    const std::vector<Pixel>& pixels) {
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;

  D3D11_SUBRESOURCE_DATA initial_data{};
  initial_data.pSysMem = pixels.data();
  initial_data.SysMemPitch = width * sizeof(Pixel);

  ComPtr<ID3D11Texture2D> texture;
  Check(device->CreateTexture2D(&description, &initial_data, &texture),
        "Create frame texture");
  return texture;
}

std::vector<MotionSample> RunEstimator(
    ID3D11Device* device, ID3D11DeviceContext* context,
    ID3D11ComputeShader* shader, unsigned int width, unsigned int height,
    const std::vector<Pixel>& previous, const std::vector<Pixel>& current,
    double* dispatch_time_ms = nullptr) {
  const unsigned int field_width = (width + 15) / 16;
  const unsigned int field_height = (height + 15) / 16;
  auto previous_texture =
      CreateFrameTexture(device, width, height, previous);
  auto current_texture = CreateFrameTexture(device, width, height, current);

  ComPtr<ID3D11ShaderResourceView> previous_view;
  ComPtr<ID3D11ShaderResourceView> current_view;
  Check(device->CreateShaderResourceView(previous_texture.Get(), nullptr,
                                         &previous_view),
        "Create previous-frame view");
  Check(device->CreateShaderResourceView(current_texture.Get(), nullptr,
                                         &current_view),
        "Create current-frame view");

  D3D11_TEXTURE2D_DESC field_description{};
  field_description.Width = field_width;
  field_description.Height = field_height;
  field_description.MipLevels = 1;
  field_description.ArraySize = 1;
  field_description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  field_description.SampleDesc.Count = 1;
  field_description.Usage = D3D11_USAGE_DEFAULT;
  field_description.BindFlags = D3D11_BIND_UNORDERED_ACCESS;

  ComPtr<ID3D11Texture2D> field_texture;
  Check(device->CreateTexture2D(&field_description, nullptr, &field_texture),
        "Create motion field");
  ComPtr<ID3D11UnorderedAccessView> field_view;
  Check(device->CreateUnorderedAccessView(field_texture.Get(), nullptr,
                                          &field_view),
        "Create motion field view");

  ComPtr<ID3D11Query> start_timestamp;
  ComPtr<ID3D11Query> end_timestamp;
  ComPtr<ID3D11Query> timestamp_disjoint;
  if (dispatch_time_ms != nullptr) {
    D3D11_QUERY_DESC timestamp_description{};
    timestamp_description.Query = D3D11_QUERY_TIMESTAMP;
    Check(device->CreateQuery(&timestamp_description, &start_timestamp),
          "Create start timestamp query");
    Check(device->CreateQuery(&timestamp_description, &end_timestamp),
          "Create end timestamp query");
    timestamp_description.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    Check(device->CreateQuery(&timestamp_description, &timestamp_disjoint),
          "Create timestamp disjoint query");
  }

  ID3D11ShaderResourceView* input_views[] = {previous_view.Get(),
                                              current_view.Get()};
  ID3D11UnorderedAccessView* output_views[] = {field_view.Get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetShaderResources(0, 2, input_views);
  context->CSSetUnorderedAccessViews(0, 1, output_views, nullptr);
  if (dispatch_time_ms != nullptr) {
    context->Begin(timestamp_disjoint.Get());
    context->End(start_timestamp.Get());
  }
  context->Dispatch((field_width + 7) / 8, (field_height + 7) / 8, 1);
  if (dispatch_time_ms != nullptr) {
    context->End(end_timestamp.Get());
    context->End(timestamp_disjoint.Get());
  }

  ID3D11ShaderResourceView* null_input_views[] = {nullptr, nullptr};
  ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
  context->CSSetShaderResources(0, 2, null_input_views);
  context->CSSetUnorderedAccessViews(0, 1, null_output_views, nullptr);
  context->CSSetShader(nullptr, nullptr, 0);

  D3D11_TEXTURE2D_DESC staging_description = field_description;
  staging_description.Usage = D3D11_USAGE_STAGING;
  staging_description.BindFlags = 0;
  staging_description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging_texture;
  Check(device->CreateTexture2D(&staging_description, nullptr, &staging_texture),
        "Create staging texture");
  context->CopyResource(staging_texture.Get(), field_texture.Get());

  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(context->Map(staging_texture.Get(), 0, D3D11_MAP_READ, 0, &mapped),
        "Read motion field");
  std::vector<MotionSample> result(
      static_cast<size_t>(field_width) * field_height);
  const auto* mapped_bytes = static_cast<const std::uint8_t*>(mapped.pData);
  for (unsigned int y = 0; y < field_height; ++y) {
    const auto* row = reinterpret_cast<const MotionSample*>(
        mapped_bytes + static_cast<size_t>(y) * mapped.RowPitch);
    for (unsigned int x = 0; x < field_width; ++x) {
      result[static_cast<size_t>(y) * field_width + x] = row[x];
    }
  }
  context->Unmap(staging_texture.Get(), 0);

  if (dispatch_time_ms != nullptr) {
    UINT64 start_time = 0;
    UINT64 end_time = 0;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data{};
    const auto read_query = [context](ID3D11Query* query, void* data,
                                      UINT data_size, const char* operation) {
      HRESULT result;
      do {
        result = context->GetData(query, data, data_size, 0);
        if (result == S_FALSE) {
          Sleep(1);
        }
      } while (result == S_FALSE);
      Check(result, operation);
    };
    read_query(start_timestamp.Get(), &start_time, sizeof(start_time),
               "Read start timestamp");
    read_query(end_timestamp.Get(), &end_time, sizeof(end_time),
               "Read end timestamp");
    read_query(timestamp_disjoint.Get(), &disjoint_data,
               sizeof(disjoint_data), "Read timestamp frequency");
    if (disjoint_data.Disjoint || disjoint_data.Frequency == 0) {
      throw std::runtime_error("GPU timestamps are unavailable for this run.");
    }
    *dispatch_time_ms =
        static_cast<double>(end_time - start_time) * 1000.0 /
        static_cast<double>(disjoint_data.Frequency);
  }
  return result;
}

const MotionSample& At(const std::vector<MotionSample>& field,
                       unsigned int field_width, unsigned int x,
                       unsigned int y) {
  return field[static_cast<size_t>(y) * field_width + x];
}

void CheckMotion(const std::vector<MotionSample>& field,
                 unsigned int field_width, unsigned int x, unsigned int y,
                 int expected_x, int expected_y) {
  const auto& sample = At(field, field_width, x, y);
  if (std::abs(sample.x - expected_x) > 0.01f ||
      std::abs(sample.y - expected_y) > 0.01f) {
    throw std::runtime_error(
        "Unexpected motion at cell (" + std::to_string(x) + ", " +
        std::to_string(y) + "): got (" + std::to_string(sample.x) + ", " +
        std::to_string(sample.y) + ") with confidence " +
        std::to_string(sample.confidence) + " and error " +
        std::to_string(sample.error) + ", expected (" +
        std::to_string(expected_x) + ", " + std::to_string(expected_y) + ").");
  }
}

void CheckFieldValues(const std::vector<MotionSample>& field) {
  for (const auto& sample : field) {
    if (!std::isfinite(sample.x) || !std::isfinite(sample.y) ||
        !std::isfinite(sample.confidence) || !std::isfinite(sample.error) ||
        std::abs(sample.x) > 8 || std::abs(sample.y) > 8 ||
        sample.confidence < 0 || sample.confidence > 1 || sample.error < 0 ||
        sample.error > 1) {
      throw std::runtime_error("Motion field contains an invalid sample.");
    }
  }
}

void RunCase(ID3D11Device* device, ID3D11DeviceContext* context,
             ID3D11ComputeShader* shader, unsigned int width,
             unsigned int height, int dx, int dy, bool flat = false) {
  const auto previous = MakePattern(width, height, flat);
  const auto current = Translate(previous, width, height, dx, dy);
  if (BlockSad(previous, current, width, height, 2, 1, dx, dy) > 1.0e-5f) {
    throw std::runtime_error("Synthetic frames do not match the requested shift.");
  }
  const auto field =
      RunEstimator(device, context, shader, width, height, previous, current);
  const unsigned int field_width = (width + 15) / 16;
  const unsigned int field_height = (height + 15) / 16;
  if (field.size() != static_cast<size_t>(field_width) * field_height) {
    throw std::runtime_error("Motion field dimensions are incorrect.");
  }
  CheckFieldValues(field);
  CheckMotion(field, field_width, 2, 1, dx, dy);
  if (flat) {
    const auto& sample = At(field, field_width, 2, 1);
    if (sample.confidence > 1.0e-5f) {
      throw std::runtime_error(
          "A textureless block must report ambiguous motion.");
    }
  }
}

void RunBenchmarkCase(ID3D11Device* device, ID3D11DeviceContext* context,
                      ID3D11ComputeShader* shader, unsigned int width,
                      unsigned int height) {
  const auto pixels = MakePattern(width, height, true);
  std::vector<double> timings;
  for (int iteration = 0; iteration < 3; ++iteration) {
    double dispatch_time_ms = 0.0;
    const auto field = RunEstimator(device, context, shader, width, height,
                                    pixels, pixels, &dispatch_time_ms);
    CheckFieldValues(field);
    timings.push_back(dispatch_time_ms);
  }
  std::sort(timings.begin(), timings.end());
  std::cout << "Motion shader " << width << "x" << height
            << " median dispatch: " << timings[1] << " ms\n";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3 ||
      (argc == 3 && std::string(argv[2]) != "--benchmark")) {
    std::cerr << "Usage: motion_estimation_test "
                 "<path-to-window_capture_session.cpp> [--benchmark]\n";
    return 2;
  }

  try {
    const auto shader_source = ReadMotionShader(argv[1]);
    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> diagnostics;
    const HRESULT compile_result = D3DCompile(
        shader_source.data(), shader_source.size(), "motion_estimation.hlsl",
        nullptr, nullptr, "main", "cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &bytecode, &diagnostics);
    if (FAILED(compile_result)) {
      const std::string details =
          diagnostics
              ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                            diagnostics->GetBufferSize())
              : "No compiler diagnostics were returned.";
      throw std::runtime_error("Shader compilation failed: " + details);
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                            D3D11_SDK_VERSION, &device, nullptr, &context),
          "Create hardware D3D11 device");
    ComPtr<IDXGIDevice> dxgi_device;
    Check(device.As(&dxgi_device), "Query DXGI device");
    ComPtr<IDXGIAdapter> adapter;
    Check(dxgi_device->GetAdapter(&adapter), "Get GPU adapter");
    DXGI_ADAPTER_DESC adapter_description{};
    Check(adapter->GetDesc(&adapter_description), "Get GPU name");
    std::wcout << L"GPU: " << adapter_description.Description << L'\n';

    ComPtr<ID3D11ComputeShader> shader;
    Check(device->CreateComputeShader(bytecode->GetBufferPointer(),
                                      bytecode->GetBufferSize(), nullptr,
                                      &shader),
          "Create motion shader");

    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, 0, 0);
    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, 4, -2);
    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, -6, 6);
    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, 7, -7);
    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, 8, -8);
    RunCase(device.Get(), context.Get(), shader.Get(), 65, 49, 0, 0, true);
    RunCase(device.Get(), context.Get(), shader.Get(), 64, 48, 4, -2);

    std::cout << "Motion shader passed seven hardware-GPU cases.\n";
    if (argc == 3) {
      RunBenchmarkCase(device.Get(), context.Get(), shader.Get(), 1280, 720);
      RunBenchmarkCase(device.Get(), context.Get(), shader.Get(), 1920, 1080);
      RunBenchmarkCase(device.Get(), context.Get(), shader.Get(), 3840, 2160);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
