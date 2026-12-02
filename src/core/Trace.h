#pragma once

// Private implementation macros: OFF needs neither CyInsight headers nor its runtime.
// Public CyNebyr headers remain independent of the instrumentation mode.
#if defined(CYNEBYR_TRACE_ENABLED) && CYNEBYR_TRACE_ENABLED
#include <CyInsightLib/Macros.hpp>
#if !CYINSIGHTLIB_ENABLED
#error "CYNEBYR_TRACE requires an enabled CyInsightLib runtime"
#endif
#define CYN_TRACE_SCOPE(name) CYI_SCOPE(name)
#define CYN_TRACE_COUNTER_DEFINE(id, name, unit) CYI_COUNTER_DEFINE(id, name, unit)
#define CYN_TRACE_COUNTER_SET(id, value) CYI_COUNTER_SET(id, value)
#define CYN_TRACE_LOG(level, category, message) CYI_LOG(level, category, message)
#define CYN_TRACE_THREAD(name) CYI_THREAD_NAME(name)
#define CYN_TRACE_FRAME_BEGIN(id) CYI_FRAME_BEGIN(id)
#define CYN_TRACE_FRAME_END() CYI_FRAME_END()
#else
#define CYN_TRACE_SCOPE(...) ((void)0)
#define CYN_TRACE_COUNTER_DEFINE(...) static_assert(true, "")
#define CYN_TRACE_COUNTER_SET(...) ((void)0)
#define CYN_TRACE_LOG(...) ((void)0)
#define CYN_TRACE_THREAD(...) ((void)0)
#define CYN_TRACE_FRAME_BEGIN(...) ((void)0)
#define CYN_TRACE_FRAME_END(...) ((void)0)
#endif
