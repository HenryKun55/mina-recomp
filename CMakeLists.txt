cmake_minimum_required(VERSION 3.20)
if(DEFINED ENV{VITASDK} AND CMAKE_TOOLCHAIN_FILE MATCHES "vita")
  set(VITA ON)
endif()
project(mina-recomp C)
if(VITA)
  include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
  set(VITA_APP_NAME "Mina the Hollower")
  set(VITA_TITLEID "MINA00001")
  set(VITA_VERSION "00.01")
  # ATTRIBUTE2=12: the extended memory mode (about 109 MiB more main memory)
  set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(MINA_EXE "${CMAKE_SOURCE_DIR}/gamedata/app/Contents/MacOS/MinaTheHollower" CACHE FILEPATH
    "The game's executable (MinaTheHollower inside the .app)")
if(NOT EXISTS "${MINA_EXE}")
  message(FATAL_ERROR "Game executable not found: ${MINA_EXE} (link your install at gamedata/app)")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# ---- generated code -------------------------------------------------------
set(GEN_DIR "${CMAKE_BINARY_DIR}/gen")
set(GEN_INPUTS
  ${CMAKE_SOURCE_DIR}/tools/recomp/gen.py
  ${CMAKE_SOURCE_DIR}/tools/recomp/a64.py
  ${CMAKE_SOURCE_DIR}/tools/recomp/simd.py
  ${CMAKE_SOURCE_DIR}/tools/analysis/macho.py
  ${CMAKE_SOURCE_DIR}/runtime/natives.txt
  ${CMAKE_SOURCE_DIR}/runtime/natives_probe.txt
  ${CMAKE_SOURCE_DIR}/runtime/timed.txt
  ${CMAKE_SOURCE_DIR}/runtime/hot.txt
  ${CMAKE_SOURCE_DIR}/runtime/memtrace.txt
  ${CMAKE_SOURCE_DIR}/runtime/hooks.txt
  ${MINA_EXE})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${GEN_INPUTS})
# MINA_PROFILE: every recompiled function records its index while it runs, for
# the sampling profiler (runtime/src/profile.c, MINA_PROFILE=1 at run time)
option(MINA_PROFILE "build with the sampling profiler's function marks" OFF)
set(MINA_GEN_PROFILE "")
if(MINA_PROFILE)
  set(MINA_GEN_PROFILE --profile)
  add_compile_definitions(MINA_PROFILE=1)
endif()
# MINA_MEMTRACE: the game thread's loads and stores recorded by segment (runtime/src/memtrace.c,
# runtime/memtrace.txt; MINA_MEMTRACE=first,every,last at run time)
option(MINA_MEMTRACE "build with the memory trace" OFF)
option(MINA_FASTMEM_AB "memcpy/memmove/memcmp/memset before and now by turns (runtime/src/fastmem.c)" OFF)
option(MINA_MEMSTAT "memcpy, memmove and memset counted by caller (runtime/src/memstat.c)" OFF)
set(MINA_GEN_MEMTRACE "")
if(MINA_MEMTRACE)
  set(MINA_GEN_MEMTRACE --memtrace ${CMAKE_SOURCE_DIR}/runtime/memtrace.txt)
  add_compile_definitions(MINA_MEMTRACE=1)
endif()
# MINA_PROBE: a few of the game's functions passed through natives that count their guest
# instructions (runtime/natives_probe.txt; MINA_PROBE=1 / MINA_ENEMY_STATS=1 at run time, Vita3K-icount)
option(MINA_PROBE "build with the instruction-counting probes" OFF)
set(MINA_GEN_PROBE "")
if(MINA_PROBE)
  set(MINA_GEN_PROBE --natives ${CMAKE_SOURCE_DIR}/runtime/natives_probe.txt)
  add_compile_definitions(MINA_PROBE=1)
