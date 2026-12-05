#include <d3d11.h>
#include <d3dcompiler.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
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

struct MotionEstimationParameters {
  UINT block_size;
  UINT search_radius;
  UINT coarse_block_size;
  UINT padding;
};

void Check(HRESULT result, const char* operation) {
  if (FAILED(result)) {
    throw std::runtime_error(std::string(operation) + " failed with HRESULT " +
                             std::to_string(static_cast<unsigned long>(result)));
  }
}

std::string ReadEmbeddedShader(const std::string& source_path,
                               const std::string& shader_name) {
  std::ifstream source_file(source_path, std::ios::binary);
  if (!source_file) {
    throw std::runtime_error("Could not open " + source_path);
  }
  const std::string source(std::istreambuf_iterator<char>(source_file), {});
  const std::string marker =
      "constexpr char " + shader_name + "[] = R\"(";
  const auto shader_start = source.find(marker);
  if (shader_start == std::string::npos) {
    throw std::runtime_error("Could not locate " + shader_name + ".");
  }

  const auto body_start = shader_start + marker.size();
  const auto body_end = source.find(")\";", body_start);
  if (body_end == std::string::npos) {
    throw std::runtime_error("Could not locate the end of " + shader_name + ".");
  }
  return source.substr(body_start, body_end - body_start);
}

ComPtr<ID3DBlob> CompileShaderBytecode(const std::string& source,
                                       const char* source_name,
                                       const char* entry_point,
                                       const char* target_profile) {
  ComPtr<ID3DBlob> bytecode;
  ComPtr<ID3DBlob> diagnostics;
  const HRESULT compile_result = D3DCompile(
      source.data(), source.size(), source_name, nullptr, nullptr, entry_point,
      target_profile,
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
      &bytecode, &diagnostics);
  if (FAILED(compile_result)) {
    const std::string details =
        diagnostics
            ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                          diagnostics->GetBufferSize())
            : "No compiler diagnostics were returned.";
    throw std::runtime_error(std::string("Shader compilation failed: ") +
                             details);
  }
  return bytecode;
}

ComPtr<ID3D11ComputeShader> CompileShader(ID3D11Device* device,
                                          const std::string& source,
                                          const char* source_name) {
  const auto bytecode =
      CompileShaderBytecode(source, source_name, "main", "cs_5_0");
  ComPtr<ID3D11ComputeShader> shader;
  Check(device->CreateComputeShader(bytecode->GetBufferPointer(),
                                    bytecode->GetBufferSize(), nullptr,
                                    &shader),
        "Create compute shader");
  return shader;
}

