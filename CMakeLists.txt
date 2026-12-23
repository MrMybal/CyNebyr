cmake_minimum_required(VERSION 3.24)
project(CyNebyr VERSION 2.0.2 LANGUAGES CXX)

# CyNebyr — GPU Slang + CPU SIMD VFX engine of Cyngine (MIT, (c) 2026 MrMybal CyberAlien).
# CyNebyr::Core is C++20: no Vulkan or Cyveyl/Cyphys/Cyprisme/CyKive; no default configure downloads.
# CYNEBYR_TRACE explicitly enables the optional CyInsightLib provider and instrumentation.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/CyInsight.cmake)

option(CYNEBYR_BUILD_TESTS "Build CyNebyr CPU / codegen / fluid regression tests" OFF)
option(CYNEBYR_BUILD_GPU_TESTS "Build the headless Vulkan runner + GPU parity tests (vendored volk)" OFF)
option(CYNEBYR_BUILD_MEASUREMENTS "Build CyNebyr measurement benchmarks" OFF)
option(CYNEBYR_BUILD_EXAMPLES "Build CyNebyr examples" OFF)
option(CYNEBYR_ENABLE_CYVEYL "Build CyNebyr::CyveylExtension (requires an installed Cyveyl package)" OFF)
option(CYNEBYR_SANITIZE_ADDRESS "Enable AddressSanitizer for validation builds" OFF)
option(CYNEBYR_REQUIRE_VALIDATION_LAYERS "GPU tests fail when VK_LAYER_KHRONOS_validation is unavailable" OFF)
set(CYNEBYR_VK_LAYER_PATH "" CACHE PATH "Optional directory containing VkLayer_khronos_validation.json for GPU tests")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(cmake/SimdTargets.cmake)
include(cmake/SlangShaders.cmake)

function(cynebyr_apply_strict_warnings target_name)
    cynebyr_apply_trace(${target_name})
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    cynebyr_apply_strict_float(${target_name})
endfunction()

# ---------------------------------------------------------------------------
# Cyngine base libraries: CySokl (base types, hashing, CPU detection) and CySkalyr (maths).
# Installed packages only. Point CMAKE_PREFIX_PATH (or CySokl_DIR / CySkalyr_DIR) at one flavour,
# static or shared, the same for both: a shared CySkalyr requires a shared CySokl. Without a hint,
# the static prefixes of sibling checkouts (../CySokl, ../CySkalyr) are tried last.
# ---------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_cyn_dep_prefix_name "install-linux")
else()
    set(_cyn_dep_prefix_name "install")
endif()
get_filename_component(_cyn_cysokl_hint "${CMAKE_CURRENT_SOURCE_DIR}/../CySokl/build/${_cyn_dep_prefix_name}" ABSOLUTE)
get_filename_component(_cyn_cyskalyr_hint "${CMAKE_CURRENT_SOURCE_DIR}/../CySkalyr/build/${_cyn_dep_prefix_name}" ABSOLUTE)
find_package(CySokl 0.3.1 CONFIG REQUIRED PATHS "${_cyn_cysokl_hint}")
find_package(CySkalyr 0.12 CONFIG REQUIRED PATHS "${_cyn_cyskalyr_hint}")
get_target_property(_cyn_cysokl_type CySokl::CySokl TYPE)
get_target_property(_cyn_cyskalyr_type CySkalyr::CySkalyr TYPE)
if(NOT _cyn_cysokl_type STREQUAL _cyn_cyskalyr_type)
    message(FATAL_ERROR "CyNebyr: CySokl (${_cyn_cysokl_type}) and CySkalyr (${_cyn_cyskalyr_type}) must be the "
                        "same flavour, static or shared (one copy of each per process)")
endif()
message(STATUS "CyNebyr: CySokl ${CySokl_VERSION} (${_cyn_cysokl_type}, ${CySokl_DIR})")
message(STATUS "CyNebyr: CySkalyr ${CySkalyr_VERSION} (${_cyn_cyskalyr_type}, ${CySkalyr_DIR})")

