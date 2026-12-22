cmake_minimum_required(VERSION 3.20)
project(NFSU2Recompiled C CXX)

# Windows bring-up host: 32-bit, MSVC (native32's bridge is MSVC x86 inline asm).
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Build with MSVC x86 (source scripts/vsenv.sh x86; cmake -G Ninja)")
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout (with patches/pcrecomp applied)")
set(GEN_DIR "${CMAKE_SOURCE_DIR}/src/recomp/gen")
set(NFS_GEN_OPT "/O2" CACHE STRING "optimisation for the generated C (/O2: +17% race fps over /O1, measured 2026-12-21)")
set(NFS_GEN_HEAVY_OPT "/O1" CACHE STRING "optimisation for the very large generated TUs")
set(NFS_GEN_HEAVY_LINES 300000 CACHE STRING "a generated TU with more lines than this is 'heavy'")

file(GLOB GEN_SOURCES "${GEN_DIR}/recomp_*.c")
if(NOT GEN_SOURCES)
  message(FATAL_ERROR "No generated code in ${GEN_DIR}: run scripts/run_lift.py lift first")
endif()

set(RT "${PCRECOMP}/runtime")
# The x87 stack as a sliding window (+23% race fps), the guest registers in locals and guest memory not volatile
# (+12%; MSVC does no type-based alias analysis, and the Android build has used both since its difftest validation).
# Measured 2026-12-21, docs/PERFORMANCE_2026_12_21.md. Every unit must agree on RECOMP_X87_WINDOW.
set(NFS_EXTRA_DEFS "RECOMP_X87_WINDOW;RECOMP_LOCAL_REGS;RECOMP_MEM_QUAL=" CACHE STRING "extra compile definitions for generated code and runtime")
# NFS_NATIVE_RANGE_AID: every lifted function checks at entry whether NFSU2_NATIVE_RANGE sends it to the original
# machine code (a bisection aid, docs/HYBRID.md). The check costs on each of the frame's calls: off unless asked for.
# NFS_NARROW_GATE: narrowed calls (run_lift.py --effects) switchable at run time, NFSU2_NARROW=lo-hi and
# NFSU2_NARROW_RET=0 (a bisection aid for a wrong call_effects entry; costs a compare per call).
option(NFS_NARROW_GATE "narrowed calls switchable at run time (bisection aid)" OFF)
option(NFS_NATIVE_RANGE_AID "lifted functions honour NFSU2_NATIVE_RANGE (bisection aid; costs a check per call)" OFF)
# (RECOMP_ICALL_CACHE, a per-site cache in every indirect call: measured no faster on 2026-12-21, so not defined)
set(COMMON_DEFS RECOMP_FLAT_MEMORY RECOMP_STRICT_ICALL _CRT_SECURE_NO_WARNINGS ${NFS_EXTRA_DEFS})
if(NFS_NARROW_GATE)
  list(APPEND COMMON_DEFS RECOMP_NARROW_GATE)
endif()
if(NFS_NATIVE_RANGE_AID)
  list(APPEND COMMON_DEFS RECOMP_NATIVE_RANGE)
endif()
set(COMMON_INC "${RT}/recomp32" "${RT}/native32" "${RT}/hybrid" "${CMAKE_SOURCE_DIR}/src/runtime"
               "${CMAKE_SOURCE_DIR}/src/platform" "${GEN_DIR}")

# ---- generated code ----
add_library(nfs_gen OBJECT ${GEN_SOURCES})
target_compile_definitions(nfs_gen PRIVATE ${COMMON_DEFS})
target_include_directories(nfs_gen PRIVATE ${COMMON_INC})
target_compile_options(nfs_gen PRIVATE /w /bigobj /GS- /fp:precise)
foreach(src ${GEN_SOURCES})
  file(STRINGS "${src}" _lines)
  list(LENGTH _lines _n)
  if(_n GREATER NFS_GEN_HEAVY_LINES)
    set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "${NFS_GEN_HEAVY_OPT}")
  else()
    set_source_files_properties("${src}" PROPERTIES COMPILE_OPTIONS "${NFS_GEN_OPT}")
  endif()
