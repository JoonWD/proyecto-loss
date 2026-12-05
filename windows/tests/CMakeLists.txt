cmake_minimum_required(VERSION 3.14)
project(motion_estimation_test LANGUAGES CXX)

add_executable(motion_estimation_test motion_estimation_test.cpp)
target_compile_features(motion_estimation_test PRIVATE cxx_std_17)
target_link_libraries(motion_estimation_test PRIVATE
  d3d11
  d3dcompiler
  dxgi
  mfplat
  mfreadwrite
  mfuuid
  ole32
)

if(MSVC)
  target_compile_options(motion_estimation_test PRIVATE /W4 /permissive-)
endif()