endif()
# MINA_HOT: functions that never ran in the profiles (not in runtime/hot.txt) compiled for size, apart
option(MINA_HOT "separate the code that runs from the rest (runtime/hot.txt)" ${VITA})
set(MINA_GEN_HOT "")
if(MINA_HOT)
  set(MINA_GEN_HOT --hot ${CMAKE_SOURCE_DIR}/runtime/hot.txt)
endif()
# MINA_JTAB: the game's jump tables switched on the target's index (a table) instead of its address
# (a tree of 64-bit compares); off: the generated code as before
option(MINA_JTAB "jump tables by index in the generated code" OFF)
set(MINA_GEN_JTAB "")
if(MINA_JTAB)
  set(MINA_GEN_JTAB --jtab)
endif()
execute_process(
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/recomp/gen.py ${MINA_EXE} ${GEN_DIR}
          --natives ${CMAKE_SOURCE_DIR}/runtime/natives.txt --timed ${CMAKE_SOURCE_DIR}/runtime/timed.txt
          --hooks ${CMAKE_SOURCE_DIR}/runtime/hooks.txt
          ${MINA_GEN_PROFILE} ${MINA_GEN_HOT} ${MINA_GEN_MEMTRACE} ${MINA_GEN_JTAB} ${MINA_GEN_PROBE}
  RESULT_VARIABLE GEN_RESULT)
if(NOT GEN_RESULT EQUAL 0)
  message(FATAL_ERROR "recompilation failed")
endif()
file(STRINGS "${GEN_DIR}/files.txt" GEN_FILES)

# Shaders: the game's metallibs translated to GLSL (needs llvm-dis: brew install llvm)
get_filename_component(MINA_DATA "${MINA_EXE}/../../Resources/data" ABSOLUTE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/tools/shaders/air2glsl.py ${MINA_DATA}/shaders.pak.yc)
if(VITA)
  set(MINA_SHADER_DIALECT --cg)      # vitaGL compiles CG
endif()
execute_process(
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/shaders/air2glsl.py
          ${MINA_DATA}/shaders.pak.yc ${GEN_DIR}/shaders.c ${MINA_SHADER_DIALECT}
  RESULT_VARIABLE SHADER_RESULT)
if(NOT SHADER_RESULT EQUAL 0)
  message(FATAL_ERROR "shader translation failed")
endif()
list(TRANSFORM GEN_FILES PREPEND "${GEN_DIR}/")

if(VITA)
  # Cortex-A9: no FMA (fused multiply-add rounds once more), NEON for the vector helpers
  set(MINA_ARCH_FLAGS -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -O2)
  # no debug info for the generated code: GCC's var-tracking is superlinear on
  # the biggest recompiled functions (it took half the build time)
  # -O3: 2% less game-thread time on the ship's deck than -O2 (Vita3K at the console's speed)
  set(MINA_GEN_FLAGS -g0 -fno-var-tracking -fno-var-tracking-assignments -O3)
  set(MINA_DEFS MINA_FAST_FMA)
  option(MINA_VITA_NULL_GL "Vita build without a renderer (game logic only)" ON)
  set(MINA_RUNTIME_DEFS)
  if(MINA_VITA_NULL_GL)
    list(APPEND MINA_RUNTIME_DEFS MINA_NULL_GL)
  endif()
else()
  set(MINA_ARCH_FLAGS)
  set(MINA_GEN_FLAGS)
  set(MINA_DEFS)
  set(MINA_RUNTIME_DEFS)
endif()

add_library(mina_gen OBJECT ${GEN_FILES} ${GEN_DIR}/tables.c)
target_include_directories(mina_gen PRIVATE runtime/include ${GEN_DIR})
target_compile_definitions(mina_gen PRIVATE ${MINA_DEFS})
target_compile_options(mina_gen PRIVATE ${MINA_ARCH_FLAGS} ${MINA_GEN_FLAGS} -ffp-contract=off -fno-strict-aliasing
  -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)