std::vector<Pixel> MakePattern(unsigned int width, unsigned int height,
                               bool flat = false,
                               std::uint32_t seed = 1234567u) {
  std::vector<Pixel> pixels(static_cast<size_t>(width) * height);
  std::mt19937 generator(seed);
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

std::vector<Pixel> MakeOcclusionFrame(unsigned int width, unsigned int height,
                                      int object_offset) {
  auto pixels = MakePattern(width, height);
  const int left = static_cast<int>(width / 3) + object_offset;
  const int right = left + static_cast<int>(width / 4);
  const unsigned int top = height / 3;
  const unsigned int bottom = height * 2 / 3;
  for (unsigned int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      pixels[static_cast<size_t>(y) * width + static_cast<size_t>(x)] =
          {240, 32, 32, 255};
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
               unsigned int block_y, int dx, int dy,
               unsigned int block_size) {
  float sad = 0.0f;
  unsigned int sample_count = 0;
  const int sample_near = static_cast<int>(block_size / 4);
  const int sample_far = static_cast<int>(block_size * 3 / 4);
  for (const int y : {sample_near, sample_far}) {
    for (const int x : {sample_near, sample_far}) {
      const int current_x = static_cast<int>(block_x * block_size) + x;
      const int current_y = static_cast<int>(block_y * block_size) + y;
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
    unsigned int block_size, unsigned int search_radius = 8,
    const std::vector<MotionSample>* coarse_field = nullptr,
    unsigned int coarse_block_size = 0) {
  const unsigned int field_width = (width + block_size - 1) / block_size;
  const unsigned int field_height = (height + block_size - 1) / block_size;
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

  ComPtr<ID3D11Texture2D> coarse_texture;
  ComPtr<ID3D11ShaderResourceView> coarse_view;
  if (coarse_field != nullptr) {
    const unsigned int coarse_width =
        (width + coarse_block_size - 1) / coarse_block_size;
    const unsigned int coarse_height =
        (height + coarse_block_size - 1) / coarse_block_size;
    D3D11_TEXTURE2D_DESC coarse_description{};
    coarse_description.Width = coarse_width;
    coarse_description.Height = coarse_height;
    coarse_description.MipLevels = 1;
    coarse_description.ArraySize = 1;
    coarse_description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    coarse_description.SampleDesc.Count = 1;
    coarse_description.Usage = D3D11_USAGE_DEFAULT;
    coarse_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA coarse_data{};
    coarse_data.pSysMem = coarse_field->data();
    coarse_data.SysMemPitch = coarse_width * sizeof(MotionSample);
    Check(device->CreateTexture2D(&coarse_description, &coarse_data,
                                  &coarse_texture),
          "Create coarse motion field");
    Check(device->CreateShaderResourceView(coarse_texture.Get(), nullptr,
                                           &coarse_view),
          "Create coarse motion field view");
  }

  const MotionEstimationParameters parameters{
      block_size, search_radius, coarse_block_size, 0};
  D3D11_BUFFER_DESC parameters_description{};
  parameters_description.ByteWidth = sizeof(parameters);
  parameters_description.Usage = D3D11_USAGE_DEFAULT;
  parameters_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SUBRESOURCE_DATA parameters_data{};
  parameters_data.pSysMem = &parameters;
  ComPtr<ID3D11Buffer> parameters_buffer;
  Check(device->CreateBuffer(&parameters_description, &parameters_data,
                             &parameters_buffer),
        "Create motion parameters");

  ID3D11ShaderResourceView* input_views[] = {previous_view.Get(),
                                              current_view.Get(),
                                              coarse_view.Get()};
  ID3D11UnorderedAccessView* output_views[] = {field_view.Get()};
  ID3D11Buffer* parameter_buffers[] = {parameters_buffer.Get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetConstantBuffers(0, 1, parameter_buffers);
  context->CSSetShaderResources(0, 3, input_views);
  context->CSSetUnorderedAccessViews(0, 1, output_views, nullptr);
  context->Dispatch((field_width + 7) / 8, (field_height + 7) / 8, 1);

  ID3D11ShaderResourceView* null_input_views[] = {nullptr, nullptr, nullptr};
  ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
  ID3D11Buffer* null_parameter_buffers[] = {nullptr};
  context->CSSetShaderResources(0, 3, null_input_views);
  context->CSSetUnorderedAccessViews(0, 1, null_output_views, nullptr);
  context->CSSetConstantBuffers(0, 1, null_parameter_buffers);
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
  return result;
}

std::vector<MotionSample> RunUltraEstimator(
    ID3D11Device* device, ID3D11DeviceContext* context,
    ID3D11ComputeShader* shader, unsigned int width, unsigned int height,
    const std::vector<Pixel>& previous, const std::vector<Pixel>& current,
    unsigned int coarse_search_radius = 8) {
  const auto coarse_field =
      RunEstimator(device, context, shader, width, height, previous, current,
                   16, coarse_search_radius);
  const auto medium_field =
      RunEstimator(device, context, shader, width, height, previous, current, 8,
                   4, &coarse_field, 16);
  return RunEstimator(device, context, shader, width, height, previous, current,
                      4, 2, &medium_field, 8);
}

std::vector<MotionSample> RunProfileEstimator(
    ID3D11Device* device, ID3D11DeviceContext* context,
    ID3D11ComputeShader* shader, unsigned int width, unsigned int height,
    const std::vector<Pixel>& previous, const std::vector<Pixel>& current,
    unsigned int block_size, unsigned int search_radius = 8) {
  return block_size == 4
             ? RunUltraEstimator(device, context, shader, width, height,
                                 previous, current, search_radius)
             : RunEstimator(device, context, shader, width, height, previous,
                            current, block_size, search_radius);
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
        std::abs(sample.x) > 14 || std::abs(sample.y) > 14 ||
        sample.confidence < 0 || sample.confidence > 1 || sample.error < 0 ||
        sample.error > 1) {
      throw std::runtime_error("Motion field contains an invalid sample.");
    }
  }
}

void RunCase(ID3D11Device* device, ID3D11DeviceContext* context,
             ID3D11ComputeShader* shader, unsigned int width,
             unsigned int height, int dx, int dy, bool flat = false,
             unsigned int block_size = 16) {
  const auto previous = MakePattern(width, height, flat);
  const auto current = Translate(previous, width, height, dx, dy);
  const unsigned int field_width = (width + block_size - 1) / block_size;
  const unsigned int field_height = (height + block_size - 1) / block_size;
  const int sample_near = static_cast<int>(block_size / 4);
  const int sample_far = static_cast<int>(block_size * 3 / 4);
  const auto find_safe_cell = [&](unsigned int extent, int displacement,
                                  unsigned int field_extent) {
    int best_cell = -1;
    int best_distance = 1 << 30;
    for (unsigned int cell = 0; cell < field_extent; ++cell) {
      bool safe = true;
      for (const int offset : {sample_near, sample_far}) {
        const int coordinate = static_cast<int>(cell * block_size) + offset;
        const int previous_coordinate = coordinate - displacement;
        if (coordinate >= static_cast<int>(extent) || previous_coordinate < 0 ||
            previous_coordinate >= static_cast<int>(extent)) {
          safe = false;
          break;
        }
      }
      const int distance =
          std::abs(static_cast<int>(cell) -
                   static_cast<int>(field_extent / 2));
      if (safe && distance < best_distance) {
        best_cell = static_cast<int>(cell);
        best_distance = distance;
      }
    }
    if (best_cell < 0) {
      throw std::runtime_error("No interior block is valid for this shift.");
    }
    return static_cast<unsigned int>(best_cell);
  };
  const unsigned int test_cell_x =
      find_safe_cell(width, dx, field_width);
  const unsigned int test_cell_y =
      find_safe_cell(height, dy, field_height);
  if (BlockSad(previous, current, width, height, test_cell_x, test_cell_y, dx,
               dy, block_size) > 1.0e-5f) {
    throw std::runtime_error("Synthetic frames do not match the requested shift.");
  }
  const auto field = RunProfileEstimator(device, context, shader, width, height,
                                         previous, current, block_size);
  if (field.size() != static_cast<size_t>(field_width) * field_height) {
    throw std::runtime_error("Motion field dimensions are incorrect.");
  }
  CheckFieldValues(field);
  CheckMotion(field, field_width, test_cell_x, test_cell_y, dx, dy);
  if (flat) {
    const auto& sample = At(field, field_width, 2, 1);
    if (sample.confidence > 1.0e-5f) {
      throw std::runtime_error(
          "A textureless block must report ambiguous motion.");
    }
  }
}

struct GenerationParameters {
  float frame_width;
  float frame_height;
  float alpha;
  float motion_block_size;
};

double MeasureGpuWork(ID3D11Device* device, ID3D11DeviceContext* context,
                      const std::function<void()>& work);

std::vector<Pixel> RenderInterpolatedFrame(
    ID3D11Device* device, ID3D11DeviceContext* context,
    ID3D11VertexShader* vertex_shader, ID3D11PixelShader* pixel_shader,
    const std::vector<Pixel>& previous, const std::vector<Pixel>& current,
    const std::vector<MotionSample>& motion, unsigned int width,
    unsigned int height, unsigned int block_size,
    double* gpu_time_ms = nullptr) {
  const unsigned int field_width = (width + block_size - 1) / block_size;
  const unsigned int field_height = (height + block_size - 1) / block_size;
  const auto previous_texture =
      CreateFrameTexture(device, width, height, previous);
  const auto current_texture =
      CreateFrameTexture(device, width, height, current);
  ComPtr<ID3D11ShaderResourceView> previous_view;
  ComPtr<ID3D11ShaderResourceView> current_view;
  Check(device->CreateShaderResourceView(previous_texture.Get(), nullptr,
                                         &previous_view),
        "Create generation previous-frame view");
  Check(device->CreateShaderResourceView(current_texture.Get(), nullptr,
                                         &current_view),
        "Create generation current-frame view");

  D3D11_TEXTURE2D_DESC motion_description{};
  motion_description.Width = field_width;
  motion_description.Height = field_height;
  motion_description.MipLevels = 1;
  motion_description.ArraySize = 1;
  motion_description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  motion_description.SampleDesc.Count = 1;
  motion_description.Usage = D3D11_USAGE_DEFAULT;
  motion_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA motion_data{};
  motion_data.pSysMem = motion.data();
  motion_data.SysMemPitch = field_width * sizeof(MotionSample);
  ComPtr<ID3D11Texture2D> motion_texture;
  Check(device->CreateTexture2D(&motion_description, &motion_data,
                                &motion_texture),
        "Create generation motion texture");
  ComPtr<ID3D11ShaderResourceView> motion_view;
  Check(device->CreateShaderResourceView(motion_texture.Get(), nullptr,
                                         &motion_view),
        "Create generation motion view");

  D3D11_TEXTURE2D_DESC output_description{};
  output_description.Width = width;
  output_description.Height = height;
  output_description.MipLevels = 1;
  output_description.ArraySize = 1;
  output_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  output_description.SampleDesc.Count = 1;
  output_description.Usage = D3D11_USAGE_DEFAULT;
  output_description.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtr<ID3D11Texture2D> output_texture;
  Check(device->CreateTexture2D(&output_description, nullptr, &output_texture),
        "Create generation output texture");
  ComPtr<ID3D11RenderTargetView> output_view;
  Check(device->CreateRenderTargetView(output_texture.Get(), nullptr,
                                       &output_view),
        "Create generation output view");

  D3D11_TEXTURE2D_DESC staging_description = output_description;
  staging_description.Usage = D3D11_USAGE_STAGING;
  staging_description.BindFlags = 0;
  staging_description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging_texture;
  Check(device->CreateTexture2D(&staging_description, nullptr,
                                &staging_texture),
        "Create generation staging texture");

  D3D11_SAMPLER_DESC sampler_description{};
  sampler_description.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sampler_description.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_description.MaxLOD = D3D11_FLOAT32_MAX;
  ComPtr<ID3D11SamplerState> sampler;
  Check(device->CreateSamplerState(&sampler_description, &sampler),
        "Create generation sampler");

  const GenerationParameters parameters{
      static_cast<float>(width), static_cast<float>(height), 0.5f,
      static_cast<float>(block_size)};
  D3D11_BUFFER_DESC parameters_description{};
  parameters_description.ByteWidth = sizeof(parameters);
  parameters_description.Usage = D3D11_USAGE_DEFAULT;
  parameters_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SUBRESOURCE_DATA parameters_data{};
  parameters_data.pSysMem = &parameters;
  ComPtr<ID3D11Buffer> parameters_buffer;
  Check(device->CreateBuffer(&parameters_description, &parameters_data,
                             &parameters_buffer),
        "Create generation parameters");

  context->ClearState();
  const D3D11_VIEWPORT viewport{
      0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
      0.0f, 1.0f};
  context->RSSetViewports(1, &viewport);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vertex_shader, nullptr, 0);
  context->PSSetShader(pixel_shader, nullptr, 0);
  ID3D11Buffer* parameter_buffers[] = {parameters_buffer.Get()};
  context->PSSetConstantBuffers(0, 1, parameter_buffers);
  ID3D11ShaderResourceView* input_views[] = {
      previous_view.Get(), current_view.Get(), motion_view.Get()};
  context->PSSetShaderResources(0, 3, input_views);
  ID3D11SamplerState* samplers[] = {sampler.Get()};
  context->PSSetSamplers(0, 1, samplers);
  ID3D11RenderTargetView* output_views[] = {output_view.Get()};
  context->OMSetRenderTargets(1, output_views, nullptr);
  if (gpu_time_ms != nullptr) {
    *gpu_time_ms =
        MeasureGpuWork(device, context, [&] { context->Draw(3, 0); });
  } else {
    context->Draw(3, 0);
  }

  ID3D11RenderTargetView* null_output_views[] = {nullptr};
  context->OMSetRenderTargets(1, null_output_views, nullptr);
  ID3D11ShaderResourceView* null_input_views[] = {nullptr, nullptr, nullptr};
  context->PSSetShaderResources(0, 3, null_input_views);
  context->CopyResource(staging_texture.Get(), output_texture.Get());
  context->Flush();

  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(context->Map(staging_texture.Get(), 0, D3D11_MAP_READ, 0, &mapped),
        "Read generation output");
  std::vector<Pixel> result(static_cast<size_t>(width) * height);
  const auto* mapped_bytes = static_cast<const std::uint8_t*>(mapped.pData);
  for (unsigned int y = 0; y < height; ++y) {
    const auto* row = reinterpret_cast<const Pixel*>(
        mapped_bytes + static_cast<size_t>(y) * mapped.RowPitch);
    std::copy_n(row, width, result.begin() + static_cast<size_t>(y) * width);
  }
  context->Unmap(staging_texture.Get(), 0);
  context->ClearState();
  return result;
}

double MeanAbsoluteError(const std::vector<Pixel>& actual,
                         const std::vector<Pixel>& reference,
                         unsigned int width, unsigned int height,
                         unsigned int margin) {
  double absolute_error = 0.0;
  size_t compared_channels = 0;
  for (unsigned int y = margin; y < height - margin; ++y) {
    for (unsigned int x = margin; x < width - margin; ++x) {
      const size_t index = static_cast<size_t>(y) * width + x;
      absolute_error += std::abs(static_cast<int>(actual[index].r) -
                                 static_cast<int>(reference[index].r));
      absolute_error += std::abs(static_cast<int>(actual[index].g) -
                                 static_cast<int>(reference[index].g));
      absolute_error += std::abs(static_cast<int>(actual[index].b) -
                                 static_cast<int>(reference[index].b));
      compared_channels += 3;
    }
  }
  return absolute_error / compared_channels;
}

double MeanNearestEndpointError(const std::vector<Pixel>& actual,
                               const std::vector<Pixel>& previous,
                               const std::vector<Pixel>& current,
                               unsigned int width, unsigned int height,
                               unsigned int margin) {
  double absolute_error = 0.0;
  size_t compared_channels = 0;
  for (unsigned int y = margin; y < height - margin; ++y) {
    for (unsigned int x = margin; x < width - margin; ++x) {
      const size_t index = static_cast<size_t>(y) * width + x;
      const int previous_error =
          std::abs(static_cast<int>(actual[index].r) - previous[index].r) +
          std::abs(static_cast<int>(actual[index].g) - previous[index].g) +
          std::abs(static_cast<int>(actual[index].b) - previous[index].b);
      const int current_error =
          std::abs(static_cast<int>(actual[index].r) - current[index].r) +
          std::abs(static_cast<int>(actual[index].g) - current[index].g) +
          std::abs(static_cast<int>(actual[index].b) - current[index].b);
      const Pixel& endpoint =
          previous_error <= current_error ? previous[index] : current[index];
      absolute_error +=
          std::abs(static_cast<int>(actual[index].r) - endpoint.r);
      absolute_error +=
          std::abs(static_cast<int>(actual[index].g) - endpoint.g);
      absolute_error +=
          std::abs(static_cast<int>(actual[index].b) - endpoint.b);
      compared_channels += 3;
    }
  }
  return absolute_error / compared_channels;
}

std::vector<Pixel> BlendFrames(const std::vector<Pixel>& previous,
                               const std::vector<Pixel>& current) {
  std::vector<Pixel> blended(previous.size());
  for (size_t index = 0; index < previous.size(); ++index) {
    blended[index] = {
        static_cast<std::uint8_t>(
            (static_cast<unsigned int>(previous[index].r) + current[index].r +
             1) /
            2),
        static_cast<std::uint8_t>(
            (static_cast<unsigned int>(previous[index].g) + current[index].g +
             1) /
            2),
        static_cast<std::uint8_t>(
            (static_cast<unsigned int>(previous[index].b) + current[index].b +
             1) /
            2),
        255};
  }
  return blended;
}

class VideoFrameReader {
 public:
  explicit VideoFrameReader(const std::wstring& path) {
    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(com_result)) {
      com_initialized_ = true;
    } else if (com_result != RPC_E_CHANGED_MODE) {
      Check(com_result, "Initialize COM for video decoding");
    }

    Check(MFStartup(MF_VERSION, MFSTARTUP_FULL), "Start Media Foundation");
    media_foundation_started_ = true;
    ComPtr<IMFAttributes> reader_attributes;
    Check(MFCreateAttributes(&reader_attributes, 1),
          "Create video reader attributes");
    Check(reader_attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,
                                       TRUE),
          "Enable video format conversion");
    Check(MFCreateSourceReaderFromURL(path.c_str(), reader_attributes.Get(),
                                      &reader_),
          "Open test video");

    ComPtr<IMFMediaType> output_type;
    Check(MFCreateMediaType(&output_type), "Create video output type");
    Check(output_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video),
          "Set video output major type");
    Check(output_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32),
          "Set video output pixel format");
    Check(reader_->SetCurrentMediaType(
              static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr,
              output_type.Get()),
          "Configure video decoder");

    ComPtr<IMFMediaType> current_type;
    Check(reader_->GetCurrentMediaType(
              static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
              &current_type),
          "Read decoded video format");
    Check(MFGetAttributeSize(current_type.Get(), MF_MT_FRAME_SIZE, &width_,
                             &height_),
          "Read video dimensions");
    UINT32 frame_rate_numerator = 0;
    UINT32 frame_rate_denominator = 0;
    if (SUCCEEDED(MFGetAttributeRatio(current_type.Get(), MF_MT_FRAME_RATE,
                                      &frame_rate_numerator,
                                      &frame_rate_denominator)) &&
        frame_rate_denominator != 0) {
      frame_rate_ = static_cast<double>(frame_rate_numerator) /
                    frame_rate_denominator;
    }
    if (width_ == 0 || height_ == 0 || width_ > 8192 || height_ > 8192) {
      throw std::runtime_error("Video dimensions are unsupported.");
    }
  }

  VideoFrameReader(const VideoFrameReader&) = delete;
  VideoFrameReader& operator=(const VideoFrameReader&) = delete;

  ~VideoFrameReader() {
    reader_.Reset();
    if (media_foundation_started_) {
      MFShutdown();
    }
    if (com_initialized_) {
      CoUninitialize();
    }
  }

  unsigned int width() const { return width_; }
  unsigned int height() const { return height_; }
  double frame_rate() const { return frame_rate_; }

  bool ReadNext(std::vector<Pixel>& pixels, LONGLONG& timestamp) {
    while (true) {
      DWORD stream_index = 0;
      DWORD flags = 0;
      ComPtr<IMFSample> sample;
      Check(reader_->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                &stream_index, &flags, &timestamp, &sample),
            "Decode video frame");
      if (!sample) {
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
          return false;
        }
        continue;
      }

      ComPtr<IMFMediaBuffer> buffer;
      Check(sample->ConvertToContiguousBuffer(&buffer),
            "Get decoded video pixels");
      pixels.resize(static_cast<size_t>(width_) * height_);

      ComPtr<IMF2DBuffer> buffer_2d;
      if (SUCCEEDED(buffer.As(&buffer_2d))) {
        BYTE* first_row = nullptr;
        LONG pitch = 0;
        Check(buffer_2d->Lock2D(&first_row, &pitch),
              "Lock decoded video pixels");
        try {
          CopyBgraRows(first_row, pitch, pixels);
        } catch (...) {
          buffer_2d->Unlock2D();
          throw;
        }
        Check(buffer_2d->Unlock2D(), "Unlock decoded video pixels");
      } else {
        BYTE* data = nullptr;
        DWORD maximum_length = 0;
        DWORD current_length = 0;
        Check(buffer->Lock(&data, &maximum_length, &current_length),
              "Lock decoded video buffer");
        const size_t required_length =
            static_cast<size_t>(width_) * height_ * 4;
        if (current_length < required_length) {
          buffer->Unlock();
          throw std::runtime_error("Decoded video frame is truncated.");
        }
        CopyBgraRows(data, static_cast<LONG>(width_ * 4), pixels);
        Check(buffer->Unlock(), "Unlock decoded video buffer");
      }
      return true;
    }
  }

 private:
  void CopyBgraRows(const BYTE* first_row, LONG pitch,
                    std::vector<Pixel>& pixels) const {
    if (std::abs(static_cast<long long>(pitch)) <
        static_cast<long long>(width_) * 4) {
      throw std::runtime_error("Decoded video row stride is too small.");
    }
    for (unsigned int y = 0; y < height_; ++y) {
      const BYTE* row =
          first_row + static_cast<std::ptrdiff_t>(y) * pitch;
      for (unsigned int x = 0; x < width_; ++x) {
        const BYTE* bgra = row + static_cast<size_t>(x) * 4;
        pixels[static_cast<size_t>(y) * width_ + x] =
            {bgra[2], bgra[1], bgra[0], 255};
      }
    }
  }

  ComPtr<IMFSourceReader> reader_;
  unsigned int width_ = 0;
  unsigned int height_ = 0;
  double frame_rate_ = 0;
  bool com_initialized_ = false;
  bool media_foundation_started_ = false;
};