# Executables built here find the CySokl / CySkalyr DLLs next to them when the shared flavour is used.
function(cynebyr_copy_runtime_dlls target_name)
    if(WIN32 AND (_cyn_cyskalyr_type STREQUAL "SHARED_LIBRARY" OR CYNEBYR_TRACE))
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:${target_name}> $<TARGET_FILE_DIR:${target_name}>
            COMMAND_EXPAND_LISTS)
    endif()
endfunction()

function(cynebyr_apply_sanitizer target_name)
    if(CYNEBYR_SANITIZE_ADDRESS AND TARGET ${target_name})
        if(MSVC)
            target_compile_options(${target_name} PRIVATE /fsanitize=address /Zi)
            target_link_options(${target_name} PRIVATE /DEBUG /INCREMENTAL:NO)
        else()
            target_compile_options(${target_name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# CyNebyr::Core — graph model, Slang codegen, CPU SIMD simulator, CPU fluids,
# LWC / floating origin / LOD runtime, .cynebyr codec. STL only.
# ---------------------------------------------------------------------------
add_library(CyNebyrCore STATIC
    src/core/Cpu.cpp
    src/core/JobSystem.cpp
    src/core/System.cpp
    src/graph/CurvesAndNoise.cpp
    src/graph/VfxModules.cpp
    src/graph/VfxEmitter.cpp
    src/graph/VfxSystem.cpp
    src/compiler/GraphValidator.cpp
    src/compiler/ParamPacking.cpp
    src/compiler/SlangCodegen.cpp
    src/compiler/SlangcInvoker.cpp
    src/cpu/CpuParticleSim.cpp
    src/cpu/CpuRibbonBuilder.cpp
    src/cpu/PhysicsCollisionHook.cpp
    src/fluid/CpuFluidSim.cpp
    src/runtime/AssetCodec.cpp
    src/runtime/EventReadback.cpp
    src/runtime/VfxWorld.cpp
)
add_library(CyNebyr::Core ALIAS CyNebyrCore)
set_target_properties(CyNebyrCore PROPERTIES
    EXPORT_NAME Core
    DEBUG_POSTFIX "d"
    POSITION_INDEPENDENT_CODE ON
)
target_compile_features(CyNebyrCore PUBLIC cxx_std_20)
target_include_directories(CyNebyrCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
find_package(Threads REQUIRED)
target_link_libraries(CyNebyrCore PUBLIC CySkalyr::CySkalyr CySokl::CySokl Threads::Threads)
# Runtime-dispatched SIMD kernels (per-file ISA flags, no global -march).
cynebyr_add_simd_kernels(CyNebyrCore "${CMAKE_CURRENT_SOURCE_DIR}/src/simd")
cynebyr_apply_strict_warnings(CyNebyrCore)
cynebyr_apply_sanitizer(CyNebyrCore)

# ---------------------------------------------------------------------------
# CyNebyr::GpuShaders — Slang shader library (+ CyNebyr_SHADERS_DIR export)
# ---------------------------------------------------------------------------
set(CYNEBYR_SHADER_LIBRARY
    shaders/cynebyr/CyNebyrShared.slang
    shaders/cynebyr/Units.slang
    shaders/cynebyr/ParticleRuntime.slang
    shaders/cynebyr/ForcesAndNoise.slang
    shaders/cynebyr/GpuCollisions.slang
    shaders/cynebyr/GpuEvents.slang
    shaders/cynebyr/RenderCommon.slang
    shaders/cynebyr/ParticleSort.slang
    shaders/cynebyr/RibbonBuilder.slang
    shaders/cynebyr/SpriteRender.slang
    shaders/cynebyr/MeshParticleRender.slang
    shaders/cynebyr/VolumeRaymarch.slang
)
list(APPEND CYNEBYR_SHADER_LIBRARY shaders/cynebyr/FluidGrid2D3D.slang)
set(CYNEBYR_FLUID_ENTRY_POINTS
    csFluidInject csFluidAdvectVelocity csFluidAdvectScalars csFluidCombustion csFluidCurl
    csFluidVorticity csFluidDivergence csFluidJacobiEven csFluidJacobiOdd csFluidProject)
set(CYNEBYR_INSTALL_SHADERS_DIR "${CMAKE_INSTALL_DATADIR}/CyNebyr/shaders")
set(CyNebyr_SHADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders" CACHE INTERNAL "CyNebyr Slang shader library root")

add_library(CyNebyrGpuShaders INTERFACE)
add_library(CyNebyr::GpuShaders ALIAS CyNebyrGpuShaders)
set_target_properties(CyNebyrGpuShaders PROPERTIES EXPORT_NAME GpuShaders)
target_link_libraries(CyNebyrGpuShaders INTERFACE CyNebyrCore)
target_compile_definitions(CyNebyrGpuShaders INTERFACE
    "$<BUILD_INTERFACE:CYNEBYR_SHADERS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/shaders\">"
    "$<BUILD_INTERFACE:CYNEBYR_SHARED_INCLUDE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/include\">"
    "$<INSTALL_INTERFACE:CYNEBYR_SHADERS_DIR=\"$<INSTALL_PREFIX>/${CYNEBYR_INSTALL_SHADERS_DIR}\">"
    "$<INSTALL_INTERFACE:CYNEBYR_SHARED_INCLUDE_DIR=\"$<INSTALL_PREFIX>/${CMAKE_INSTALL_INCLUDEDIR}\">"
)
if(CYNEBYR_HAS_SLANGC)
    target_compile_definitions(CyNebyrGpuShaders INTERFACE
        "$<BUILD_INTERFACE:CYNEBYR_SLANGC_PATH=\"${CYNEBYR_SLANGC_EXECUTABLE}\">")
endif()

# Build-time SPIR-V validation of the whole shader library (only when slangc exists).
if(CYNEBYR_HAS_SLANGC)
    set(_cyn_shader_includes "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${CMAKE_CURRENT_SOURCE_DIR}/include")
    set(_cyn_shader_deps ${CYNEBYR_SHADER_LIBRARY}
        include/cynebyr/shared/GpuCommon.h include/cynebyr/shared/GpuEmitterDesc.h
        include/cynebyr/shared/GpuEventDesc.h include/cynebyr/shared/GpuFluidDesc.h)
    list(TRANSFORM _cyn_shader_deps PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    set(_cyn_spv_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders/spv")
    set(_cyn_spv_outputs)
    set(_cyn_validation_src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/tests/LibraryValidation.slang")
    foreach(_pair
            "csValidateSimulation:compute" "csValidateRibbons:compute"
            "vsValidateSprite:vertex" "fsValidateSprite:fragment"
            "vsValidateRibbon:vertex" "fsValidateRibbon:fragment"
            "vsValidateMesh:vertex" "fsValidateMesh:fragment")
        string(REPLACE ":" ";" _p "${_pair}")
        list(GET _p 0 _entry)
        list(GET _p 1 _stage)
        cynebyr_compile_slang(SOURCE "${_cyn_validation_src}" ENTRY ${_entry} STAGE ${_stage}
            OUTPUT "${_cyn_spv_dir}/LibraryValidation.${_entry}.spv"
            INCLUDE_DIRS ${_cyn_shader_includes} CAPABILITIES spvRayQueryKHR DEPENDS ${_cyn_shader_deps})
        list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/LibraryValidation.${_entry}.spv")
    endforeach()
    cynebyr_compile_slang(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/VolumeRaymarch.slang"
        ENTRY csVolumeRaymarch STAGE compute OUTPUT "${_cyn_spv_dir}/VolumeRaymarch.csVolumeRaymarch.spv"
        INCLUDE_DIRS ${_cyn_shader_includes} DEPENDS ${_cyn_shader_deps})
    list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/VolumeRaymarch.csVolumeRaymarch.spv")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/FluidGrid2D3D.slang")
        foreach(_entry ${CYNEBYR_FLUID_ENTRY_POINTS})
            cynebyr_compile_slang(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/FluidGrid2D3D.slang"
                ENTRY ${_entry} STAGE compute OUTPUT "${_cyn_spv_dir}/FluidGrid2D3D.${_entry}.spv"
                INCLUDE_DIRS ${_cyn_shader_includes} DEPENDS ${_cyn_shader_deps})
            list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/FluidGrid2D3D.${_entry}.spv")
        endforeach()
    endif()
    # Same library in the Cyveyl bindless binding model (CYN_BINDLESS=1).
    foreach(_pair "csValidateSimulation:compute" "csValidateRibbons:compute" "vsValidateSprite:vertex"
                  "fsValidateSprite:fragment" "vsValidateRibbon:vertex" "fsValidateRibbon:fragment"
                  "vsValidateMesh:vertex" "fsValidateMesh:fragment")
        string(REPLACE ":" ";" _p "${_pair}")
        list(GET _p 0 _entry)
        list(GET _p 1 _stage)
        cynebyr_compile_slang(SOURCE "${_cyn_validation_src}" ENTRY ${_entry} STAGE ${_stage}
            OUTPUT "${_cyn_spv_dir}/bindless/LibraryValidation.${_entry}.spv"
            INCLUDE_DIRS ${_cyn_shader_includes} DEFINES CYN_BINDLESS=1 CAPABILITIES spvRayQueryKHR
            DEPENDS ${_cyn_shader_deps})
        list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/bindless/LibraryValidation.${_entry}.spv")
    endforeach()
    cynebyr_compile_slang(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/VolumeRaymarch.slang"
        ENTRY csVolumeRaymarch STAGE compute OUTPUT "${_cyn_spv_dir}/bindless/VolumeRaymarch.csVolumeRaymarch.spv"
        INCLUDE_DIRS ${_cyn_shader_includes} DEFINES CYN_BINDLESS=1 DEPENDS ${_cyn_shader_deps})
    list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/bindless/VolumeRaymarch.csVolumeRaymarch.spv")
    foreach(_entry ${CYNEBYR_FLUID_ENTRY_POINTS})
        cynebyr_compile_slang(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/FluidGrid2D3D.slang"
            ENTRY ${_entry} STAGE compute OUTPUT "${_cyn_spv_dir}/bindless/FluidGrid2D3D.${_entry}.spv"
            INCLUDE_DIRS ${_cyn_shader_includes} DEFINES CYN_BINDLESS=1 DEPENDS ${_cyn_shader_deps})
        list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/bindless/FluidGrid2D3D.${_entry}.spv")
    endforeach()
    foreach(_entry csSortBegin csSortKeys csSortBlocks csSortFlip csSortDisperse csSortMergeBlocks csSortWrite)
        cynebyr_compile_slang(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cynebyr/ParticleSort.slang"
            ENTRY ${_entry} STAGE compute OUTPUT "${_cyn_spv_dir}/bindless/ParticleSort.${_entry}.spv"
            INCLUDE_DIRS ${_cyn_shader_includes} DEFINES CYN_BINDLESS=1 DEPENDS ${_cyn_shader_deps})
        list(APPEND _cyn_spv_outputs "${_cyn_spv_dir}/bindless/ParticleSort.${_entry}.spv")
    endforeach()
    add_custom_target(CyNebyrShaderValidation ALL DEPENDS ${_cyn_spv_outputs})
endif()

# ---------------------------------------------------------------------------
# CyNebyr::CyNebyr — umbrella target (Core + GpuShaders)
# ---------------------------------------------------------------------------
add_library(CyNebyrUmbrella INTERFACE)
add_library(CyNebyr::CyNebyr ALIAS CyNebyrUmbrella)
set_target_properties(CyNebyrUmbrella PROPERTIES EXPORT_NAME CyNebyr)
target_link_libraries(CyNebyrUmbrella INTERFACE CyNebyrCore CyNebyrGpuShaders)

set(CYNEBYR_EXPORT_TARGETS CyNebyrCore CyNebyrGpuShaders CyNebyrUmbrella)

# ---------------------------------------------------------------------------
# CyNebyr::VulkanRunner — opt-in headless Vulkan 1.3 runner (GPU tests / measurements only).
# Vendored volk + Vulkan-Headers (third_party/, see manifest.json): no SDK, no download.
# ---------------------------------------------------------------------------
set(CYNEBYR_INSTALL_VULKAN_RUNNER OFF)
if(CYNEBYR_BUILD_GPU_TESTS OR CYNEBYR_BUILD_MEASUREMENTS)
    enable_language(C)
    add_library(CyNebyrVulkanRunner STATIC
        src/vulkan/VulkanRunner.cpp
        src/vulkan/GpuSimulation.cpp
        third_party/volk/volk.c
    )
    add_library(CyNebyr::VulkanRunner ALIAS CyNebyrVulkanRunner)
    set_target_properties(CyNebyrVulkanRunner PROPERTIES EXPORT_NAME VulkanRunner DEBUG_POSTFIX "d"
        POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(CyNebyrVulkanRunner PUBLIC CyNebyrGpuShaders)
    target_include_directories(CyNebyrVulkanRunner PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/volk
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan-headers/include)
    target_compile_definitions(CyNebyrVulkanRunner PRIVATE VK_NO_PROTOTYPES)
    if(MSVC)
        set_source_files_properties(third_party/volk/volk.c PROPERTIES COMPILE_OPTIONS "/W0")
    else()
        set_source_files_properties(third_party/volk/volk.c PROPERTIES COMPILE_OPTIONS "-w")
        target_link_libraries(CyNebyrVulkanRunner PRIVATE ${CMAKE_DL_LIBS})
    endif()
    cynebyr_apply_strict_warnings(CyNebyrVulkanRunner)
    cynebyr_apply_sanitizer(CyNebyrVulkanRunner)
    list(APPEND CYNEBYR_EXPORT_TARGETS CyNebyrVulkanRunner)
    set(CYNEBYR_INSTALL_VULKAN_RUNNER ON)
endif()

# ---------------------------------------------------------------------------
# CyNebyr::CyveylExtension — optional (OFF by default). Plugs CyNebyr into Cyveyl's RenderGraph via
# cyveyl::renderer::IRenderExtension + FrameBlackboard. Never creates a second VkDevice.
# ---------------------------------------------------------------------------
set(_cyn_cyveyl_hint "${CMAKE_CURRENT_SOURCE_DIR}/../Cyveyl/build/install")
if(NOT CYNEBYR_ENABLE_CYVEYL AND EXISTS "${_cyn_cyveyl_hint}/lib/cmake/Cyveyl/CyveylConfig.cmake")
    message(STATUS "CyNebyr: Cyveyl package detected at ${_cyn_cyveyl_hint} — configure with "
                   "-DCYNEBYR_ENABLE_CYVEYL=ON to build CyNebyr::CyveylExtension")
endif()
if(CYNEBYR_ENABLE_CYVEYL)
    if(EXISTS "${_cyn_cyveyl_hint}")
        list(APPEND CMAKE_PREFIX_PATH "${_cyn_cyveyl_hint}")
        get_filename_component(_cyn_cyprisme_hint "${CMAKE_CURRENT_SOURCE_DIR}/../Cyprism/build/install" ABSOLUTE)
        if(EXISTS "${_cyn_cyprisme_hint}")
            list(APPEND CMAKE_PREFIX_PATH "${_cyn_cyprisme_hint}")
        endif()
    endif()
    # 2.7.0: Renderer, GpuScene and Device changed layout; an extension built against an earlier Cyveyl
    # does not match a 2.7 library (SameMinorVersion). Cyveyl finds Cyprisme 0.9, CySkalyr 0.12.1 and CySokl 0.4 itself.
    find_package(Cyveyl 2.7 CONFIG REQUIRED)
    message(STATUS "CyNebyr: building CyNebyr::CyveylExtension against Cyveyl ${Cyveyl_VERSION} (${Cyveyl_DIR})")
    add_library(CyNebyrCyveylExtension STATIC src/integration/CyveylVfxExtension.cpp)
    add_library(CyNebyr::CyveylExtension ALIAS CyNebyrCyveylExtension)
    set_target_properties(CyNebyrCyveylExtension PROPERTIES EXPORT_NAME CyveylExtension DEBUG_POSTFIX "d"
        POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(CyNebyrCyveylExtension PUBLIC CyNebyrGpuShaders Cyveyl::Cyveyl)
    cynebyr_apply_strict_warnings(CyNebyrCyveylExtension)
    list(APPEND CYNEBYR_EXPORT_TARGETS CyNebyrCyveylExtension)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(CYNEBYR_BUILD_TESTS)
    enable_testing()
    function(cynebyr_add_test name source)
        add_executable(${name} ${source})
        target_link_libraries(${name} PRIVATE CyNebyr::Core ${ARGN})
        target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        cynebyr_apply_strict_warnings(${name})
        cynebyr_apply_sanitizer(${name})
        cynebyr_copy_runtime_dlls(${name})
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    cynebyr_add_test(cynebyr_dependency_link tests/DependencyLink.cpp)
    cynebyr_add_test(cynebyr_contracts tests/Contracts.cpp)
    cynebyr_add_test(cynebyr_cpu_sim_simd tests/CpuSimAndSimdRegression.cpp)
    cynebyr_add_test(cynebyr_slang_codegen tests/SlangCodegenRegression.cpp CyNebyr::GpuShaders)
    cynebyr_add_test(cynebyr_fluid_sim tests/FluidSimRegression.cpp)
    cynebyr_add_test(cynebyr_frame_unit_invariance tests/FrameUnitInvariance.cpp)
    cynebyr_add_test(cynebyr_world tests/WorldRegression.cpp)
    if(CYNEBYR_TRACE)
        cynebyr_add_test(cynebyr_trace_integration tests/TraceIntegration.cpp)
        target_link_libraries(cynebyr_trace_integration PRIVATE CyInsightLib::Trace)
    endif()
    # Observable results against tests/data/fingerprints.txt: the same bits on every platform.
    add_executable(cynebyr_fingerprints tests/Fingerprints.cpp)
    target_link_libraries(cynebyr_fingerprints PRIVATE CyNebyr::Core)
    target_include_directories(cynebyr_fingerprints PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    cynebyr_apply_strict_warnings(cynebyr_fingerprints)
    cynebyr_apply_sanitizer(cynebyr_fingerprints)
    cynebyr_copy_runtime_dlls(cynebyr_fingerprints)
    add_test(NAME cynebyr_fingerprints COMMAND cynebyr_fingerprints
             --reference ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/fingerprints.txt)
    if(CYNEBYR_BUILD_GPU_TESTS)
        cynebyr_add_test(cynebyr_gpu_parity tests/GpuParityRegression.cpp CyNebyr::VulkanRunner)
        set(_cyn_gpu_env "CYNEBYR_GPU_CACHE=${CMAKE_CURRENT_BINARY_DIR}/gpu_cache")
        if(CYNEBYR_VK_LAYER_PATH)
            list(APPEND _cyn_gpu_env "VK_ADD_LAYER_PATH=${CYNEBYR_VK_LAYER_PATH}")
        endif()
        if(CYNEBYR_REQUIRE_VALIDATION_LAYERS)
            list(APPEND _cyn_gpu_env "CYNEBYR_REQUIRE_VALIDATION=1")
        endif()
        set_tests_properties(cynebyr_gpu_parity PROPERTIES ENVIRONMENT "${_cyn_gpu_env}" TIMEOUT 1800)
    endif()
    if(CYNEBYR_ENABLE_CYVEYL)
        find_package(Cyprisme 0.9 CONFIG REQUIRED)
        cynebyr_add_test(cynebyr_cyveyl_integration tests/CyveylIntegration.cpp CyNebyr::CyveylExtension Cyprisme::Cook)
        target_compile_definitions(cynebyr_cyveyl_integration PRIVATE
            CYVEYL_SHADERS_DIR="${Cyveyl_SHADERS_DIR}"
            CYPRISME_SHADERS_DIR="${Cyprisme_SHADERS_DIR}"
            CYPRISME_SHARED_HEADERS_DIR="${Cyprisme_SHARED_HEADERS_DIR}")
        set(_cyn_cyveyl_env "CYNEBYR_CYVEYL_CACHE=${CMAKE_CURRENT_BINARY_DIR}/cyveyl_cache")
        if(CYNEBYR_VK_LAYER_PATH)
            list(APPEND _cyn_cyveyl_env "VK_ADD_LAYER_PATH=${CYNEBYR_VK_LAYER_PATH}")
        endif()
        set_tests_properties(cynebyr_cyveyl_integration PROPERTIES ENVIRONMENT "${_cyn_cyveyl_env}" TIMEOUT 1800)
        cynebyr_add_test(cynebyr_cyveyl_effects tests/CyveylEffects.cpp CyNebyr::CyveylExtension)
        set_tests_properties(cynebyr_cyveyl_effects PROPERTIES
            ENVIRONMENT "${_cyn_cyveyl_env};CYNEBYR_CYVEYL_CACHE=${CMAKE_CURRENT_BINARY_DIR}/cyveyl_effects_cache" TIMEOUT 1800)
        # Two processes that compile with Cyveyl at the same time fight over its temporary files.
        set_tests_properties(cynebyr_cyveyl_integration cynebyr_cyveyl_effects PROPERTIES RESOURCE_LOCK cyveyl_slangc)
    endif()
endif()

# ---------------------------------------------------------------------------
# Measurements & examples
# ---------------------------------------------------------------------------
if(CYNEBYR_BUILD_MEASUREMENTS)
    add_executable(cynebyr_measurements tests/Measurements.cpp)
    target_include_directories(cynebyr_measurements PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(cynebyr_measurements PRIVATE CyNebyr::CyNebyr)
    if(TARGET CyNebyrVulkanRunner)
        target_link_libraries(cynebyr_measurements PRIVATE CyNebyr::VulkanRunner)
        target_compile_definitions(cynebyr_measurements PRIVATE CYNEBYR_HAS_VULKAN_RUNNER=1)
    endif()
    cynebyr_apply_strict_warnings(cynebyr_measurements)
    cynebyr_apply_sanitizer(cynebyr_measurements)
    cynebyr_copy_runtime_dlls(cynebyr_measurements)
endif()

if(CYNEBYR_BUILD_EXAMPLES)
    foreach(_ex CpuSparksAndPhysicsAudio SlangCodegenInspector FluidSmokeAndFireSim)
        string(REGEX REPLACE "([a-z])([A-Z])" "\\1_\\2" _exname "${_ex}")
        string(TOLOWER "cynebyr_${_exname}" _exname)
        add_executable(${_exname} examples/${_ex}.cpp)
        target_link_libraries(${_exname} PRIVATE CyNebyr::CyNebyr)
        cynebyr_apply_strict_warnings(${_exname})
        cynebyr_apply_sanitizer(${_exname})
        cynebyr_copy_runtime_dlls(${_exname})
    endforeach()
    if(CYNEBYR_ENABLE_CYVEYL)
        add_executable(cynebyr_cyveyl_extension_bootstrap examples/CyveylExtensionBootstrap.cpp)
        find_package(Cyprisme 0.9 CONFIG REQUIRED)
        target_link_libraries(cynebyr_cyveyl_extension_bootstrap PRIVATE CyNebyr::CyveylExtension)
        target_compile_definitions(cynebyr_cyveyl_extension_bootstrap PRIVATE
            CYVEYL_SHADERS_DIR="${Cyveyl_SHADERS_DIR}"
            CYPRISME_SHADERS_DIR="${Cyprisme_SHADERS_DIR}"
            CYPRISME_SHARED_HEADERS_DIR="${Cyprisme_SHARED_HEADERS_DIR}")
        cynebyr_apply_strict_warnings(cynebyr_cyveyl_extension_bootstrap)
        cynebyr_copy_runtime_dlls(cynebyr_cyveyl_extension_bootstrap)
    endif()
endif()

# ---------------------------------------------------------------------------
# Install / export
# ---------------------------------------------------------------------------
install(TARGETS ${CYNEBYR_EXPORT_TARGETS}
    EXPORT CyNebyrTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/cynebyr DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY shaders/cynebyr DESTINATION ${CYNEBYR_INSTALL_SHADERS_DIR} PATTERN "tests" EXCLUDE)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/CyNebyr)
install(EXPORT CyNebyrTargets
    NAMESPACE CyNebyr::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CyNebyr
)
configure_package_config_file(
    cmake/CyNebyrConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/CyNebyrConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CyNebyr
    PATH_VARS CYNEBYR_INSTALL_SHADERS_DIR CMAKE_INSTALL_INCLUDEDIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/CyNebyrConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/CyNebyrConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/CyNebyrConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CyNebyr
)