endforeach()
# The functions a profile found hot (run_lift.py --hot) are in recomp_hot.c. That one file can have whole-program
# and profile-guided optimisation; the other 455 MB cannot (one LTCG link of all of it needs more memory than the
# machine has). NFS_HOT_PGO: OFF; GL (/GL + /LTCG); INSTRUMENT (a build that writes a profile when it runs: put
# pgort140.dll beside the exe, run a race, quit); OPTIMIZE (uses NFS_HOT_PGD, the merged profile).
set(NFS_HOT_PGO "OFF" CACHE STRING "OFF, GL, INSTRUMENT or OPTIMIZE: whole-program/profile-guided optimisation of recomp_hot.c")
set(NFS_HOT_PGD "${CMAKE_BINARY_DIR}/NFSU2-Recompiled.pgd" CACHE FILEPATH "the profile database for NFS_HOT_PGO")
if(EXISTS "${GEN_DIR}/recomp_hot.c" AND NOT NFS_HOT_PGO STREQUAL "OFF")
  set_source_files_properties("${GEN_DIR}/recomp_hot.c" PROPERTIES COMPILE_OPTIONS "${NFS_GEN_OPT};/GL")
endif()

# ---- host ----
add_executable(NFSU2-Recompiled
  src/host/main.c
  src/host/profiler.c
  src/runtime/nfs_runtime.c
  src/runtime/overrides.c src/runtime/widescreen.c src/runtime/resolutions.c src/runtime/gpu_time.c
  src/runtime/post_fx.cpp src/runtime/fe_pad_nav.c
  src/runtime/widescreen.c
  src/runtime/d3d9_trace.c
  src/runtime/perf.c
  src/runtime/audio_watch.c
  src/runtime/dinput_trace.c
  src/runtime/native_range.c
  src/runtime/stream.c
  src/runtime/sdl_pad.c
  src/runtime/guide_block.c
  src/runtime/audio_focus.c
  src/ui/settings.c
  src/ui/menu.cpp
  src/ui/option_rows.cpp
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/imgui_demo.cpp
  third_party/imgui/backends/imgui_impl_dx9.cpp
  ${RT}/hybrid/hybrid.c
  src/shims/win32_shims.c
  src/platform/nfs_log.c
  ${RT}/native32/native32.c
  ${RT}/recomp32/image_loader.c
  ${RT}/recomp32/recomp_trace.c
  $<TARGET_OBJECTS:nfs_gen>)
# SPEED2.EXE build the generated code was lifted from (scripts/run_lift.py reads
# the same NFSU2_EXE_BUILD environment variable). Empty = the documented build.
set(NFSU2_EXE_BUILD "$ENV{NFSU2_EXE_BUILD}" CACHE STRING "SPEED2.EXE build of the lifted code (empty or f4bb0d99)")
if(NFSU2_EXE_BUILD STREQUAL "f4bb0d99")
  set(EXE_BUILD_DEFS NFSU2_EXE_F4BB0D99)
elseif(NOT NFSU2_EXE_BUILD STREQUAL "")
  message(FATAL_ERROR "Unknown NFSU2_EXE_BUILD '${NFSU2_EXE_BUILD}': add config/hooks-<build>.txt and its table in src/runtime/widescreen.c")
endif()
target_compile_definitions(NFSU2-Recompiled PRIVATE ${COMMON_DEFS} ${EXE_BUILD_DEFS})
target_include_directories(NFSU2-Recompiled PRIVATE ${COMMON_INC} "${CMAKE_SOURCE_DIR}/third_party/myscreen"
  "${CMAKE_SOURCE_DIR}/src/ui" "${CMAKE_SOURCE_DIR}/third_party/imgui")
target_compile_options(NFSU2-Recompiled PRIVATE /W3 /Zi)
set_source_files_properties(src/host/main.c src/runtime/nfs_runtime.c src/runtime/overrides.c src/runtime/widescreen.c
  src/runtime/resolutions.c src/runtime/fe_pad_nav.c src/shims/win32_shims.c src/platform/nfs_log.c PROPERTIES COMPILE_OPTIONS /O2)
set_source_files_properties(src/ui/menu.cpp src/ui/option_rows.cpp src/runtime/post_fx.cpp third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
  third_party/imgui/imgui_demo.cpp third_party/imgui/backends/imgui_impl_dx9.cpp PROPERTIES COMPILE_OPTIONS "/O2;/EHsc")