std::wstring Utf8ToWide(const std::string& value) {
  const int required_length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1,
                          nullptr, 0);
  if (required_length <= 0) {
    throw std::runtime_error("Video path is not valid UTF-8.");
  }
  std::wstring result(static_cast<size_t>(required_length), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1,
                          result.data(), required_length) == 0) {
    throw std::runtime_error("Could not convert video path to UTF-16.");
  }
  result.resize(static_cast<size_t>(required_length - 1));
  return result;
}

void RunVideoQualityBenchmark(ID3D11Device* device,
                              ID3D11DeviceContext* context,
                              ID3D11ComputeShader* motion_shader,
                              ID3D11VertexShader* vertex_shader,
                              ID3D11PixelShader* pixel_shader,
                              const std::string& video_path) {
  VideoFrameReader reader(Utf8ToWide(video_path));
  if (reader.frame_rate() < 50.0 || reader.frame_rate() > 240.0) {
    throw std::runtime_error(
        "Real midpoint validation needs a 50-240 FPS source video.");
  }

  const unsigned int width = reader.width();
  const unsigned int height = reader.height();
  std::cout << "Video: " << width << "x" << height << " at "
            << reader.frame_rate() << " FPS\n";

  std::vector<Pixel> previous;
  std::vector<Pixel> middle;
  std::vector<Pixel> current;
  LONGLONG previous_timestamp = 0;
  LONGLONG middle_timestamp = 0;
  LONGLONG current_timestamp = 0;
  if (!reader.ReadNext(previous, previous_timestamp)) {
    throw std::runtime_error("Test video contains no decodable frames.");
  }

  constexpr unsigned int kMaximumPairs = 180;
  struct VideoMotionProfile {
    unsigned int block_size;
    unsigned int search_radius;
  };
  constexpr std::array<VideoMotionProfile, 6> kProfiles = {{
      {4, 8}, {4, 16}, {8, 8}, {8, 16}, {16, 8}, {16, 16},
  }};
  constexpr unsigned int kMargin = 32;
  unsigned int pair_count = 0;
  std::array<unsigned int, kProfiles.size()> improved_pairs = {};
  std::array<double, kProfiles.size()> generated_error_sums = {};
  double blended_error_sum = 0;
  while (pair_count < kMaximumPairs &&
         reader.ReadNext(middle, middle_timestamp) &&
         reader.ReadNext(current, current_timestamp)) {
    const LONGLONG first_interval = middle_timestamp - previous_timestamp;
    const LONGLONG second_interval = current_timestamp - middle_timestamp;
    const LONGLONG longer_interval =
        first_interval > second_interval ? first_interval : second_interval;
    const LONGLONG interval_tolerance =
        longer_interval > 200000 ? longer_interval / 20 : 10000;
    if (first_interval > 0 && second_interval > 0 &&
        std::abs(first_interval - second_interval) <= interval_tolerance) {
      const auto blended = BlendFrames(previous, current);
      const double blended_error =
          MeanAbsoluteError(blended, middle, width, height, kMargin);
      blended_error_sum += blended_error;
      for (size_t profile_index = 0; profile_index < kProfiles.size();
           ++profile_index) {
        const auto& profile = kProfiles[profile_index];
        const auto motion = RunProfileEstimator(
            device, context, motion_shader, width, height, previous, current,
            profile.block_size, profile.search_radius);
        const auto generated = RenderInterpolatedFrame(
            device, context, vertex_shader, pixel_shader, previous, current,
            motion, width, height, profile.block_size);
        const double generated_error = MeanAbsoluteError(
            generated, middle, width, height, kMargin);
        generated_error_sums[profile_index] += generated_error;
        improved_pairs[profile_index] += generated_error < blended_error
                                            ? 1u
                                            : 0u;
      }
      ++pair_count;
    }

    previous = std::move(current);
    previous_timestamp = current_timestamp;
  }

  if (pair_count == 0) {
    throw std::runtime_error(
        "No evenly timed frame triplets could be decoded from the video.");
  }
  const double blended_mae = blended_error_sum / pair_count;
  std::cout << "Real-frame midpoint test (" << pair_count
            << " triplets): linear blend MAE " << blended_mae << " / 255\n";
  for (size_t profile_index = 0; profile_index < kProfiles.size();
       ++profile_index) {
    const double generated_mae =
        generated_error_sums[profile_index] / pair_count;
    const double improvement_percent =
        blended_mae > 0
            ? (blended_mae - generated_mae) * 100.0 / blended_mae
            : 0.0;
    const auto& profile = kProfiles[profile_index];
    std::cout << "  " << profile.block_size << "x" << profile.block_size
              << " motion, search radius " << profile.search_radius << ": MAE "
              << generated_mae << " / 255, " << improvement_percent
              << "% vs blend; wins " << improved_pairs[profile_index] << "/"
              << pair_count << " triplets\n";
  }
}

