#pragma once

// Application-side helper for this repository's executables only. Never used by library code.
#include "Trace.h"

#if defined(CYNEBYR_TRACE_ENABLED) && CYNEBYR_TRACE_ENABLED
#include <CyInsightLib/CyInsight.hpp>
#include <cstdio>
#include <cstdlib>
#include <string>
#endif

namespace cynebyr::app {

class TraceSession {
public:
    TraceSession() {
#if defined(CYNEBYR_TRACE_ENABLED) && CYNEBYR_TRACE_ENABLED
        std::string file;
#if defined(_MSC_VER)
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, "CYNEBYR_TRACE_FILE") == 0 && value != nullptr) file = value;
        std::free(value);
#else
        if (const char* value = std::getenv("CYNEBYR_TRACE_FILE")) file = value;
#endif
        if (file.empty()) return;
        cyi::Config config;
        config.file = std::move(file);
        config.max_threads = 256;
        std::string error;
        started_ = session_.Start(config, error);
        if (!started_) std::fprintf(stderr, "CyNebyr trace: %s\n", error.c_str());
        CYN_TRACE_THREAD("CyNebyr.Main");
#endif
    }
    ~TraceSession() {
#if defined(CYNEBYR_TRACE_ENABLED) && CYNEBYR_TRACE_ENABLED
        if (started_) session_.Stop();
#endif
    }
    TraceSession(const TraceSession&) = delete;
    TraceSession& operator=(const TraceSession&) = delete;

private:
#if defined(CYNEBYR_TRACE_ENABLED) && CYNEBYR_TRACE_ENABLED
    cyi::Session session_;
    bool started_ = false;
#endif
};

} // namespace cynebyr::app
