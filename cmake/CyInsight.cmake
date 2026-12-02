# Instrument CyNebyr only. The host can provide the common runtime before add_subdirectory().
option(CYNEBYR_TRACE "Instrument CyNebyr with CyInsightLib" OFF)
if(CYNEBYR_TRACE)
    if(NOT TARGET CyInsightLib::CyInsightLib)
        find_package(CyInsightLib 0.1.0 CONFIG QUIET)
    endif()
    if(NOT TARGET CyInsightLib::CyInsightLib)
        include(FetchContent)
        FetchContent_Declare(CyInsightLib
            GIT_REPOSITORY https://github.com/MrMybal/CyInsightLib.git
            GIT_TAG fc67532b4e4d4a848820e537b594ccb003ef3895
            GIT_SUBMODULES "")
        function(cynebyr_provide_insight)
            set(BUILD_SHARED_LIBS ON)
            set(CYINSIGHTLIB_ENABLED ON)
            set(CYINSIGHTLIB_BUILD_TESTS OFF)
            set(CYINSIGHTLIB_BUILD_EXAMPLE OFF)
            set(CYINSIGHTLIB_BUILD_BENCHMARK OFF)
            set(CYINSIGHTLIB_INSTALL OFF)
            FetchContent_MakeAvailable(CyInsightLib)
        endfunction()
        cynebyr_provide_insight()
    endif()
    get_target_property(_cyn_insight_type CyInsightLib::CyInsightLib TYPE)
    if(NOT _cyn_insight_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "CyNebyr tracing requires the host's shared CyInsightLib runtime (one per process)")
    endif()
    # A rules-only imported target keeps the fetched runtime out of CyNebyr's export set.
    # The installed package recreates this reference to the separately supplied runtime.
    add_library(CyNebyr::TraceRuntime INTERFACE IMPORTED)
    set_target_properties(CyNebyr::TraceRuntime PROPERTIES
        INTERFACE_LINK_LIBRARIES CyInsightLib::CyInsightLib)
endif()

function(cynebyr_apply_trace target_name)
    target_compile_definitions(${target_name} PRIVATE CYNEBYR_TRACE_ENABLED=$<BOOL:${CYNEBYR_TRACE}>)
    if(CYNEBYR_TRACE)
        # Installed static archives retain the runtime link; the package locates the common runtime.
        target_link_libraries(${target_name} PRIVATE CyNebyr::TraceRuntime)
    endif()
endfunction()