void RunGenerationQualityCase(ID3D11Device* device,
                              ID3D11DeviceContext* context,
                              ID3D11ComputeShader* motion_shader,
                              ID3D11VertexShader* vertex_shader,
                              ID3D11PixelShader* pixel_shader,
                              unsigned int width, unsigned int height,
                              unsigned int block_size) {
  constexpr int source_displacement = 2;
  const auto previous = MakePattern(width, height);
  const auto current =
      Translate(previous, width, height, source_displacement, 0);
  const auto reference =
      Translate(previous, width, height, source_displacement / 2, 0);
  const auto motion = RunProfileEstimator(device, context, motion_shader, width,
                                          height, previous, current,
                                          block_size);
  double generation_gpu_ms = 0.0;
  const auto generated = RenderInterpolatedFrame(
      device, context, vertex_shader, pixel_shader, previous, current, motion,
      width, height, block_size, &generation_gpu_ms);

  const unsigned int margin = block_size * 2;
  const double mean_absolute_error =
      MeanAbsoluteError(generated, reference, width, height, margin);
  std::cout << "Ground-truth translation " << width << "x" << height
            << " block " << block_size << "x" << block_size << ": MAE "
            << mean_absolute_error << " / 255, shader GPU "
            << generation_gpu_ms << " ms\n";
  if (!std::isfinite(mean_absolute_error) || mean_absolute_error > 1.0) {
    throw std::runtime_error(
        "Generated midpoint exceeds the translation ground-truth error limit.");
  }
}

