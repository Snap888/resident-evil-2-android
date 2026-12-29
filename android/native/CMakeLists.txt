cmake_minimum_required(VERSION 3.22)
project(re2recomp C CXX)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
option(W64_LAZY_JIT "Clean-room on-device Cranelift ARM64 JIT (zero lifted game code)" ON)
include(FetchContent)
set(OBOE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OBOE_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(oboe
  URL https://github.com/google/oboe/archive/refs/tags/1.9.3.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(oboe)

set(DXVK_SOURCE "${ROOT}/build/dxvk-src" CACHE PATH "DXVK 1.9.2 prepared by gfx/dxvk/prepare.py + shaders.py")
set(DXVK_269_SOURCE "${ROOT}/build/dxvk-269" CACHE PATH "DXVK 2.6.9 GPLALL prepared by gfx/dxvk/prepare_269.py")
set(RE2_JIT_LIB "${ROOT}/jit/target/aarch64-linux-android/release/libre2jit.a" CACHE FILEPATH "Cranelift ARM64 static library for Lazy JIT")

# Ensure every shared library (SDL3, libmain, DXVK backends, adrenotools hooks) is 16-KiB ELF page aligned for Android 15+.
# Oboe is built from its pinned source release and statically linked into libmain.
add_link_options("-Wl,-z,max-page-size=16384")

# GameActivity is built by AGP's Prefab-aware externalNativeBuild target.
# This standalone CMake project is also used by tools/build_android_so.sh,
# where Prefab is intentionally not initialized.
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${ROOT}/third_party/SDL3-3.2.12 sdl3)

# Switchable DXVK shared backend plugins: libhp_dxvk_192.so + libhp_dxvk_269.so
add_subdirectory(${ROOT}/gfx/dxvk dxvk_192)
if(EXISTS "${DXVK_269_SOURCE}/PREPARE_269_SHA256")
  set(CMAKE_CURRENT_SOURCE_DIR_SAVED "${CMAKE_CURRENT_SOURCE_DIR}")
  add_subdirectory(${ROOT}/gfx/dxvk_269 dxvk_269)
endif()

set(ADRENO_DIR "")
if(EXISTS ${ROOT}/third_party/libadrenotools/CMakeLists.txt)
  set(ADRENO_DIR ${ROOT}/third_party/libadrenotools)
  add_subdirectory(${ADRENO_DIR} adrenotools)
endif()

file(GLOB RT_SOURCES CONFIGURE_DEPENDS ${ROOT}/runtime/src/*.c)
add_library(main SHARED ${CMAKE_CURRENT_SOURCE_DIR}/android_main.c ${CMAKE_CURRENT_SOURCE_DIR}/oboe_audio_sink.cpp ${CMAKE_CURRENT_SOURCE_DIR}/vk_driver.cpp
    ${RT_SOURCES} ${ROOT}/runtime/include/eh64.c)
target_include_directories(main PRIVATE ${ROOT}/runtime/include ${ROOT}/runtime/src ${ROOT}/gfx ${ROOT}/third_party/stb)
add_dependencies(main hp_dxvk_192)
if(TARGET hp_dxvk_269)
  add_dependencies(main hp_dxvk_269)
endif()
if(W64_LAZY_JIT)
  target_compile_definitions(main PRIVATE W64_LAZY_JIT=1)
endif()
if(ADRENO_DIR)
  target_compile_definitions(main PRIVATE RE2_ADRENOTOOLS=1)
  target_link_libraries(main PRIVATE adrenotools)
  target_link_options(main PRIVATE "-Wl,--exclude-libs,libadrenotools.a:liblinkernsbypass.a")
endif()
target_compile_options(main PRIVATE $<$<COMPILE_LANGUAGE:C>:-O3 -march=armv8.2-a+dotprod+fp16 -flto=thin -fvisibility=hidden -g -fwrapv -fno-strict-aliasing -ffp-contract=off -fsigned-char -Wno-unused-function>
    $<$<COMPILE_LANGUAGE:CXX>:-O3 -march=armv8.2-a+dotprod+fp16 -flto=thin -fvisibility=hidden -std=c++17 -w>)
target_link_options(main PRIVATE "-flto=thin")
target_link_libraries(main PRIVATE SDL3::SDL3-shared oboe vulkan log android mediandk m)
if(W64_LAZY_JIT)
  target_link_libraries(main PRIVATE "${RE2_JIT_LIB}" dl)
endif()
set_target_properties(main PROPERTIES LINKER_LANGUAGE CXX)
