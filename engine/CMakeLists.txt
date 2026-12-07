cmake_minimum_required(VERSION 3.20)
project(openamp_engine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(OPENAMP_NAM_SOURCE_DIR "$ENV{OPENAMP_NAM_SRC}" CACHE PATH "Path to NeuralAmpModelerCore sources (with submodules)")
set(OPENAMP_MARCH "" CACHE STRING "Optional -march value, e.g. x86-64-v3 or native (empty = toolchain default)")
option(OPENAMP_WITH_JACK "Build the JACK backend" ON)
option(OPENAMP_WITH_LV2 "Build LV2 hosting via lilv" ON)
option(OPENAMP_BUILD_TESTS "Build tests" ON)

if(NOT EXISTS "${OPENAMP_NAM_SOURCE_DIR}/NAM/dsp.h")
  message(FATAL_ERROR "NeuralAmpModelerCore not found. Set OPENAMP_NAM_SOURCE_DIR or OPENAMP_NAM_SRC (the nix devShell does this).")
endif()

find_package(PkgConfig REQUIRED)
# Plain header/library lookups (pkg-config files of sndfile/lilv list private
# codec/serd dependencies that are irrelevant for dynamic linking).
function(openamp_find_lib target header lib)
  find_path(${target}_INC ${header} PATH_SUFFIXES ${ARGN} REQUIRED)
  find_library(${target}_LIB ${lib} REQUIRED)
  add_library(${target} UNKNOWN IMPORTED)
  set_target_properties(${target} PROPERTIES IMPORTED_LOCATION ${${target}_LIB} INTERFACE_INCLUDE_DIRECTORIES ${${target}_INC})
endfunction()
openamp_find_lib(openamp::sndfile sndfile.h sndfile)
find_package(pffft CONFIG REQUIRED)  # exports PFFFT::PFFFT
find_package(Threads REQUIRED)

set(OPENAMP_OPT_FLAGS -O3 -fno-math-errno)
if(OPENAMP_MARCH)
  list(APPEND OPENAMP_OPT_FLAGS -march=${OPENAMP_MARCH})
endif()

# ---------------------------------------------------------------- NAM core (upstream + the A2 planar kernels, see nix/patches)
file(GLOB NAM_SOURCES "${OPENAMP_NAM_SOURCE_DIR}/NAM/*.cpp" "${OPENAMP_NAM_SOURCE_DIR}/NAM/*/*.cpp")
add_library(nam_core STATIC ${NAM_SOURCES})
target_include_directories(nam_core SYSTEM PUBLIC
  "${OPENAMP_NAM_SOURCE_DIR}"
  "${OPENAMP_NAM_SOURCE_DIR}/Dependencies/eigen"
  "${OPENAMP_NAM_SOURCE_DIR}/Dependencies/nlohmann"
  # Header-only Lanczos resampling container (src/dsp/model_resampler.h).
  "${OPENAMP_NAM_SOURCE_DIR}/Dependencies/AudioDSPTools")
# NAM_SAMPLE_FLOAT: process float buffers directly (the engine is float32 end to end).
target_compile_definitions(nam_core PUBLIC NAM_SAMPLE_FLOAT NAM_ENABLE_A2_FAST)
target_compile_options(nam_core PRIVATE ${OPENAMP_OPT_FLAGS} -w)
set_target_properties(nam_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------- engine library
add_library(openamp_core STATIC
  src/rt.cpp
  src/node.cpp
  src/audio_file.cpp
  src/dsp/convolver.cpp
  src/dsp/resample.cpp
  src/dsp/pitch.cpp
  src/nodes/basic_nodes.cpp
  src/nodes/nam_node.cpp
  src/nodes/ir_node.cpp
  src/nodes/delay_node.cpp
  src/nodes/tape_node.cpp
  src/nodes/pad_node.cpp
  src/instrument.cpp
  src/nodes/drive_node.cpp
  src/nodes/comp_node.cpp
  src/nodes/octave_node.cpp
  src/nodes/chorus_node.cpp
  src/nodes/ambient_node.cpp
  src/nodes/reverb_node.cpp
  src/node_factory.cpp
  src/graph.cpp
  src/engine.cpp
  src/control_server.cpp
  src/backend/virtual_backend.cpp
  src/backend/routing_memory.cpp
  src/offline.cpp
)
target_include_directories(openamp_core PUBLIC src)
# NAM registers architectures from static initialisers: keep every object.
target_link_libraries(openamp_core PUBLIC "$<LINK_LIBRARY:WHOLE_ARCHIVE,nam_core>" openamp::sndfile PFFFT::PFFFT Threads::Threads)
target_compile_options(openamp_core PRIVATE ${OPENAMP_OPT_FLAGS} -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(openamp_core PUBLIC OPENAMP_VERSION="${PROJECT_VERSION}")
# The octave block's per-band loops pick between two worked-out values instead
# of branching; the compiler only vectorises that (SSE / AVX / NEON) if it may
# assume float operations don't trap (no value changes: the engine never
# enables FP exceptions). No fused multiply-adds either, so its output is the
# same on every CPU (x86 with or without AVX2, ARM), bit for bit: fusing
# differently in the scalar and vector code made ARM drift on chords.
set_source_files_properties(src/nodes/octave_node.cpp PROPERTIES COMPILE_OPTIONS "-fno-trapping-math;-ffp-contract=off")

if(OPENAMP_WITH_LV2)
  openamp_find_lib(openamp::lilv lilv/lilv.h lilv-0 lilv-0)
  target_sources(openamp_core PRIVATE src/nodes/lv2_node.cpp)
  target_link_libraries(openamp_core PUBLIC openamp::lilv)
  target_compile_definitions(openamp_core PUBLIC OPENAMP_WITH_LV2=1)
endif()

if(OPENAMP_WITH_JACK)
  openamp_find_lib(openamp::jack jack/jack.h jack)
  target_sources(openamp_core PRIVATE src/backend/jack_backend.cpp)
  target_link_libraries(openamp_core PUBLIC openamp::jack)
  target_compile_definitions(openamp_core PUBLIC OPENAMP_WITH_JACK=1)
endif()

# Counting operator new/delete hook: lets the engine report (and tests assert) heap
# allocations made on the audio thread. Linked into every executable.
add_library(openamp_rt_alloc OBJECT src/rt_alloc.cpp)
target_include_directories(openamp_rt_alloc PRIVATE src)

function(openamp_exe name)
  add_executable(${name} ${ARGN} $<TARGET_OBJECTS:openamp_rt_alloc>)
  target_link_libraries(${name} PRIVATE openamp_core)
  target_compile_options(${name} PRIVATE ${OPENAMP_OPT_FLAGS} -Wall -Wextra -Wno-unused-parameter)
  install(TARGETS ${name} RUNTIME DESTINATION bin)
endfunction()

openamp_exe(openamp-engine src/app/engine_main.cpp)
openamp_exe(openamp-render src/app/render_main.cpp)
openamp_exe(openamp-bench src/app/bench_main.cpp)
openamp_exe(openamp-ctl src/app/ctl_main.cpp)

install(DIRECTORY graphs/ DESTINATION share/openamp/graphs)
install(FILES "${OPENAMP_NAM_SOURCE_DIR}/LICENSE" DESTINATION share/doc/openamp RENAME LICENSE.NeuralAmpModelerCore)

# ---------------------------------------------------------------- tests
if(OPENAMP_BUILD_TESTS)
  enable_testing()
  find_package(doctest CONFIG REQUIRED)
  add_executable(openamp-tests
    tests/main.cpp
    tests/test_rt.cpp
    tests/test_dsp.cpp
    tests/test_nodes.cpp
    tests/test_nam.cpp
    tests/test_graph.cpp
    tests/test_engine.cpp
    tests/test_control.cpp
    tests/test_lv2.cpp
    tests/test_stress.cpp
    tests/test_ambient.cpp
    tests/test_tuner.cpp
    tests/test_routing.cpp
    tests/test_tape.cpp
    tests/test_keys.cpp
    $<TARGET_OBJECTS:openamp_rt_alloc>)
  target_link_libraries(openamp-tests PRIVATE openamp_core doctest::doctest)
  target_compile_definitions(openamp-tests PRIVATE
    NAM_EXAMPLE_MODELS="${OPENAMP_NAM_SOURCE_DIR}/example_models"
    OPENAMP_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    OPENAMP_GRAPHS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/graphs")
  target_compile_options(openamp-tests PRIVATE ${OPENAMP_OPT_FLAGS})
  add_test(NAME unit COMMAND openamp-tests)
  add_test(NAME render-smoke
    COMMAND ${CMAKE_COMMAND} -DRENDER=$<TARGET_FILE:openamp-render> -DBENCH=$<TARGET_FILE:openamp-bench>
            -DGRAPHS=${CMAKE_CURRENT_SOURCE_DIR}/graphs -DMODELS=${OPENAMP_NAM_SOURCE_DIR}/example_models
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/smoke -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/render_smoke.cmake)
endif()