void RunOcclusionQualityCase(ID3D11Device* device,
                             ID3D11DeviceContext* context,
                             ID3D11ComputeShader* motion_shader,
                             ID3D11VertexShader* vertex_shader,
                             ID3D11PixelShader* pixel_shader,
                             unsigned int width, unsigned int height,
                             unsigned int block_size) {
  const auto previous = MakeOcclusionFrame(width, height, 0);
  const auto current = MakeOcclusionFrame(width, height, 2);
  const auto reference = MakeOcclusionFrame(width, height, 1);
  const auto motion = RunProfileEstimator(device, context, motion_shader, width,
                                          height, previous, current,
                                          block_size);
  const auto generated = RenderInterpolatedFrame(
      device, context, vertex_shader, pixel_shader, previous, current, motion,
      width, height, block_size);
  const double error = MeanAbsoluteError(
      generated, reference, width, height, block_size * 2);
  std::cout << "Ground-truth moving-object occlusion " << width << "x"
            << height << " block " << block_size << "x" << block_size
            << ": MAE " << error << " / 255\n";
  if (!std::isfinite(error) || error > 1.0) {
    throw std::runtime_error(
        "Generated midpoint exceeds the occlusion ground-truth error limit.");
  }
}

void RunSceneCutQualityCase(ID3D11Device* device,
                            ID3D11DeviceContext* context,
                            ID3D11ComputeShader* motion_shader,
                            ID3D11VertexShader* vertex_shader,
                            ID3D11PixelShader* pixel_shader,
                            unsigned int width, unsigned int height,
                            unsigned int block_size, bool textured) {
  const size_t pixel_count = static_cast<size_t>(width) * height;
  const std::vector<Pixel> previous =
      textured ? MakePattern(width, height)
               : std::vector<Pixel>(pixel_count, Pixel{32, 32, 32, 255});
  const std::vector<Pixel> current =
      textured ? MakePattern(width, height, false, 7654321u)
               : std::vector<Pixel>(pixel_count, Pixel{224, 224, 224, 255});
  const auto motion = RunProfileEstimator(device, context, motion_shader, width,
                                          height, previous, current,
                                          block_size);
  const auto generated = RenderInterpolatedFrame(
      device, context, vertex_shader, pixel_shader, previous, current, motion,
      width, height, block_size);
  const double endpoint_error = MeanNearestEndpointError(
      generated, previous, current, width, height, block_size * 2);
  std::cout << "Scene-cut "
            << (textured ? "textured" : "uniform") << " distance to nearest "
            << "source " << width << "x" << height << " block " << block_size
            << "x" << block_size << ": MAE " << endpoint_error << " / 255\n";
  if (!std::isfinite(endpoint_error) || endpoint_error > 1.0) {
    throw std::runtime_error(
        "Scene-cut output remains visibly blended between source frames.");
  }
}

