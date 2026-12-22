cmake_minimum_required(VERSION 3.21)
project(LuminanceLab LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Luminance Lab requires Windows and Direct3D 12.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
    add_compile_options(/W4 /permissive- /EHsc)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()
if(MINGW)
    add_link_options(-static)
endif()

# Embed the source so both executables use the same shader from any working directory.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS shaders/luminance.hlsl)
file(READ shaders/luminance.hlsl shader_source)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/luminance_shader.h"
    CONTENT "constexpr char shaderSource[] = R\"HLSL(${shader_source})HLSL\";\n")

add_library(renderer STATIC src/renderer.cpp)
target_include_directories(renderer PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(renderer PUBLIC d3d12 dxgi d3dcompiler)

add_executable(LuminanceLab src/main.cpp)
target_link_libraries(LuminanceLab PRIVATE renderer user32)

include(CTest)
if(BUILD_TESTING)
    set(WARP_DLL "" CACHE FILEPATH "Optional path to Microsoft's standalone x64 d3d10warp.dll")
    add_executable(warp_image_test tests/warp_image.cpp)
    target_link_libraries(warp_image_test PRIVATE renderer)
    add_test(NAME warp.image COMMAND warp_image_test ${WARP_DLL})
    set_tests_properties(warp.image PROPERTIES TIMEOUT 60)
endif()
