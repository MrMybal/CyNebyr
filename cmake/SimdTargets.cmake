# CyNebyr SIMD kernel targets.
#
# Rules (see docs/ExecutionPlan.md §2):
#   * never a global -march=native, never -ffast-math or /fp:fast;
#   * each ISA kernel lives in its own translation unit compiled with a per-file ISA flag;
#   * the selection is done at runtime (cynebyr::resolveSimdLevel) after CPUID / HWCAP detection.

include(CheckCXXCompilerFlag)

set(CYNEBYR_SIMD_ARCH "unknown")
set(_cyn_proc "${CMAKE_SYSTEM_PROCESSOR}")
if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(_cyn_proc "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
endif()
string(TOLOWER "${_cyn_proc}" _cyn_proc)
if(_cyn_proc MATCHES "^(x64|x86_64|amd64)$")
    set(CYNEBYR_SIMD_ARCH "x86_64")
elseif(_cyn_proc MATCHES "^(arm64|aarch64|armv8.*|arm64ec)$")
    set(CYNEBYR_SIMD_ARCH "arm64")
endif()
message(STATUS "CyNebyr: SIMD architecture family = ${CYNEBYR_SIMD_ARCH}")

# cynebyr_add_simd_kernels(<target> <source_dir>)
# Adds the scalar kernel plus every ISA kernel the toolchain can build for the current architecture.
function(cynebyr_add_simd_kernels target_name source_dir)
    target_sources(${target_name} PRIVATE "${source_dir}/Scalar.cpp")
    set(_defs)

    if(CYNEBYR_SIMD_ARCH STREQUAL "x86_64")
        # SSE2 is the x86_64 baseline: no extra flag required.
        target_sources(${target_name} PRIVATE "${source_dir}/Sse2.cpp")
        list(APPEND _defs CYNEBYR_SIMD_HAS_SSE2=1)

        if(MSVC)
            set(_avx2_flags "/arch:AVX2")
            set(_avx512_flags "/arch:AVX512")
            set(_avx2_ok TRUE)
            set(_avx512_ok TRUE)
        else()
            set(_avx2_flags "-mavx2")
            set(_avx512_flags "-mavx512f;-mavx512dq;-mavx512bw;-mavx512vl")
            check_cxx_compiler_flag("-mavx2" _avx2_ok)
            check_cxx_compiler_flag("-mavx512f" _avx512_ok)
        endif()
        if(_avx2_ok)
            target_sources(${target_name} PRIVATE "${source_dir}/Avx2.cpp")
            set_source_files_properties("${source_dir}/Avx2.cpp" PROPERTIES COMPILE_OPTIONS "${_avx2_flags}")
            list(APPEND _defs CYNEBYR_SIMD_HAS_AVX2=1)
        endif()
        if(_avx512_ok)
            target_sources(${target_name} PRIVATE "${source_dir}/Avx512.cpp")
            set_source_files_properties("${source_dir}/Avx512.cpp" PROPERTIES COMPILE_OPTIONS "${_avx512_flags}")
            list(APPEND _defs CYNEBYR_SIMD_HAS_AVX512=1)
        endif()
    elseif(CYNEBYR_SIMD_ARCH STREQUAL "arm64")
        # NEON is mandatory on AArch64: no extra flag required.
        target_sources(${target_name} PRIVATE "${source_dir}/Neon.cpp")
        list(APPEND _defs CYNEBYR_SIMD_HAS_NEON=1)
        if(NOT MSVC)
            check_cxx_compiler_flag("-march=armv8.2-a+sve" _sve_ok)
            if(_sve_ok)
                target_sources(${target_name} PRIVATE "${source_dir}/Sve.cpp")
                set_source_files_properties("${source_dir}/Sve.cpp" PROPERTIES COMPILE_OPTIONS "-march=armv8.2-a+sve")
                list(APPEND _defs CYNEBYR_SIMD_HAS_SVE=1)
            endif()
        endif()
    endif()

    target_compile_definitions(${target_name} PRIVATE ${_defs})
    set(CYNEBYR_SIMD_DEFINITIONS "${_defs}" PARENT_SCOPE)
endfunction()

# Strict IEEE-754 floating point everywhere (determinism + scalar/SIMD/GPU parity).
function(cynebyr_apply_strict_float target_name)
    if(MSVC)
        # /fp:precise does not contract a*b+c into FMA on MSVC >= 17.0 (contraction needs /fp:contract).
        target_compile_options(${target_name} PRIVATE /fp:precise)
    else()
        target_compile_options(${target_name} PRIVATE -ffp-contract=off -fno-fast-math)
    endif()
endfunction()