template <typename T>
T ReadQueryData(ID3D11DeviceContext* context, ID3D11Query* query,
                const char* operation) {
  T data{};
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(10);
  HRESULT result;
  do {
    result = context->GetData(query, &data, static_cast<UINT>(sizeof(data)), 0);
    if (result == S_FALSE) {
      if (std::chrono::steady_clock::now() >= deadline) {
        throw std::runtime_error(std::string("Timed out: ") + operation);
      }
      Sleep(1);
    }
  } while (result == S_FALSE);
  Check(result, operation);
  return data;
}

double MeasureGpuWork(ID3D11Device* device, ID3D11DeviceContext* context,
                      const std::function<void()>& work) {
  D3D11_QUERY_DESC query_description{};
  query_description.Query = D3D11_QUERY_TIMESTAMP;
  ComPtr<ID3D11Query> start_timestamp;
  ComPtr<ID3D11Query> end_timestamp;
  Check(device->CreateQuery(&query_description, &start_timestamp),
        "Create start timestamp query");
  Check(device->CreateQuery(&query_description, &end_timestamp),
        "Create end timestamp query");
  query_description.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
  ComPtr<ID3D11Query> timestamp_disjoint;
  Check(device->CreateQuery(&query_description, &timestamp_disjoint),
        "Create timestamp disjoint query");

  context->Begin(timestamp_disjoint.Get());
  context->End(start_timestamp.Get());
  work();
  context->End(end_timestamp.Get());
  context->End(timestamp_disjoint.Get());
  context->Flush();

  const auto start_time =
      ReadQueryData<UINT64>(context, start_timestamp.Get(),
                            "Read start timestamp");
  const auto end_time =
      ReadQueryData<UINT64>(context, end_timestamp.Get(), "Read end timestamp");
  const auto disjoint_data =
      ReadQueryData<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(
          context, timestamp_disjoint.Get(), "Read timestamp frequency");
  if (disjoint_data.Disjoint || disjoint_data.Frequency == 0) {
    throw std::runtime_error("GPU timestamps are unavailable for this run.");
  }
  return static_cast<double>(end_time - start_time) * 1000.0 /
         static_cast<double>(disjoint_data.Frequency);
}

