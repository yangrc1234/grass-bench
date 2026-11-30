cmake_minimum_required(VERSION 3.18)
project(grass_bench LANGUAGES CXX)
add_executable(grass_bench main.cpp meadow.cpp textures.cpp trees.cpp)
target_compile_features(grass_bench PRIVATE cxx_std_20)
target_compile_definitions(grass_bench PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(grass_bench PRIVATE /utf-8 /W4)
target_link_libraries(grass_bench PRIVATE d3d11 dxgi d3dcompiler)
add_custom_target(grass_shader ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/grass.hlsl" "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/grass.hlsl")
set_target_properties(grass_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
add_dependencies(grass_bench grass_shader)