# MINA_LTO: the recompiled functions inlined across files at link time (a call
# to a small one then costs no context stores and reloads)
option(MINA_LTO "link-time optimization of the recompiled code" OFF)
# MINA_GEN_EXTRA: more compiler options for the recompiled code (experiments)
set(MINA_GEN_EXTRA "" CACHE STRING "extra compile options for the recompiled code")
if(MINA_GEN_EXTRA)
  separate_arguments(MINA_GEN_EXTRA_LIST UNIX_COMMAND "${MINA_GEN_EXTRA}")
  target_compile_options(mina_gen PRIVATE ${MINA_GEN_EXTRA_LIST})
endif()
if(MINA_LTO)
  target_compile_options(mina_gen PRIVATE -flto=auto)
endif()

# ---- runtime ----------------------------------------------------------------
file(GLOB RUNTIME_SOURCES runtime/src/*.c)
# the game's hot code ported to C (runtime/src/game.c): worth the bigger build
set_source_files_properties(runtime/src/game.c PROPERTIES COMPILE_OPTIONS "-O3")
# PhysicsManager::Update: the recompiled function's copy (as the generated code is compiled)
set_source_files_properties(runtime/src/physupd.c PROPERTIES COMPILE_OPTIONS
  "-O3;-g0;-fno-var-tracking;-fno-var-tracking-assignments;-Wno-unused-label;-Wno-unused-variable;-Wno-unused-but-set-variable")
# ycRenderCmdList::Execute: the generated function with a loop added (as the generated code is compiled)
set_source_files_properties(runtime/src/execute.c PROPERTIES COMPILE_OPTIONS
  "-O3;-g0;-fno-var-tracking;-fno-var-tracking-assignments;-Wno-unused-label;-Wno-unused-variable;-Wno-unused-but-set-variable")
set_source_files_properties(runtime/src/tower.c PROPERTIES COMPILE_OPTIONS "-O3")
set_source_files_properties(runtime/src/anim.c PROPERTIES COMPILE_OPTIONS "-O3")
set_source_files_properties(runtime/src/props.c PROPERTIES COMPILE_OPTIONS "-O3")
if(MINA_MEMTRACE AND VITA)
  # the traced accesses' branches: Thumb's conditional branches no longer reach in the biggest functions
  target_compile_options(mina_gen PRIVATE -marm)
  set_property(SOURCE runtime/src/physupd.c APPEND PROPERTY COMPILE_OPTIONS -marm)
endif()
add_executable(mina ${RUNTIME_SOURCES} ${GEN_DIR}/shaders.c $<TARGET_OBJECTS:mina_gen>)
target_include_directories(mina PRIVATE runtime/include ${GEN_DIR})
target_compile_definitions(mina PRIVATE ${MINA_DEFS} ${MINA_RUNTIME_DEFS})
target_compile_options(mina PRIVATE ${MINA_ARCH_FLAGS} -ffp-contract=off -fno-strict-aliasing -Wall -Wno-unused-function)

if(VITA)
  # vitaGL: our build (tools/build_vitagl.sh: deps/vitaGL/libvitaGL.a) when it
  # exists; the SDK's skips error handling and crashes on this game's draws
  if(EXISTS "${CMAKE_SOURCE_DIR}/deps/vitaGL/libvitaGL.a")
    set(MINA_VITAGL_DEFAULT "${CMAKE_SOURCE_DIR}/deps/vitaGL/libvitaGL.a")
    # its own header (our patches add to it; the SDK may have none)
    target_include_directories(mina BEFORE PRIVATE "${CMAKE_SOURCE_DIR}/deps/vitaGL/source")
  else()
    set(MINA_VITAGL_DEFAULT "vitaGL")
    message(WARNING "deps/vitaGL/libvitaGL.a not found: linking the SDK's vitaGL (run tools/build_vitagl.sh)")
  endif()
  set(MINA_VITAGL_LIB "${MINA_VITAGL_DEFAULT}" CACHE STRING "vitaGL library to link (name or path)")
  # MINA_GXD (runtime/src/gxd.c): vitaGL's sceGxm setters that repeat what the context holds left
  # out; its archive linked with those references renamed to gxd_* (runtime/gxd.syms)
  option(MINA_GXD "vitaGL's redundant sceGxm setters left out (runtime/src/gxd.c)" ON)
  # MINA_PACK (with MINA_GXD; runtime/vitagl/packed-stream.patch, its runtime in gxd.c): vitaGL's
  # custom_shaders.c patched in a copy (build/vitagl/) and built with tools/build_vitagl.sh's flags
  # (unpatched, that build's custom_shaders.o, instruction for instruction), put in a copy of the
  # archive in place of its own; deps/vitaGL is left as it is. The patches, in order: the packed
  # stream, MINA_VGLCOUNT's marks (runtime/src/scenelog.c), glDrawElements'
  # vertex program memo (runtime/src/gxd.c has its runtime)
  option(MINA_PACK "vitaGL's packed attributes through one vertex stream (runtime/vitagl/packed-stream.patch)" ON)
  set(VGL_DIR ${CMAKE_SOURCE_DIR}/deps/vitaGL)
  if(MINA_GXD AND MINA_PACK AND EXISTS "${VGL_DIR}/source/custom_shaders.c" AND EXISTS "${MINA_VITAGL_LIB}")
    set(PACK_DIR ${CMAKE_BINARY_DIR}/vitagl)
    set(PACK_LIB ${CMAKE_BINARY_DIR}/libvitaGL-pack.a)
    add_custom_command(OUTPUT ${PACK_LIB}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${PACK_DIR}/source
      COMMAND ${CMAKE_COMMAND} -E copy ${VGL_DIR}/source/custom_shaders.c ${PACK_DIR}/source/custom_shaders.c
      COMMAND patch -s -p1 -d ${PACK_DIR} -i ${CMAKE_SOURCE_DIR}/runtime/vitagl/packed-stream.patch
      COMMAND patch -s -p1 -d ${PACK_DIR} -i ${CMAKE_SOURCE_DIR}/runtime/vitagl/vglcount-marks.patch
      COMMAND patch -s -p1 -d ${PACK_DIR} -i ${CMAKE_SOURCE_DIR}/runtime/vitagl/vprog-memo.patch
      COMMAND patch -s -p1 -d ${PACK_DIR} -i ${CMAKE_SOURCE_DIR}/runtime/vitagl/vbo-offset.patch
      COMMAND patch -s -p1 -d ${PACK_DIR} -i ${CMAKE_SOURCE_DIR}/runtime/vitagl/uniform-marks.patch
      COMMAND ${CMAKE_C_COMPILER} -g -O3 -ffast-math -mtune=cortex-a9 -mfpu=neon -Wno-incompatible-pointer-types
              -Wno-stringop-overflow -mfp16-format=ieee "-DVGL_GIT_HASH=\"464876a\"" -I${VGL_DIR}/source
              -DSKIP_SPLASHSCREEN -DDISABLE_CLIB -DHAVE_SHARK_LOG -DLOG_ERRORS -DSTORE_DEPTH_STENCIL -DHAVE_SHADER_CACHE
              -c -o ${PACK_DIR}/custom_shaders.o ${PACK_DIR}/source/custom_shaders.c
      COMMAND ${CMAKE_COMMAND} -E copy ${MINA_VITAGL_LIB} ${PACK_LIB}
      COMMAND ${CMAKE_AR} r ${PACK_LIB} ${PACK_DIR}/custom_shaders.o
      DEPENDS ${MINA_VITAGL_LIB} ${VGL_DIR}/source/custom_shaders.c ${CMAKE_SOURCE_DIR}/runtime/vitagl/packed-stream.patch
              ${CMAKE_SOURCE_DIR}/runtime/vitagl/vglcount-marks.patch
              ${CMAKE_SOURCE_DIR}/runtime/vitagl/vprog-memo.patch
              ${CMAKE_SOURCE_DIR}/runtime/vitagl/vbo-offset.patch
              ${CMAKE_SOURCE_DIR}/runtime/vitagl/uniform-marks.patch)
    set(GXD_IN ${PACK_LIB})
  else()
    set(GXD_IN ${MINA_VITAGL_LIB})
  endif()
  if(MINA_GXD AND EXISTS "${MINA_VITAGL_LIB}")
    set(GXD_LIB ${CMAKE_BINARY_DIR}/libvitaGL-gxd.a)
    add_custom_command(OUTPUT ${GXD_LIB}
      COMMAND ${CMAKE_OBJCOPY} --redefine-syms=${CMAKE_SOURCE_DIR}/runtime/gxd.syms
              ${GXD_IN} ${GXD_LIB}
      DEPENDS ${GXD_IN} ${CMAKE_SOURCE_DIR}/runtime/gxd.syms)
    add_custom_target(vitagl_gxd DEPENDS ${GXD_LIB})
    add_dependencies(mina vitagl_gxd)
    set(MINA_VITAGL_LINK ${GXD_LIB})
    target_compile_definitions(mina PRIVATE MINA_GXD=1)
    # our own uploads change what a texture holds: what gxd.c remembers of textures forgotten
    target_link_options(mina PRIVATE -Wl,--wrap=glTexSubImage2D
      -Wl,--wrap=glTexImage2D -Wl,--wrap=glCompressedTexImage2D -Wl,--wrap=glGenerateMipmap
      -Wl,--wrap=glDeleteTextures)
  else()
    set(MINA_VITAGL_LINK ${MINA_VITAGL_LIB})
  endif()
  target_include_directories(mina PRIVATE "$ENV{VITASDK}/arm-vita-eabi/include/SDL2")
  target_link_libraries(mina PRIVATE
    SDL2 ${MINA_VITAGL_LINK} vitashark SceShaccCgExt mathneon taihen_stub
    SceShaccCg_stub SceKernelDmacMgr_stub SceCtrl_stub SceTouch_stub SceHid_stub SceMotion_stub
    SceAudio_stub SceAudioIn_stub SceDisplay_stub SceGxm_stub SceCommonDialog_stub SceSysmodule_stub
    ScePower_stub SceAppMgr_stub SceAppUtil_stub SceIme_stub SceLibKernel_stub SceProcessmgr_stub
    SceIofilemgr_stub stdc++ pthread m c)
  # scripted pad input (MINA_INPUT "vita:<button>") joins the real pad's (runtime/src/sdl.c)
  # room after the code for vita-elf-create's SCE data (4 KiB+): without it the link fails when
  # the code happens to end just short of a 64 KiB boundary ("segment 1 overlaps")
  target_link_options(mina PRIVATE -Wl,--wrap=sceCtrlPeekBufferPositive2 -Wl,--defsym=__sce_headroom=0x2000
    -Wl,--wrap=abort)
  # the renderer's and the game thread's reent and pthread_t kept (runtime/src/threads.c)
  target_link_options(mina PRIVATE -Wl,--wrap=__getreent -Wl,--wrap=pthread_self)
  # MINA_FASTMEM_AB (runtime/src/fastmem.c): the copies before and now by turns of 32 frames
  if(MINA_FASTMEM_AB)
    set_property(SOURCE runtime/src/fastmem.c runtime/src/metal_enc.c APPEND PROPERTY COMPILE_DEFINITIONS MINA_FASTMEM_AB=1)
  endif()
  # MINA_MEMSTAT (runtime/src/memstat.c): memcpy, memmove and memset counted by caller
  if(MINA_MEMSTAT)
    set_source_files_properties(runtime/src/memstat.c PROPERTIES COMPILE_DEFINITIONS MINA_MEMSTAT=1)
    target_link_options(mina PRIVATE -Wl,--wrap=memcpy -Wl,--wrap=memmove -Wl,--wrap=memset)
  endif()
  # MINA_HLECOUNT (runtime/src/hlecount.c, a measurement): the calls into the system's libraries
  # counted per thread (runtime/hlecount.txt: the import stubs wrapped)
  option(MINA_HLECOUNT "count the renderer's and game thread's import calls" OFF)
  if(MINA_HLECOUNT)
    file(STRINGS ${CMAKE_SOURCE_DIR}/runtime/hlecount.txt HLE_LINES REGEX "^sce")
    set(HLE_H "")
    set(HLE_I 0)
    foreach(l ${HLE_LINES})
      string(REGEX MATCH "^[A-Za-z0-9_]+" n "${l}")
      if(l MATCHES " t$")
        string(APPEND HLE_H "HLE_T(${HLE_I}, ${n})\n")
      else()
        string(APPEND HLE_H "HLE(${HLE_I}, ${n})\n")
      endif()
      target_link_options(mina PRIVATE -Wl,--wrap=${n})
      math(EXPR HLE_I "${HLE_I} + 1")
    endforeach()
    file(WRITE ${GEN_DIR}/hlecount_list.h "${HLE_H}")
    target_link_options(mina PRIVATE -Wl,--wrap=free -Wl,--wrap=vitasdk_get_tls_data
      -Wl,--wrap=vitasdk_get_pthread_data -Wl,--wrap=pthread_getspecific
      -Wl,--wrap=getenv -Wl,--wrap=snprintf)
    set_source_files_properties(runtime/src/hlecount.c PROPERTIES COMPILE_OPTIONS "-marm"
      COMPILE_DEFINITIONS MINA_HLECOUNT=1)
  endif()
  # MINA_SCENELOG (runtime/src/scenelog.c): the GXM scenes our GL calls make
  target_link_options(mina PRIVATE -Wl,--wrap=glBindFramebuffer -Wl,--wrap=glViewport -Wl,--wrap=vglRestartScene
    -Wl,--wrap=glDrawArrays -Wl,--wrap=glDrawElements -Wl,--wrap=glDrawArraysInstanced
    -Wl,--wrap=glDrawElementsInstanced -Wl,--wrap=glClear)
  if(MINA_LTO)
    target_link_options(mina PRIVATE -flto=auto ${MINA_ARCH_FLAGS} -ffp-contract=off -fno-strict-aliasing)
  endif()
  vita_create_self(eboot.bin mina UNSAFE)
  # bubble art (tools/vita/make_art.py, from your copy of the game) when it is there
  set(MINA_ART "${CMAKE_SOURCE_DIR}/deps/art/sce_sys")
  set(MINA_VPK_FILES)
  if(EXISTS "${MINA_ART}/icon0.png")
    foreach(f icon0.png pic0.png livearea/contents/bg.png livearea/contents/startup.png
              livearea/contents/template.xml)
      list(APPEND MINA_VPK_FILES FILE "${MINA_ART}/${f}" "sce_sys/${f}")
    endforeach()
  else()
    message(WARNING "no bubble art: run tools/vita/make_art.py (the VPK gets the SDK's placeholder icon)")
  endif()
  # the shaders a run through the game compiled (tools/vita/pull_shader_cache.sh): the first run compiles none
  file(GLOB_RECURSE MINA_SHADER_CACHE RELATIVE "${CMAKE_SOURCE_DIR}/deps/shader_cache"
       "${CMAKE_SOURCE_DIR}/deps/shader_cache/*.gxp")
  foreach(f ${MINA_SHADER_CACHE})
    list(APPEND MINA_VPK_FILES FILE "${CMAKE_SOURCE_DIR}/deps/shader_cache/${f}" "shader_cache/${f}")
  endforeach()
  vita_create_vpk(mina.vpk ${VITA_TITLEID} eboot.bin VERSION ${VITA_VERSION} NAME "${VITA_APP_NAME}"
                  ${MINA_VPK_FILES})
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
  target_link_libraries(mina PRIVATE PkgConfig::SDL2 m pthread)
  if(APPLE)
    target_link_libraries(mina PRIVATE "-framework OpenGL")
  endif()
endif()