ComPtr<ID3D11Texture2D> CreateOutputTexture(ID3D11Device* device,
                                            unsigned int width,
                                            unsigned int height,
                                            DXGI_FORMAT format,
                                            bool shader_resource) {
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
  if (shader_resource) {
    description.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
  }

  ComPtr<ID3D11Texture2D> texture;
  Check(device->CreateTexture2D(&description, nullptr, &texture),
        "Create pipeline output texture");
  return texture;
}

double Median(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}

void RunPipelineBenchmarkCase(ID3D11Device* device,
                              ID3D11DeviceContext* context,
                              ID3D11ComputeShader* difference_shader,
                              ID3D11ComputeShader* motion_shader,
                              unsigned int width, unsigned int height,
                              unsigned int block_size) {
  const auto previous_pixels = MakePattern(width, height, true);
  const auto current_pixels = Translate(previous_pixels, width, height, 2, -1);
  std::array<ComPtr<ID3D11Texture2D>, 2> source_frames = {
      CreateFrameTexture(device, width, height, previous_pixels),
      CreateFrameTexture(device, width, height, current_pixels),
  };
  std::array<ComPtr<ID3D11Texture2D>, 2> processing_frames = {
      CreateFrameTexture(device, width, height, previous_pixels),
      CreateFrameTexture(device, width, height, current_pixels),
  };
  std::array<ComPtr<ID3D11ShaderResourceView>, 2> processing_views;
  for (size_t index = 0; index < processing_frames.size(); ++index) {
    Check(device->CreateShaderResourceView(processing_frames[index].Get(),
                                           nullptr,
                                           &processing_views[index]),
          "Create pipeline input view");
  }

  auto difference_texture = CreateOutputTexture(
      device, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, false);
  ComPtr<ID3D11UnorderedAccessView> difference_view;
  Check(device->CreateUnorderedAccessView(difference_texture.Get(), nullptr,
                                          &difference_view),
        "Create difference output view");

  const unsigned int field_width = (width + block_size - 1) / block_size;
  const unsigned int field_height = (height + block_size - 1) / block_size;
  auto motion_texture =
      CreateOutputTexture(device, field_width, field_height,
                          DXGI_FORMAT_R32G32B32A32_FLOAT, true);
  ComPtr<ID3D11UnorderedAccessView> motion_view;
  Check(device->CreateUnorderedAccessView(motion_texture.Get(), nullptr,
                                          &motion_view),
        "Create motion output view");
  ComPtr<ID3D11Texture2D> coarse_motion_texture;
  ComPtr<ID3D11ShaderResourceView> coarse_motion_view;
  ComPtr<ID3D11UnorderedAccessView> coarse_motion_uav;
  ComPtr<ID3D11Texture2D> wide_motion_texture;
  ComPtr<ID3D11ShaderResourceView> wide_motion_view;
  ComPtr<ID3D11UnorderedAccessView> wide_motion_uav;
  if (block_size == 4) {
    coarse_motion_texture = CreateOutputTexture(
        device, (width + 7) / 8, (height + 7) / 8,
        DXGI_FORMAT_R32G32B32A32_FLOAT, true);
    Check(device->CreateShaderResourceView(coarse_motion_texture.Get(),
                                           nullptr, &coarse_motion_view),
          "Create coarse motion field view");
    Check(device->CreateUnorderedAccessView(coarse_motion_texture.Get(),
                                            nullptr, &coarse_motion_uav),
          "Create coarse motion field output view");
    wide_motion_texture = CreateOutputTexture(
        device, (width + 15) / 16, (height + 15) / 16,
        DXGI_FORMAT_R32G32B32A32_FLOAT, true);
    Check(device->CreateShaderResourceView(wide_motion_texture.Get(), nullptr,
                                           &wide_motion_view),
          "Create wide motion field view");
    Check(device->CreateUnorderedAccessView(wide_motion_texture.Get(), nullptr,
                                            &wide_motion_uav),
          "Create wide motion field output view");
  }
  D3D11_BUFFER_DESC parameters_description{};
  parameters_description.ByteWidth = sizeof(MotionEstimationParameters);
  parameters_description.Usage = D3D11_USAGE_DEFAULT;
  parameters_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  ComPtr<ID3D11Buffer> parameters_buffer;
  Check(device->CreateBuffer(&parameters_description, nullptr,
                             &parameters_buffer),
        "Create motion parameters");

  std::vector<double> copy_times;
  std::vector<double> difference_times;
  std::vector<double> motion_times;
  for (int iteration = 0; iteration < 3; ++iteration) {
    const size_t frame_index = static_cast<size_t>(iteration % 2);
    copy_times.push_back(MeasureGpuWork(device, context, [&] {
      context->CopyResource(processing_frames[frame_index].Get(),
                            source_frames[frame_index].Get());
    }));

    difference_times.push_back(MeasureGpuWork(device, context, [&] {
      ID3D11ShaderResourceView* input_views[] = {
          processing_views[0].Get(), processing_views[1].Get(),
      };
      ID3D11UnorderedAccessView* output_views[] = {difference_view.Get()};
      context->CSSetShader(difference_shader, nullptr, 0);
      context->CSSetShaderResources(0, 2, input_views);
      context->CSSetUnorderedAccessViews(0, 1, output_views, nullptr);
      context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      ID3D11ShaderResourceView* null_input_views[] = {nullptr, nullptr};
      ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
      context->CSSetShaderResources(0, 2, null_input_views);
      context->CSSetUnorderedAccessViews(0, 1, null_output_views, nullptr);
      context->CSSetShader(nullptr, nullptr, 0);
    }));

    motion_times.push_back(MeasureGpuWork(device, context, [&] {
      ID3D11Buffer* parameter_buffers[] = {parameters_buffer.Get()};
      context->CSSetShader(motion_shader, nullptr, 0);
      context->CSSetConstantBuffers(0, 1, parameter_buffers);
      const auto dispatch_motion_pass =
          [&](UINT pass_block_size, UINT search_radius,
              UINT coarse_block_size, ID3D11UnorderedAccessView* output,
              ID3D11ShaderResourceView* coarse) {
            const MotionEstimationParameters parameters{
                pass_block_size, search_radius, coarse_block_size, 0};
            context->UpdateSubresource(parameters_buffer.Get(), 0, nullptr,
                                       &parameters, 0, 0);
            ID3D11ShaderResourceView* input_views[] = {
                processing_views[0].Get(), processing_views[1].Get(), coarse};
            ID3D11UnorderedAccessView* output_views[] = {output};
            context->CSSetShaderResources(0, 3, input_views);
            context->CSSetUnorderedAccessViews(0, 1, output_views, nullptr);
            const unsigned int pass_width =
                (width + pass_block_size - 1) / pass_block_size;
            const unsigned int pass_height =
                (height + pass_block_size - 1) / pass_block_size;
            context->Dispatch((pass_width + 7) / 8, (pass_height + 7) / 8, 1);
            ID3D11ShaderResourceView* null_input_views[] = {
                nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* null_output_views[] = {nullptr};
            context->CSSetShaderResources(0, 3, null_input_views);
            context->CSSetUnorderedAccessViews(0, 1, null_output_views,
                                               nullptr);
          };
      if (block_size == 4) {
            dispatch_motion_pass(16, 8, 0, wide_motion_uav.Get(), nullptr);
            dispatch_motion_pass(8, 4, 16, coarse_motion_uav.Get(),
                                 wide_motion_view.Get());
        dispatch_motion_pass(4, 2, 8, motion_view.Get(),
                             coarse_motion_view.Get());
      } else {
        dispatch_motion_pass(block_size, 8, 0, motion_view.Get(), nullptr);
      }
      ID3D11Buffer* null_parameter_buffers[] = {nullptr};
      context->CSSetConstantBuffers(0, 1, null_parameter_buffers);
      context->CSSetShader(nullptr, nullptr, 0);
    }));
  }

  const double copy_ms = Median(copy_times);
  const double difference_ms = Median(difference_times);
  const double motion_ms = Median(motion_times);
  std::cout << "Pipeline " << width << "x" << height << " block "
            << block_size << "x" << block_size
            << " GPU median: copy " << copy_ms << " ms, difference "
            << difference_ms << " ms, motion " << motion_ms
            << " ms, sum of medians "
            << copy_ms + difference_ms + motion_ms
            << " ms\n";
}

}  // namespace

