cmake_minimum_required(VERSION 3.24)
project(LumaGalaxyAndroid C CXX)

# ---------------------------------------------------------------------------
# Android (arm64) build of the Luma Galaxy port.
#
# This folder is deliberately separate from source/windows: the Windows port
# keeps its SDL/ANGLE/D3D11 host, while Android uses a NativeActivity, a plain
# EGL/GLES window surface and the same vgx renderer (libgame.so).
#
# The game code assumes the Wii's 32-bit address space. platform/android/
# launcher.c reserves 0x80000000-0xE0010000 and loads libgame.so at
# 0x98000000, with libreserve.so preloaded through wrap.sh. The APK must stay
# debuggable for wrap.sh to run.
# ---------------------------------------------------------------------------

if(NOT ANDROID)
  message(FATAL_ERROR "Configure with the Android NDK toolchain (see build.ps1).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../source)
set(DECOMP ${ROOT}/decomp)
set(PLATFORM ${ROOT}/platform)
set(ANDROID_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)
set(GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)

set(DECOMP_INCLUDES
  ${PLATFORM}/include
  ${DECOMP}/include
  ${DECOMP}/libs/JSystem/include
  ${DECOMP}/libs/RVL_SDK/include
  ${DECOMP}/libs/nw4r/include
  ${DECOMP}/libs/RVLFaceLib/include
)

# Warnings the CodeWarrior-era decompilation trips over by design.
set(PORT_WARNINGS
  -Wno-register
  -Wno-multichar
  -Wno-invalid-offsetof
  -Wno-c++11-narrowing
  -Wno-writable-strings
  -Wno-null-conversion
  -Wno-deprecated-declarations
  -Wno-int-to-pointer-cast
  -Wno-pointer-to-int-cast
  -Wno-invalid-source-encoding
  -Wno-unused-value
  -Wno-return-type
  -Wno-switch
  -Wno-parentheses
  -Wno-dangling-else
  -Wno-tautological-compare
  -Wno-tautological-undefined-compare
  -Wno-undefined-bool-conversion
  -Wno-constant-conversion
  -Wno-shift-negative-value
  -Wno-implicit-function-declaration
  -Wno-int-conversion
  -Wno-incompatible-pointer-types
  -Wno-incompatible-function-pointer-types
  -Wno-pointer-sign
  -Wno-unknown-pragmas
  -Wno-ignored-attributes
  -Wno-microsoft-template
  -Wno-void-pointer-to-int-cast
  -Wno-microsoft-cast
  -Wno-microsoft-anon-tag
  -Wno-microsoft-include
  -Wno-language-extension-token
  -Wno-unused-command-line-argument
  -Wno-nontrivial-memaccess
  -Wno-format
  -Wno-unused-variable
  -Wno-unused-function
  -Wno-unused-but-set-variable
  -Wno-missing-field-initializers
  -Wno-missing-braces
  -Wno-sign-compare
  -Wno-unused-private-field
  -Wno-overloaded-virtual
  -Wno-absolute-value
  -Wno-tautological-constant-out-of-range-compare
)

# The game stores 16-bit wchar data and reads it as signed char on the Wii.
# compat.h supplies the POSIX/console shims the port expects.
set(PORT_GAME_FLAGS
  -fshort-wchar
  -fsigned-char
  -fno-strict-aliasing
  -fwrapv
  -ffp-contract=on
  -fno-builtin-wcslen
  -fms-extensions
  -ferror-limit=0
  -include ${PLATFORM}/include/port/compat.h
  ${PORT_WARNINGS}
)
set(PORT_CXX_FLAGS -fno-exceptions -fno-rtti)
set(PORT_DEFS TARGET_PC=1 NDEBUG=1 VERSION=0 PORT_PLATFORM_CODE=1 PORT_GX_VGX=1)
set(SHARED_LINK_FLAGS -Wl,-z,max-page-size=16384 -Wl,--no-undefined -Wl,--error-limit=0)

# ---------------------------------------------------------------------------
# Decompiled game sources
# ---------------------------------------------------------------------------
file(GLOB_RECURSE GAME_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/Game/*.cpp ${DECOMP}/src/Game/*.c)
file(GLOB_RECURSE JSYSTEM_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/JSystem/*.cpp)
file(GLOB_RECURSE NW4R_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/nw4r/*.cpp)

set(SDK_MODULES gx gd mem arc tpl aralt)
set(SDK_SRCS)
foreach(m ${SDK_MODULES})
  file(GLOB_RECURSE _s CONFIGURE_DEPENDS ${DECOMP}/src/RVL_SDK/${m}/*.c)
  list(APPEND SDK_SRCS ${_s})
endforeach()
list(FILTER SDK_SRCS EXCLUDE REGEX "/gx/GXFifo\\.c$|/gx/GXPerf\\.c$")
list(APPEND SDK_SRCS ${DECOMP}/src/RVL_SDK/os/OSMutex.c ${DECOMP}/src/RVL_SDK/os/OSMessage.c)
list(APPEND SDK_SRCS ${DECOMP}/src/RVL_SDK/thp/THPAudio.c)

add_library(decomp OBJECT ${GAME_SRCS} ${JSYSTEM_SRCS} ${NW4R_SRCS} ${SDK_SRCS})
target_include_directories(decomp PRIVATE ${DECOMP_INCLUDES})
target_compile_definitions(decomp PRIVATE ${PORT_DEFS})
target_compile_options(decomp PRIVATE ${PORT_GAME_FLAGS} -w $<$<COMPILE_LANGUAGE:CXX>:${PORT_CXX_FLAGS}>)

# ---------------------------------------------------------------------------
# Port platform layer
# ---------------------------------------------------------------------------
file(GLOB_RECURSE PLATFORM_SRCS CONFIGURE_DEPENDS
  ${PLATFORM}/src/*.c
  ${PLATFORM}/src/*.cpp)
# Vita/GXM-only renderer paths and the OpenXR application (the phone host is
# android/src/android_host.cpp).
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/vita_(frame|texture_cache|material_cache|shader_bundle|efb|game_worker|xfb)\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/vita_overlap\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/gx_ram_texture\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/xr/xr_app\\.cpp$")

# ---------------------------------------------------------------------------
# vgx: the GLES renderer, with an Android EGL window host.
# ---------------------------------------------------------------------------
file(GLOB VGX_SRCS CONFIGURE_DEPENDS ${PLATFORM}/vgx/src/*.cpp)
list(FILTER VGX_SRCS EXCLUDE REGEX "/vgx_backend_null\\.cpp$")

add_library(vgx STATIC ${VGX_SRCS} ${ANDROID_SRC}/vgx_host_android.cpp)
target_include_directories(vgx PRIVATE
  ${PLATFORM}/vgx/src
  ${PLATFORM}/vgx/third_party
  ${PLATFORM}/include
  ${ANDROID_SRC}
)
target_compile_definitions(vgx PRIVATE PORT_GX_VGX=1 NDEBUG=1)
target_compile_options(vgx PRIVATE -O2 -fno-exceptions -fno-rtti ${PORT_WARNINGS})

# ---------------------------------------------------------------------------
# The Yaz0 decoder as a small shared library, so the phone's Python (which
# cannot load the desktop's yaz0.dll) still unpacks archives at native speed.
# ---------------------------------------------------------------------------
add_library(yaz0 SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../tools/cook/native/yaz0.c)
target_compile_options(yaz0 PRIVATE -O2)
target_link_options(yaz0 PRIVATE ${SHARED_LINK_FLAGS})

# ---------------------------------------------------------------------------
# Embedded CPython (the official Android build), used only by the installer to
# cook the player's disc on the phone. It is built separately because the game
# layer compiles with -fshort-wchar, which Python's headers cannot take.
# ---------------------------------------------------------------------------
set(PY_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/python)
add_library(python_bridge STATIC ${ANDROID_SRC}/android_python.cpp)
target_include_directories(python_bridge PRIVATE ${PY_ROOT}/include/python3.14 ${PLATFORM}/include)
target_compile_options(python_bridge PRIVATE -O2 -fno-exceptions -fno-rtti)

# ---------------------------------------------------------------------------
# libgame.so: the game, the platform layer and vgx.
# ---------------------------------------------------------------------------
add_library(game SHARED
  $<TARGET_OBJECTS:decomp>
  ${PLATFORM_SRCS}
  ${ANDROID_SRC}/android_host.cpp
  ${ANDROID_SRC}/android_touch.cpp
  ${ANDROID_SRC}/android_install.cpp
  ${ANDROID_SRC}/android_disc.cpp
)
target_include_directories(game PRIVATE
  ${DECOMP_INCLUDES}
  ${PLATFORM}/vgx/src
  ${PLATFORM}/vgx/third_party
  ${PLATFORM}/src/xr
  ${ANDROID_SRC}
  ${GLUE_DIR}
)
target_compile_definitions(game PRIVATE ${PORT_DEFS})
target_compile_options(game PRIVATE ${PORT_GAME_FLAGS} $<$<COMPILE_LANGUAGE:CXX>:${PORT_CXX_FLAGS}>)
target_link_libraries(game PRIVATE vgx python_bridge ${PY_ROOT}/lib/libpython3.14.so android log EGL GLESv3 aaudio)
# -Bsymbolic: game code must bind to the port's operator new/delete, not the
# system C++ runtime's.
target_link_options(game PRIVATE ${SHARED_LINK_FLAGS} -Wl,-Bsymbolic -Wl,--gc-sections)

# ---------------------------------------------------------------------------
# libmain.so + libreserve.so (from the existing Android launcher)
# ---------------------------------------------------------------------------
set(GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)

add_library(main SHARED
  ${PLATFORM}/android/launcher.c
  ${GLUE_DIR}/android_native_app_glue.c
)
target_include_directories(main PRIVATE ${GLUE_DIR})
target_link_libraries(main PRIVATE android log dl)
target_link_options(main PRIVATE ${SHARED_LINK_FLAGS} -u ANativeActivity_onCreate)

add_library(reserve SHARED ${PLATFORM}/android/reserve.c)
target_link_libraries(reserve PRIVATE log)
target_link_options(reserve PRIVATE ${SHARED_LINK_FLAGS})
