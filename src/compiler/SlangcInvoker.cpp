#include "../core/Trace.h"
// Offline slangc invocation (tests, tools, VulkanRunner). libslang in-process compilation is the
// job of the host renderer (Cyveyl ShaderSystem); Core only shells out to an existing slangc.

#include "cynebyr/compiler/SlangCodegen.h"
#include "../core/Prelude.h"
#include "../core/System.h"

#include <cysokl/hash/Hash.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <system_error>

namespace cynebyr {

u64 shaderLibraryDigest(const std::vector<std::filesystem::path>& includeDirs) {
    static std::mutex mutex;
    static std::map<std::vector<std::filesystem::path>, u64> known;
    const std::lock_guard<std::mutex> lock(mutex);
    if (const auto it = known.find(includeDirs); it != known.end()) {
        return it->second;
    }
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::path& dir : includeDirs) {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(dir / "cynebyr", ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const std::filesystem::path& p = it->path();
            const bool shared = p.extension() == ".h" && p.parent_path().filename() == "shared";
            if (it->is_regular_file(ec) && (p.extension() == ".slang" || shared)) {
                files.push_back(p);
            }
        }
    }
    std::sort(files.begin(), files.end());
    u64 h = cysokl::kFnv1a64Offset;
    for (const std::filesystem::path& p : files) {
        std::ifstream f(p, std::ios::binary);
        const std::string text = utf8(p.filename()) + "\n" + std::string(std::istreambuf_iterator<char>(f), {});
        h = cysokl::fnv1a64(text.data(), text.size(), h);
    }
    known.emplace(includeDirs, h);
    return h;
}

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
        return Status::error(StatusCode::NotFound, "Slang source not found: " + utf8(inv.source));
    }
    if (inv.output.has_parent_path()) {
        std::filesystem::create_directories(inv.output.parent_path(), ec);
    }
    std::filesystem::remove(inv.output, ec); // never mistake a stale output for success

    std::vector<std::filesystem::path> args{inv.source};
    for (const std::string& a : inv.overrideArguments.empty() ? defaultSlangcArguments() : inv.overrideArguments) {
        args.emplace_back(a);
    }
    args.insert(args.end(), {"-entry", inv.entryPoint, "-stage", std::string(toString(inv.stage))});
    for (const std::string& c : inv.capabilities) {
        args.insert(args.end(), {"-capability", c});
    }
    for (const std::filesystem::path& dir : inv.includeDirs) {
        args.insert(args.end(), {"-I", dir});
    }
    for (const std::string& d : inv.defines) {
        args.emplace_back("-D" + d);
    }
    // Written aside: another process may be compiling the same shader into the same cache.
    const std::filesystem::path output = temporaryName(inv.output);
    args.insert(args.end(), {"-o", output});
    const ProcessResult result = runProcess(inv.slangc, args);

    if (log != nullptr) {
        *log = result.output;
    }
    if (result.exitCode != 0 || !std::filesystem::exists(output, ec)) {
        std::filesystem::remove(output, ec);
        CYN_TRACE_LOG(Error, "CyNebyr.Slang", "Slang compilation failed; inspect the returned Status and compiler log");
        return Status::error(StatusCode::GpuError, (result.started ? "slangc failed (" + std::to_string(result.exitCode) + "): "
                                                                   : std::string("slangc could not be started: ")) + result.output);
    }
    if (Status s = replaceFile(output, inv.output); !s && !std::filesystem::exists(inv.output, ec)) {
        return s; // (kept in use by the other process: it is the same shader)
    }
    return Status::ok();
}

} // namespace cynebyr
