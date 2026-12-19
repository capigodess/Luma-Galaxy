cmake_minimum_required(VERSION 3.24)
project(LumaGalaxy C CXX ASM_MASM)

# ---------------------------------------------------------------------------
# Windows port of the galaxy-vita decompilation.
#
# Everything below source/ is the game; the compiled result goes to build/.
# Toolchain: clang-cl (MSVC ABI) + lld-link + the MSVC 2022 runtime and STL.
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING "" FORCE)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(DECOMP ${ROOT}/decomp)
set(PLATFORM ${ROOT}/platform)
set(WINDOWS ${ROOT}/windows)
set(THIRD_PARTY ${ROOT}/third_party)

set(DECOMP_INCLUDES
  ${PLATFORM}/include
  ${DECOMP}/include
  ${DECOMP}/libs/JSystem/include
  ${DECOMP}/libs/RVL_SDK/include
  ${DECOMP}/libs/nw4r/include
  ${DECOMP}/libs/RVLFaceLib/include
  ${WINDOWS}/decomp_compat
)

# Warnings the decompilation trips over by design (CodeWarrior-era code).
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
  -Wno-nontrivial-memcall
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

set(PORT_COMMON_FLAGS
  /nologo
  /utf-8
  /W0
  -mcmodel=large
  -fno-strict-aliasing
  -fwrapv
  -ffp-contract=on
  -fno-builtin-wcslen
  -fms-extensions
  -ferror-limit=0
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
)

set(PORT_CXX_FLAGS /EHs-c- /GR- /D_HAS_EXCEPTIONS=0)
set(PORT_DEFS TARGET_PC=1 NDEBUG=1 VERSION=0 _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE
  GL_GLEXT_PROTOTYPES=1 EGL_EGLEXT_PROTOTYPES=1)

# ---------------------------------------------------------------------------
# Decompiled game sources
# ---------------------------------------------------------------------------
file(GLOB_RECURSE GAME_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/Game/*.cpp ${DECOMP}/src/Game/*.c)
file(GLOB_RECURSE JSYSTEM_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/JSystem/*.cpp)
file(GLOB_RECURSE NW4R_SRCS CONFIGURE_DEPENDS ${DECOMP}/src/nw4r/*.cpp)

# SDK libraries that are pure software and compile as-is.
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
target_compile_options(decomp PRIVATE
  ${PORT_COMMON_FLAGS}
  $<$<COMPILE_LANGUAGE:CXX>:${PORT_CXX_FLAGS}>
  "/FI${PLATFORM}/include/port/compat.h"
)

# ---------------------------------------------------------------------------
# Port platform layer
# ---------------------------------------------------------------------------
file(GLOB_RECURSE PLATFORM_SRCS CONFIGURE_DEPENDS
  ${PLATFORM}/src/*.c
  ${PLATFORM}/src/*.cpp)
# Vita/GXM-only renderer paths, and the Android OpenXR application.
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/vita_(frame|texture_cache|material_cache|shader_bundle|efb|game_worker|xfb)\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/vita_overlap\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/gx/gx_ram_texture\\.cpp$")
list(FILTER PLATFORM_SRCS EXCLUDE REGEX "/xr/xr_app\\.cpp$")

# ---------------------------------------------------------------------------
# vgx: the GLES2-class GX renderer (platform/vgx), on ANGLE over D3D11.
# ---------------------------------------------------------------------------
file(GLOB VGX_SRCS CONFIGURE_DEPENDS ${PLATFORM}/vgx/src/*.cpp)
list(FILTER VGX_SRCS EXCLUDE REGEX "/vgx_backend_null\\.cpp$")

add_library(vgx STATIC ${VGX_SRCS} ${WINDOWS}/src/win_vgx_host.cpp)
target_include_directories(vgx PRIVATE
  ${PLATFORM}/vgx/src
  ${PLATFORM}/vgx/third_party
  ${PLATFORM}/include
  ${WINDOWS}/include
  ${THIRD_PARTY}/angle/include
)
target_compile_definitions(vgx PRIVATE ${PORT_DEFS})
target_compile_options(vgx PRIVATE
  ${PORT_COMMON_FLAGS}
  ${PORT_CXX_FLAGS}
  "/FI${WINDOWS}/include/win_port.h"
)

# ---------------------------------------------------------------------------
# The game executable
# ---------------------------------------------------------------------------
# The stack-switch trampoline is MASM; it must not see the C++ compile options
# (ml64 rejects /utf-8, /W and friends), so it gets a target of its own.
add_library(win_stack OBJECT ${WINDOWS}/src/win_stack_x64.asm)

add_executable(LumaGalaxy WIN32
  $<TARGET_OBJECTS:decomp>
  $<TARGET_OBJECTS:win_stack>
  ${PLATFORM_SRCS}
  ${WINDOWS}/src/win_main.cpp
  ${WINDOWS}/src/win_launcher.cpp
  ${WINDOWS}/src/win_shims.cpp
  ${WINDOWS}/src/win_thread.cpp
)
target_include_directories(LumaGalaxy PRIVATE
  ${DECOMP_INCLUDES}
  ${PLATFORM}/vgx/src
  ${PLATFORM}/vgx/third_party
  ${WINDOWS}/include
  ${THIRD_PARTY}/angle/include
  ${THIRD_PARTY}/sdl2/include
)
target_compile_definitions(LumaGalaxy PRIVATE
  ${PORT_DEFS}
  PORT_PLATFORM_CODE=1
  PORT_GX_VGX=1
)
target_compile_options(LumaGalaxy PRIVATE
  ${PORT_COMMON_FLAGS}
  $<$<COMPILE_LANGUAGE:CXX>:${PORT_CXX_FLAGS}>
)
# Every platform source gets the POSIX shims and the port's compat layer
# force-included; win_main.cpp does not, because it talks to SDL and the
# Windows headers directly.
set_source_files_properties(${PLATFORM_SRCS} PROPERTIES
  COMPILE_OPTIONS "/FI${WINDOWS}/include/win_port.h;/FI${PLATFORM}/include/port/compat.h"
)

target_link_libraries(LumaGalaxy PRIVATE
  vgx
  ${THIRD_PARTY}/angle/lib/x64/libEGL.lib
  ${THIRD_PARTY}/angle/lib/x64/libGLESv2.lib
  ${THIRD_PARTY}/sdl2/lib/SDL2.lib
  user32 gdi32 shell32 ole32 oleaut32 uuid advapi32 winmm imm32 version setupapi dwmapi pdh psapi comdlg32
)

target_link_options(LumaGalaxy PRIVATE
  /SUBSYSTEM:WINDOWS
  /BASE:0x98000000
  /FIXED
  /DYNAMICBASE:NO
  /MANIFEST:NO
  /ERRORLIMIT:0
  # A link map next to the executable: crash.txt prints raw addresses (the
  # image is fixed at 0x98000000), and the map turns them into function names.
  /MAP:${ROOT}/../build/LumaGalaxy.map
  /MAPINFO:EXPORTS
  # COFF has no weak symbols: clang turns every __attribute__((weak)) reference
  # into a weak external with a per-function fallback, and lld-link rejects two
  # of those for the same name. /FORCE:MULTIPLE keeps the weak semantics we
  # rely on (a strong definition wins, otherwise the reference stays null).
  /FORCE:MULTIPLE
)

# The compiled result lives in build/ next to the DLLs and game data.
set_target_properties(LumaGalaxy PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${ROOT}/../build"
)