int main(int argc, char** argv) {
  const bool run_benchmark = argc == 3 && std::string(argv[2]) == "--benchmark";
  const bool run_quality = argc == 3 && std::string(argv[2]) == "--quality";
  const bool run_video =
      argc == 4 && std::string(argv[2]) == "--video";
  if (argc < 2 || argc > 4 ||
      (argc == 3 && !run_benchmark && !run_quality) ||
      (argc == 4 && !run_video)) {
    std::cerr << "Usage: motion_estimation_test "
                 "<path-to-window_capture_session.cpp> "
                 "[--benchmark|--quality|--video <path-to-video>]\n";
    return 2;
  }

  try {
    const auto difference_source =
        ReadEmbeddedShader(argv[1], "kTemporalDifferenceShader");
    const auto motion_source =
        ReadEmbeddedShader(argv[1], "kMotionEstimationShader");
    const auto generation_source =
        run_quality || run_video
            ? ReadEmbeddedShader(argv[1], "kGenerationPreviewShader")
            : std::string();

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

    const auto difference_shader =
        CompileShader(device.Get(), difference_source, "temporal_difference.hlsl");
    const auto motion_shader =
        CompileShader(device.Get(), motion_source, "motion_estimation.hlsl");

    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 0, 0);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 4, -2);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, -6, 6);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 7, -7);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 8, -8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 0, 0, true);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 64, 48, 4, -2);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 0, 0,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 4, -2,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, -6, 6,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 7, -7,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 8, -8,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 0, 0,
            true, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 64, 48, 4, -2,
            false, 8);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, 7, -7,
            false, 4);
    RunCase(device.Get(), context.Get(), motion_shader.Get(), 65, 49, -8, 8,
            false, 4);

    std::cout << "Motion shader passed sixteen hardware-GPU cases.\n";
    if (run_quality || run_video) {
      const auto vertex_bytecode = CompileShaderBytecode(
          generation_source, "generation_preview.hlsl", "VertexMain",
          "vs_5_0");
      const auto pixel_bytecode = CompileShaderBytecode(
          generation_source, "generation_preview.hlsl", "PixelMain",
          "ps_5_0");
      ComPtr<ID3D11VertexShader> vertex_shader;
      ComPtr<ID3D11PixelShader> pixel_shader;
      Check(device->CreateVertexShader(
                vertex_bytecode->GetBufferPointer(),
                vertex_bytecode->GetBufferSize(), nullptr, &vertex_shader),
            "Create generation vertex shader");
      Check(device->CreatePixelShader(
                pixel_bytecode->GetBufferPointer(),
                pixel_bytecode->GetBufferSize(), nullptr, &pixel_shader),
            "Create generation pixel shader");
      if (run_quality) {
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1280, 720, 16);
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1280, 720, 8);
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1920, 1080, 16);
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1920, 1080, 8);
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1280, 720, 4);
        RunGenerationQualityCase(device.Get(), context.Get(),
                                 motion_shader.Get(), vertex_shader.Get(),
                                 pixel_shader.Get(), 1920, 1080, 4);
        RunOcclusionQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                                vertex_shader.Get(), pixel_shader.Get(), 1280,
                                720, 16);
        RunOcclusionQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                                vertex_shader.Get(), pixel_shader.Get(), 1280,
                                720, 8);
        RunOcclusionQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                                vertex_shader.Get(), pixel_shader.Get(), 1280,
                                720, 4);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 16, false);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 8, false);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 16, true);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 8, true);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 4, false);
        RunSceneCutQualityCase(device.Get(), context.Get(), motion_shader.Get(),
                               vertex_shader.Get(), pixel_shader.Get(), 1280,
                               720, 4, true);
      }
      if (run_video) {
        RunVideoQualityBenchmark(
            device.Get(), context.Get(), motion_shader.Get(),
            vertex_shader.Get(), pixel_shader.Get(), argv[3]);
      }
    }
    if (run_benchmark) {
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1280, 720, 16);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1280, 720, 8);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1280, 720, 4);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1920, 1080, 16);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1920, 1080, 8);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               1920, 1080, 4);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               2560, 1440, 4);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               3840, 2160, 16);
      RunPipelineBenchmarkCase(device.Get(), context.Get(),
                               difference_shader.Get(), motion_shader.Get(),
                               3840, 2160, 8);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
