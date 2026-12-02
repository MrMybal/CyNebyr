#include "../core/Trace.h"
// Offline slangc invocation (tests, tools, VulkanRunner). libslang in-process compilation is the
// job of the host renderer (Cyveyl ShaderSystem); Core only shells out to an existing slangc.

#include "cynebyr/compiler/SlangCodegen.h"
#include "../core/Prelude.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

namespace cynebyr {
namespace {

std::string quote(const std::string& s) { return "\"" + s + "\""; }

} // namespace

std::vector<std::string> defaultSlangcArguments() {
    return {"-target", "spirv", "-profile", "spirv_1_6", "-emit-spirv-directly", "-fvk-use-entrypoint-name",
            "-fvk-use-scalar-layout", "-matrix-layout-row-major", "-Wno-39001"};
}

std::string_view toString(ShaderStage stage) noexcept {
    switch (stage) {
    case ShaderStage::Compute: return "compute";
    case ShaderStage::Vertex: return "vertex";
    case ShaderStage::Fragment: return "fragment";
    }
    return "compute";
}

Status compileWithSlangc(const SlangcInvocation& inv, std::string* log) {
    CYN_TRACE_SCOPE("CyNebyr.compileWithSlangc");
    std::error_code ec;
    if (inv.slangc.empty() || !std::filesystem::exists(inv.slangc, ec)) {
        CYN_TRACE_LOG(Error, "CyNebyr.Slang", "Slang compiler executable not found");
        return Status::error(StatusCode::NotFound, "slangc executable not found");
    }
    if (!std::filesystem::exists(inv.source, ec)) {
        return Status::error(StatusCode::NotFound, "Slang source not found: " + inv.source.string());
    }
    if (inv.output.has_parent_path()) {
        std::filesystem::create_directories(inv.output.parent_path(), ec);
    }
    std::filesystem::remove(inv.output, ec); // never mistake a stale output for success
    const std::filesystem::path logPath = inv.output.string() + ".log";

    std::string cmd = quote(inv.slangc.string()) + " " + quote(inv.source.string());
    for (const std::string& a : inv.overrideArguments.empty() ? defaultSlangcArguments() : inv.overrideArguments) {
        cmd += " " + a;
    }
    cmd += " -entry " + inv.entryPoint + " -stage " + std::string(toString(inv.stage));
    for (const std::string& c : inv.capabilities) {
        cmd += " -capability " + c;
    }
    for (const auto& dir : inv.includeDirs) {
        cmd += " -I " + quote(dir.string());
    }
    for (const std::string& d : inv.defines) {
        cmd += " -D" + d;
    }
    cmd += " -o " + quote(inv.output.string());
    cmd += " > " + quote(logPath.string()) + " 2>&1";
#if defined(_WIN32)
    // cmd.exe strips the outer quotes of the whole line.
    cmd = "\"" + cmd + "\"";
#endif
    const int rc = std::system(cmd.c_str());

    std::string text;
    {
        std::ifstream f(logPath);
        std::stringstream ss;
        ss << f.rdbuf();
        text = ss.str();
    }
    std::filesystem::remove(logPath, ec);
    if (log != nullptr) {
        *log = text;
    }
    if (rc != 0 || !std::filesystem::exists(inv.output, ec)) {
        CYN_TRACE_LOG(Error, "CyNebyr.Slang", "Slang compilation failed; inspect the returned Status and compiler log");
        return Status::error(StatusCode::GpuError, "slangc failed (" + std::to_string(rc) + "): " + text);
    }
    return Status::ok();
}

} // namespace cynebyr