# Base away from the guest image (0x400000-0x932000), no ASLR for a stable
# layout, a large stack because every guest call is a host call.
target_link_options(NFSU2-Recompiled PRIVATE
  /BASE:0x60000000 /DYNAMICBASE:NO /LARGEADDRESSAWARE /STACK:0x100000
  /DEBUG /SUBSYSTEM:CONSOLE /INCREMENTAL:NO)
if(NFS_HOT_PGO STREQUAL "GL")
  target_link_options(NFSU2-Recompiled PRIVATE /LTCG)
elseif(NFS_HOT_PGO STREQUAL "INSTRUMENT")
  target_link_options(NFSU2-Recompiled PRIVATE /LTCG /GENPROFILE:PGD=${NFS_HOT_PGD})
elseif(NFS_HOT_PGO STREQUAL "OPTIMIZE")
  target_link_options(NFSU2-Recompiled PRIVATE /LTCG /USEPROFILE:PGD=${NFS_HOT_PGD})
endif()
target_link_libraries(NFSU2-Recompiled PRIVATE kernel32 user32 winmm dbghelp winhttp d3d9 ole32 advapi32 shell32)
# the menu's font (Baloo 2, OFL) beside the exe: fonts\Baloo2-SemiBold.ttf
add_custom_command(TARGET NFSU2-Recompiled POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:NFSU2-Recompiled>/fonts"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/third_party/fonts/Baloo2/Baloo2-SemiBold.ttf"
          "${CMAKE_SOURCE_DIR}/third_party/fonts/Baloo2/OFL.txt" "$<TARGET_FILE_DIR:NFSU2-Recompiled>/fonts/")

# SDL3.dll (32-bit) beside the exe: src/runtime/sdl_pad.c loads it at run time to read controllers
# DirectInput cannot (the Switch Pro Controller over USB, for one). The official release build is
# downloaded once, checked against its published SHA-256; without it the game still runs and reads
# controllers through DirectInput alone. -DNFSU2_SDL3_DLL=<path> uses a copy already on disk.
set(NFSU2_SDL3_VERSION 3.4.22)
set(NFSU2_SDL3_SHA256 e6b549abf20568a9c841fe75bc8a44452620ce1d464707de344a9a7de1d9828b)
set(NFSU2_SDL3_DLL "" CACHE FILEPATH "SDL3.dll (32-bit) to put beside the exe; empty = download the release")
if(NOT NFSU2_SDL3_DLL)
  set(_sdl_zip "${CMAKE_BINARY_DIR}/_deps/SDL3-${NFSU2_SDL3_VERSION}-win32-x86.zip")
  set(_sdl_dir "${CMAKE_BINARY_DIR}/_deps/SDL3-${NFSU2_SDL3_VERSION}-win32-x86")
  if(NOT EXISTS "${_sdl_dir}/SDL3.dll")
    file(DOWNLOAD "https://github.com/libsdl-org/SDL/releases/download/release-${NFSU2_SDL3_VERSION}/SDL3-${NFSU2_SDL3_VERSION}-win32-x86.zip"
      "${_sdl_zip}" EXPECTED_HASH SHA256=${NFSU2_SDL3_SHA256} STATUS _sdl_status TLS_VERIFY ON)
    list(GET _sdl_status 0 _sdl_code)
    if(_sdl_code EQUAL 0)
      file(ARCHIVE_EXTRACT INPUT "${_sdl_zip}" DESTINATION "${_sdl_dir}")
    else()
      message(WARNING "SDL3 ${NFSU2_SDL3_VERSION} could not be downloaded (${_sdl_status}): no SDL3.dll beside the exe, controllers through DirectInput only")
    endif()
  endif()
  if(EXISTS "${_sdl_dir}/SDL3.dll")
    set(NFSU2_SDL3_DLL "${_sdl_dir}/SDL3.dll")
  endif()
endif()
if(NFSU2_SDL3_DLL)
  add_custom_command(TARGET NFSU2-Recompiled POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${NFSU2_SDL3_DLL}" "$<TARGET_FILE_DIR:NFSU2-Recompiled>/SDL3.dll")
endif()
