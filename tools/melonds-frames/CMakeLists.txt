# The melonDS frame harness (DESIGN.txt section 6): a separate project, never part of the main build and never linked into nintendogs or nintendogs-tool. It builds melonDS 1.1's core (GPL-3.0)
# from the source extracted under data/local/ and runs the game headless, to write PNGs of both screens at the frames asked for. Build it with Build.cmd in this folder.
cmake_minimum_required(VERSION 3.25)
project(melonds_frames LANGUAGES C CXX)

set(MELONDS_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../data/local/melonds-src/melonDS-1.1" CACHE PATH "The extracted melonDS 1.1 source (melonDS-1.1-source.tar.gz)")
if(NOT EXISTS "${MELONDS_SOURCE_DIR}/src/NDS.cpp")
  message(FATAL_ERROR "melonDS source not found at ${MELONDS_SOURCE_DIR}: extract melonDS-1.1-source.tar.gz there (see data/local/downloads/melonds-1.1/SOURCE.txt)")
endif()

# The core only: no Qt/SDL frontend, no OpenGL renderer, no JIT (the interpreter is what a reference should be), no GDB stub, no link-time optimisation.
set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
set(ENABLE_JIT OFF CACHE BOOL "" FORCE)
set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
set(DIRENT_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/compat" CACHE PATH "" FORCE)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
add_subdirectory("${MELONDS_SOURCE_DIR}" melonds EXCLUDE_FROM_ALL)

# melonDS's own flags expect GCC or Clang's GNU driver; clang-cl needs the wrapping-overflow option spelled for it.
if(MSVC)
  target_compile_options(core PUBLIC "/clang:-fwrapv")
endif()
set_target_properties(core teakra PROPERTIES COMPILE_WARNING_AS_ERROR OFF)

add_executable(melonds-frames main.cpp platform.cpp spu_replay.cpp)
target_compile_features(melonds-frames PRIVATE cxx_std_20)
target_compile_definitions(melonds-frames PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_include_directories(melonds-frames PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/common" "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/stb")
target_link_libraries(melonds-frames PRIVATE core)
set_target_properties(melonds-frames PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
