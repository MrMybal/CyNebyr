#include "../core/Trace.h"
#include "cynebyr/integration/CyveylVfxExtension.h"
#include "../core/Prelude.h"
#include "../core/System.h"

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/fluid/CpuFluidSim.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <span>
#include <sstream>
#include <thread>
#include <utility>

namespace cynebyr::integration {

namespace cy = ::cyveyl;
namespace rhi = ::cyveyl::rhi;
namespace rg = ::cyveyl::graph;
namespace rr = ::cyveyl::renderer;
using CyStatus = ::cyveyl::Status;

namespace {

constexpr u32 kMaxFrames = 3;

CyStatus cyError(const std::string& msg) { return CyStatus::error(cy::StatusCode::InvalidArgument, "CyNebyr: " + msg); }

std::string hex64(u64 v) {
    char b[24];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
    return b;
}

std::string readText(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Column c of a cyskalyr::Mat4 (the shared structures hold columns, read by cynTransformColumns).
gpu::float4 column(const cyskalyr::Mat4& m, u32 c) { return {m.at(0, c), m.at(1, c), m.at(2, c), m.at(3, c)}; }

rhi::BufferUsage storageUsage(bool indirect) {
    rhi::BufferUsage u = rhi::BufferUsage::Storage | rhi::BufferUsage::TransferDst | rhi::BufferUsage::TransferSrc |
                         rhi::BufferUsage::ShaderDeviceAddress;
    if (indirect) {
        u = u | rhi::BufferUsage::Indirect;
    }
    return u;
}

void setTable(gpu::GpuBindlessTable& t, u32 slot, u32 index) {
    u32* r = &t.r[slot >> 2u].x;
    r[slot & 3u] = index;
}

rhi::MemoryBarrierDesc computeBarrier() {
    rhi::MemoryBarrierDesc b;
    b.srcStage = rhi::PipelineStage::ComputeShader;
    b.srcAccess = rhi::AccessFlags::ShaderWrite;
    b.dstStage = rhi::PipelineStage::ComputeShader | rhi::PipelineStage::DrawIndirect;
    b.dstAccess = rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::IndirectCommandRead;
    return b;
}

void barrier(rhi::CommandList& cmd) {
    rhi::BarrierBatch batch;
    batch.memoryBarriers.push_back(computeBarrier());
    cmd.pipelineBarrier(batch);
}

} // namespace

// ---------------------------------------------------------------------------------------------
struct Owned {
    rhi::BufferHandle handle{};
    rhi::BufferDesc desc{};
    u32 bindless = cy::kInvalidBindlessIndex;
    void* mapped = nullptr;
};

constexpr u32 kNoBuffer = 0xFFFFFFFFu;

// The meshes and vector fields of an emitter, on the GPU: one buffer for all the emitters that have the same.
struct LargeArrays {
    struct Array {
        ParamKind kind = ParamKind::VectorField;
        u32 count = 0; // of its place in the buffer
        SharedArray<Vec3> values;
    };
    std::vector<Array> arrays;
    std::vector<Owned> buffer; // one
    bool sent = false;
    bool committed = false; // `sent` in a frame that did run
    u64 idleSince = 0;      // 0: in use
};

struct CyveylVfxExtension::EmitterState {
    VfxInstanceHandle instance{};
    u32 emitterIndex = 0;
    bool failed = false; // could not be created: nothing else is set, skipped until the instance goes
    std::string name;
    GeneratedEmitterShader shader{};
    u32 capacity = 0;      // these two as the world has them since spawn(), or 0: as the system says
    u32 eventCapacity = 0;
    u32 parity = 0;
    u64 lastTick = 0;                 // of its last step (0: none yet, nothing to draw)
    WorldPos simOrigin{};             // of the particles since that step
    gpu::GpuFrameConstants constants{}; // of that step
    // As they were at the end of the last frame that did run: a frame may be given up after its recording.
    u32 committedParity = 0;
    u64 committedTick = 0;
    Program* program = nullptr;
    std::vector<Owned> buffers;
    u32 frame = 0;
    u32 render[kMaxFrames]{};
    std::vector<gpu::float4> paramValues; // last sent to the params buffer
    std::shared_ptr<LargeArrays> large;   // null without any
    std::vector<LargeArrays::Array> arrays; // of the emitter when `large` was chosen
    u32 attributes = 0, counters = 0, alive[2]{}, dead = 0, params = 0, indirect = 0;
    u32 events = kNoBuffer, lights = kNoBuffer, tlas = kNoBuffer, ribbonTable = kNoBuffer, ribbonHeads = kNoBuffer,
        ribbonVertices = kNoBuffer;
    bool initialized = false; // its buffers have their first contents
    bool committedInitialized = false;
    bool hasLights = false;
    bool hasTlasExport = false;
    gpu::GpuBindlessTable table{};
};

// Shaders and pipelines of one shader source, shared by every effect (or fluid) that runs it.
struct CyveylVfxExtension::Program {
    std::string stem;
    std::map<std::string, rhi::PipelineHandle, std::less<>> kernels; // by entry point
    bool hasSprite = false;
    std::mutex spriteMutex; // passes may be recorded by several threads
    std::vector<std::pair<rhi::Format, rhi::PipelineHandle>> sprites; // one per target format

    [[nodiscard]] rhi::PipelineHandle kernel(std::string_view entry) const {
        const auto it = kernels.find(entry);
        return it != kernels.end() ? it->second : rhi::PipelineHandle{};
    }
};

struct CyveylVfxExtension::FluidState {
    VfxInstanceHandle instance{};
    u32 fluidIndex = 0;
    bool failed = false; // as EmitterState::failed
    FluidGridDesc desc{};
    std::vector<gpu::GpuFluidSource> sourceValues; // last sent to the sources buffer
    gpu::uint4 dims{};        // of the grid, as EmitterState::capacity
    bool initialized = false; // as EmitterState::initialized
    bool committedInitialized = false;
    u64 lastTick = 0;
    u64 committedTick = 0;
    std::vector<Owned> buffers;
    u32 descriptor = 0;
    u32 volumeRing[kMaxFrames]{};
    u32 vel = 0, velTmp = 0, scal = 0, scalTmp = 0, pressure = 0, pressureTmp = 0, aux = 0, sources = 0;
    std::array<rhi::PipelineHandle, 10> kernels{}; // of the shared programs
    rhi::PipelineHandle volume{};
    gpu::GpuFluidGridDesc packed{};
    BindVolume volumeParams{};
    bool hasVolume = false;
};

// Host-visible memory of one frame in flight, for the values that change while an effect plays. They
// are copied into the buffers of the effect on the GPU timeline: the frames still in flight keep theirs.
struct CyveylVfxExtension::UploadArena {
    Owned buffer{};
    u64 used = 0;
    std::vector<rhi::BufferHandle> outgrown; // still read by the frame that filled them
};

struct CyveylVfxExtension::Upload {
    rhi::BufferHandle source{}; // none: zeros
    u64 offset = 0;
    u64 size = 0;
    rhi::BufferHandle target{};
    u64 targetOffset = 0;
};

namespace {

template <class T>
bool sameBytes(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

} // namespace

// The buffers of the extension. Those of a finished effect wait here for the next one.
struct CyveylVfxExtension::Memory {
    struct Spare {
        Owned buffer{};
        u64 since = 0;
        u64 from = 0; // first frame that may use it: those in flight are done with it
    };
    rhi::Device& device;
    u64 budget = 0;
    u32 framesInFlight = 1;
    u64 frame = 1; // being recorded
    bool discarded = false; // the last one recorded
    std::vector<Spare> spares; // the oldest first
    std::vector<std::shared_ptr<LargeArrays>> large;
    std::vector<Owned> common;
    u32 zeros = kNoBuffer;      // in place of what an effect does not have: never written
    u32 descending = kNoBuffer; // n - 1, n - 2... 0: its end is the first dead list of any capacity
    u32 descendingCount = 0;
    u32 created = 0;

    // A bindless storage buffer (all CyNebyr buffers are storage buffers of the heap). Zeros when the host sees
    // it, anything otherwise: its first contents are written by the frame that uses it first.
    CyStatus allocate(std::vector<Owned>& list, u64 size, bool hostVisible, bool indirect, const std::string& name, u32& outIndex,
                      rhi::MemoryUsage memory = rhi::MemoryUsage::GpuOnly);
    CyStatus create(std::vector<Owned>& list, const rhi::BufferDesc& desc, u32& outIndex);
    CyStatus prepareCommon(u32 capacity);
    // `idle`: no frame ever used them.
    void recycle(std::vector<Owned>& list, bool idle = false);
    void retire(std::vector<Owned>& list);
    [[nodiscard]] u64 spareBytes() const;
    void trim();
    void destroyAll();
};

CyStatus CyveylVfxExtension::Memory::allocate(std::vector<Owned>& list, u64 size, bool hostVisible, bool indirect,
                                              const std::string& name, u32& outIndex, rhi::MemoryUsage memory) {
    rhi::BufferDesc desc;
    desc.size = size < 16 ? 16 : (size + 15) / 16 * 16;
    desc.usage = storageUsage(indirect);
    desc.memory = hostVisible ? (memory == rhi::MemoryUsage::GpuOnly ? rhi::MemoryUsage::CpuToGpu : memory) : memory;
    desc.registerBindless = true;
    desc.debugName = name;
    const auto spare = std::find_if(spares.begin(), spares.end(), [&](const Spare& s) {
        const rhi::BufferDesc& d = s.buffer.desc;
        return s.from <= frame && d.size == desc.size && d.usage == desc.usage && d.memory == desc.memory && d.debugName == name;
    });
    if (spare == spares.end()) {
        return create(list, desc, outIndex);
    }
    outIndex = static_cast<u32>(list.size());
    list.push_back(spare->buffer);
    spares.erase(spare);
    if (hostVisible) {
        std::memset(list.back().mapped, 0, desc.size);
    }
    return CyStatus::ok();
}

CyStatus CyveylVfxExtension::Memory::create(std::vector<Owned>& list, const rhi::BufferDesc& desc, u32& outIndex) {
    const bool hostVisible = desc.memory != rhi::MemoryUsage::GpuOnly;
    Owned o;
    o.desc = desc;
    auto r = device.createBuffer(o.desc);
    if (!r) {
        return r.status();
    }
    ++created;
    o.handle = r.value();
    outIndex = static_cast<u32>(list.size());
    list.push_back(o); // from now on the caller releases it, whatever happens next
    auto info = device.bufferInfo(o.handle);
    if (!info) {
        return info.status();
    }
    o.bindless = info.value().bindlessIndex;
    o.mapped = info.value().mappedData;
    if (o.mapped == nullptr && hostVisible) {
        auto m = device.mapBuffer(o.handle);
        if (m) {
            o.mapped = m.value();
        }
    }
    list.back() = o;
    if (!hostVisible) {
        return CyStatus::ok();
    }
    if (o.mapped == nullptr) {
        return cyError("a host-visible buffer could not be mapped");
    }
    std::memset(o.mapped, 0, o.desc.size);
    return CyStatus::ok();
}

// What every effect needs, for emitters of `capacity` particles.
CyStatus CyveylVfxExtension::Memory::prepareCommon(u32 capacity) {
    if (zeros == kNoBuffer) {
        constexpr std::array<u32, 64> kZeros{};
        CyStatus s = allocate(common, sizeof(kZeros), false, false, "CyNebyr.Zeros", zeros);
        if (s) s = device.uploadBuffer(common[zeros].handle, kZeros.data(), sizeof(kZeros));
        if (!s) {
            zeros = kNoBuffer;
            return s;
        }
    }
    if (capacity > descendingCount) {
        const u32 count = std::max(1024u, capacity > 0x80000000u ? capacity : std::bit_ceil(capacity));
        std::vector<Owned> grown;
        u32 index = 0;
        if (CyStatus s = allocate(grown, static_cast<u64>(count) * 4u, true, false, "CyNebyr.DeadList", index); !s) {
            retire(grown);
            return s;
        }
        auto* values = static_cast<u32*>(grown[index].mapped);
        for (u32 i = 0; i < count; ++i) {
            values[i] = count - 1u - i;
        }
        if (descending == kNoBuffer) {
            descending = static_cast<u32>(common.size());
            common.push_back(grown[index]);
        } else { // passes already recorded in this frame may read the former one
            spares.push_back({common[descending], frame, frame + framesInFlight});
            common[descending] = grown[index];
        }
        descendingCount = count;
    }
    return CyStatus::ok();
}

void CyveylVfxExtension::Memory::recycle(std::vector<Owned>& list, bool idle) {
    for (const Owned& o : list) {
        spares.push_back({o, frame, idle ? 0u : frame + framesInFlight});
    }
    list.clear();
}

// Destroyed once the frames in flight are done with them.
void CyveylVfxExtension::Memory::retire(std::vector<Owned>& list) {
    for (const Owned& o : list) {
        device.retireBuffer(o.handle);
    }
    list.clear();
}

u64 CyveylVfxExtension::Memory::spareBytes() const {
    u64 bytes = 0;
    for (const Spare& s : spares) {
        bytes += s.buffer.desc.size;
    }
    for (const std::shared_ptr<LargeArrays>& l : large) {
        bytes += l->idleSince != 0 ? l->buffer.front().desc.size : 0u;
    }
    return bytes;
}

// Gives back what is over the budget. Between two frames: a frame being recorded may use anything.
void CyveylVfxExtension::Memory::trim() {
    for (const std::shared_ptr<LargeArrays>& l : large) {
        if (l.use_count() > 1) {
            l->idleSince = 0;
        } else if (l->idleSince == 0) {
            l->idleSince = frame;
        }
    }
    u64 bytes = spareBytes();
    std::size_t old = 0;
    while (bytes > budget) {
        auto oldest = large.end();
        for (auto it = large.begin(); it != large.end(); ++it) {
            if ((*it)->idleSince != 0 && (oldest == large.end() || (*it)->idleSince < (*oldest)->idleSince)) {
                oldest = it;
            }
        }
        if (old < spares.size() && (oldest == large.end() || spares[old].since <= (*oldest)->idleSince)) {
            bytes -= spares[old].buffer.desc.size;
            device.retireBuffer(spares[old++].buffer.handle);
        } else {
            bytes -= (*oldest)->buffer.front().desc.size;
            retire((*oldest)->buffer);
            large.erase(oldest);
        }
    }
    spares.erase(spares.begin(), spares.begin() + static_cast<std::ptrdiff_t>(old));
}

void CyveylVfxExtension::Memory::destroyAll() {
    for (const Spare& s : spares) {
        device.destroyBuffer(s.buffer.handle);
    }
    for (const std::shared_ptr<LargeArrays>& l : large) {
        for (const Owned& o : l->buffer) {
            device.destroyBuffer(o.handle);
        }
    }
    for (const Owned& o : common) {
        device.destroyBuffer(o.handle);
    }
    spares.clear();
    large.clear();
    common.clear();
}

void CyveylVfxExtension::beginUploads(u32 slot) {
    UploadArena& arena = *uploads_[slot];
    for (const rhi::BufferHandle b : arena.outgrown) {
        device_->destroyBuffer(b);
    }
    arena.outgrown.clear();
    arena.used = 0;
}

CyStatus CyveylVfxExtension::stageUpload(u32 slot, const void* data, u64 size, rhi::BufferHandle target,
                                         std::vector<Upload>& out, u64 targetOffset) {
    UploadArena& arena = *uploads_[slot];
    if (arena.used + size > arena.buffer.desc.size) {
        std::vector<Owned> grown;
        u32 index = 0;
        const u64 wanted = std::max<u64>({size, arena.buffer.desc.size * 2u, 64u * 1024u});
        if (CyStatus s = memory_->allocate(grown, wanted, true, false, "CyNebyr.Uploads", index); !s) {
            memory_->retire(grown);
            return s;
        }
        if (arena.buffer.handle.valid()) {
            arena.outgrown.push_back(arena.buffer.handle);
        }
        arena.buffer = grown[index];
        arena.used = 0;
    }
    std::memcpy(static_cast<u8*>(arena.buffer.mapped) + arena.used, data, static_cast<std::size_t>(size));
    out.push_back({arena.buffer.handle, arena.used, size, target, targetOffset});
    arena.used += (size + 15u) / 16u * 16u;
    return CyStatus::ok();
}

void CyveylVfxExtension::recordUploads(rhi::CommandList& cmd, const std::vector<Upload>& uploads) {
    if (uploads.empty()) {
        return;
    }
    constexpr rhi::AccessFlags kShader = rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite;
    rhi::BarrierBatch before;
    before.memoryBarriers.push_back({rhi::PipelineStage::ComputeShader, kShader, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite});
    cmd.pipelineBarrier(before);
    bool cleared = false;
    for (const Upload& u : uploads) {
        if (!u.source.valid()) {
            cmd.fillBuffer(u.target, u.targetOffset, u.size, 0u);
            cleared = true;
        }
    }
    if (cleared) { // a buffer may be cleared, then partly written
        rhi::BarrierBatch between;
        between.memoryBarriers.push_back({rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite});
        cmd.pipelineBarrier(between);
    }
    for (const Upload& u : uploads) {
        if (u.source.valid()) {
            cmd.copyBuffer(u.source, u.target, u.size, u.offset, u.targetOffset);
        }
    }
    rhi::BarrierBatch after;
    after.memoryBarriers.push_back({rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite, rhi::PipelineStage::ComputeShader, kShader});
    cmd.pipelineBarrier(after);
}

CyveylVfxExtension::CyveylVfxExtension(VfxWorld& world, CyveylVfxExtensionConfig config)
    : world_(world), config_(std::move(config)) {
    if (config_.shaderCacheDir.empty()) {
        config_.shaderCacheDir = std::filesystem::temp_directory_path() / "cynebyr_cyveyl_cache";
    }
#if defined(CYNEBYR_SHADERS_DIR) && defined(CYNEBYR_SHARED_INCLUDE_DIR)
    if (config_.includeDirs.empty()) {
        config_.includeDirs = {CYNEBYR_SHADERS_DIR, CYNEBYR_SHARED_INCLUDE_DIR};
    }
#endif
#if defined(CYNEBYR_SLANGC_PATH)
    if (config_.slangc.empty()) {
        config_.slangc = CYNEBYR_SLANGC_PATH;
    }
#endif
}

CyveylVfxExtension::~CyveylVfxExtension() { onUnregister(); }

rr::RenderStageMask CyveylVfxExtension::getSupportedStages() const noexcept {
    return rr::RenderStageMask::PreCullCompute | rr::RenderStageMask::PreRayTrace |
           rr::RenderStageMask::TransparentAndVolumetric;
}

CyStatus CyveylVfxExtension::onRegister(rr::ExtensionContext& ctx) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.onRegister");
    device_ = &ctx.device;
    shaders_ = &ctx.shaderSystem;
    world_.queueGpuFrames(true); // frames and ticks each have their own pace
    recordedTick_ = 0;
    committedTick_ = 0;
    framesInFlight_ = ctx.maxFramesInFlight == 0 ? 1u : (ctx.maxFramesInFlight > kMaxFrames ? kMaxFrames : ctx.maxFramesInFlight);
    std::error_code ec;
    std::filesystem::create_directories(config_.shaderCacheDir, ec);
    for (std::unique_ptr<UploadArena>& arena : uploads_) {
        arena = std::make_unique<UploadArena>();
    }
    memory_ = std::make_unique<Memory>(*device_);
    memory_->budget = config_.spareBufferBytes;
    memory_->framesInFlight = framesInFlight_;
    stats_.createdBuffers = 0;
    stats_.spareBytes = 0;
    return CyStatus::ok();
}

void CyveylVfxExtension::onUnregister() {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.onUnregister");
    if (device_ == nullptr) {
        return;
    }
    (void)device_->waitIdle();
    for (auto& [key, e] : emitters_) {
        for (Owned& o : e->buffers) {
            device_->destroyBuffer(o.handle);
        }
    }
    for (auto& [key, f] : fluids_) {
        for (Owned& o : f->buffers) {
            device_->destroyBuffer(o.handle);
        }
    }
    for (std::unique_ptr<UploadArena>& arena : uploads_) {
        for (const rhi::BufferHandle b : arena->outgrown) {
            device_->destroyBuffer(b);
        }
        if (arena->buffer.handle.valid()) {
            device_->destroyBuffer(arena->buffer.handle);
        }
        arena.reset();
    }
    memory_->destroyAll();
    // The shaders stay registered: another extension of the same renderer may use them.
    for (auto& [stem, program] : programs_) {
        for (const auto& [entry, pipeline] : program->kernels) {
            device_->destroyPipeline(pipeline);
        }
        for (const auto& [format, pipeline] : program->sprites) {
            device_->destroyPipeline(pipeline);
        }
    }
    emitters_.clear();
    fluids_.clear();
    memory_.reset();
    programs_.clear();
    refusedPrograms_.clear();
    device_ = nullptr;
    shaders_ = nullptr;
}

// ---- shader compilation ------------------------------------------------------------------------
namespace {

struct ShaderJob {
    std::string entry;
    rhi::ShaderStage stage = rhi::ShaderStage::Compute;
    std::filesystem::path spv;
    Status status;
};

std::string shaderKey(const std::string& stem, const std::string& entry) { return "CyNebyr." + stem + "." + entry; }

// Writes `source`, precompiles entries in parallel with slangc (when available) and registers them
// in Cyveyl's ShaderSystem (which also owns hot reload from the .slang file). Registering a key again
// would destroy the shader in use: the stem names the source, hence what is there already is the same.
CyStatus compileAndRegister(cy::shader::ShaderSystem& shaders, const CyveylVfxExtensionConfig& cfg,
                            const std::string& stem, const std::string& source, std::vector<ShaderJob>& jobs,
                            const std::vector<std::string>& capabilities, u32& compiled) {
    std::erase_if(jobs, [&](const ShaderJob& j) { return shaders.getShader(shaderKey(stem, j.entry)).valid(); });
    if (jobs.empty()) {
        return CyStatus::ok();
    }
    const std::filesystem::path src = cfg.shaderCacheDir / (stem + ".slang");
    std::error_code ec;
    const bool same = std::filesystem::exists(src, ec) && readText(src) == source;
    if (!same) {
        if (const Status s = writeFile(src, source); !s) {
            return cyError(s.message());
        }
    }
    for (ShaderJob& j : jobs) {
        j.spv = cfg.shaderCacheDir / (stem + "." + j.entry + ".spv");
    }
    if (!cfg.slangc.empty()) {
        std::vector<std::thread> threads;
        for (ShaderJob& j : jobs) {
            if (same && std::filesystem::exists(j.spv, ec)) {
                continue;
            }
            threads.emplace_back([&j, &src, &cfg, &capabilities] {
                SlangcInvocation inv;
                inv.slangc = cfg.slangc;
                inv.source = src;
                inv.entryPoint = j.entry;
                inv.stage = j.stage == rhi::ShaderStage::Vertex ? ShaderStage::Vertex
                                                                : (j.stage == rhi::ShaderStage::Fragment ? ShaderStage::Fragment
                                                                                                         : ShaderStage::Compute);
                inv.output = j.spv;
                inv.includeDirs = cfg.includeDirs;
                inv.capabilities = capabilities;
                if (j.stage != rhi::ShaderStage::Compute) {
                    inv.defines.push_back("CYN_STORAGE_READONLY=1");
                }
                j.status = compileWithSlangc(inv);
            });
        }
        for (std::thread& t : threads) {
            t.join();
        }
        for (const ShaderJob& j : jobs) {
            if (!j.status) {
                return CyStatus::error(cy::StatusCode::ShaderCompileFailed, j.status.message());
            }
        }
    }
    for (const ShaderJob& j : jobs) {
        cy::shader::ShaderCompileRequest req;
        req.sourcePath = src;
        req.entryPoint = j.entry;
        req.stage = j.stage;
        req.includeDirs = cfg.includeDirs;
        req.capabilities = capabilities;
        if (j.stage != rhi::ShaderStage::Compute) {
            req.defines.push_back("CYN_STORAGE_READONLY=1");
        }
        if (std::filesystem::exists(j.spv, ec)) {
            req.precompiledSpirvPath = j.spv;
        }
        auto h = shaders.registerShader(shaderKey(stem, j.entry), req);
        if (!h) {
            return h.status();
        }
        ++compiled;
    }
    return CyStatus::ok();
}

} // namespace

CyveylVfxExtension::Program* CyveylVfxExtension::program(const std::string& kind, const std::string& source,
                                                         const std::vector<std::string>& entries, bool sprite,
                                                         const std::vector<std::string>& capabilities, CyStatus& status) {
    // Named by what it is made of, the source and the shader library: never by the name of an effect.
    const std::string stem =
        kind + "_cyveyl_" + hex64(cysokl::fnv1a64(source.data(), source.size(), shaderLibraryDigest(config_.includeDirs)));
    if (const auto it = programs_.find(stem); it != programs_.end()) {
        return it->second.get();
    }
    if (const auto it = refusedPrograms_.find(stem); it != refusedPrograms_.end()) {
        status = it->second; // every new effect of this source would compile it again, for nothing
        return nullptr;
    }
    std::vector<ShaderJob> jobs;
    for (const std::string& e : entries) {
        jobs.push_back({e, rhi::ShaderStage::Compute, {}, {}});
    }
    if (sprite) {
        jobs.push_back({"vsSprite", rhi::ShaderStage::Vertex, {}, {}});
        jobs.push_back({"fsSprite", rhi::ShaderStage::Fragment, {}, {}});
    }
    status = compileAndRegister(*shaders_, config_, stem, source, jobs, capabilities, stats_.compiledShaders);
    if (!status) {
        refusedPrograms_.emplace(stem, status);
        return nullptr;
    }
    auto p = std::make_unique<Program>();
    p->stem = stem;
    p->hasSprite = sprite;
    for (const std::string& e : entries) {
        auto pipeline = device_->createComputePipeline({shaders_->getShader(shaderKey(stem, e)), shaderKey(stem, e)});
        if (!pipeline) {
            status = pipeline.status();
            for (const auto& [entry, created] : p->kernels) {
                device_->destroyPipeline(created);
            }
            refusedPrograms_.emplace(stem, status);
            return nullptr;
        }
        p->kernels.emplace(e, pipeline.value());
    }
    return programs_.emplace(stem, std::move(p)).first->second.get();
}

rhi::PipelineHandle CyveylVfxExtension::spritePipeline(Program& p, rhi::Format format) {
    const std::lock_guard<std::mutex> lock(p.spriteMutex);
    for (const auto& [f, pipeline] : p.sprites) {
        if (f == format) {
            return pipeline;
        }
    }
    rhi::GraphicsPipelineDesc gd;
    gd.vertexShader = shaders_->getShader(shaderKey(p.stem, "vsSprite"));
    gd.fragmentShader = shaders_->getShader(shaderKey(p.stem, "fsSprite"));
    gd.colorFormats = {format};
    gd.blendMode = rhi::BlendMode::Additive;
    gd.debugName = "CyNebyr.Sprite." + p.stem;
    auto created = device_->createGraphicsPipeline(gd);
    // A refusal is kept too: trying again at every frame would not help.
    p.sprites.emplace_back(format, created ? created.value() : rhi::PipelineHandle{});
    if (!created) {
        CYN_TRACE_LOG(Error, "CyNebyr.Cyveyl", "Sprite pipeline refused");
    }
    return p.sprites.back().second;
}

void CyveylVfxExtension::reportFailure(std::string_view name, const CyStatus& why) {
    lastError_ = std::string(name) + ": " + why.message;
    CYN_TRACE_LOG(Error, "CyNebyr.Cyveyl", "An effect cannot run on the GPU, see CyveylVfxExtension::lastError()");
}

void CyveylVfxExtension::retryFailedEffects() {
    refusedPrograms_.clear();
    std::erase_if(emitters_, [](const auto& entry) { return entry.second->failed; });
    std::erase_if(fluids_, [](const auto& entry) { return entry.second->failed; });
}

// The states of the instances destroyed since the previous frame.
void CyveylVfxExtension::releaseFinished() {
    auto finished = [this](const auto& entry) {
        if (std::as_const(world_).system(entry.second->instance) != nullptr) {
            return false;
        }
        memory_->recycle(entry.second->buffers);
        return true;
    };
    std::erase_if(emitters_, finished);
    std::erase_if(fluids_, finished);
    memory_->trim();
    stats_.emitters = 0;
    stats_.fluids = 0;
    stats_.failedEffects = 0;
    for (const auto& [key, e] : emitters_) {
        ++(e->failed ? stats_.failedEffects : stats_.emitters);
    }
    for (const auto& [key, f] : fluids_) {
        ++(f->failed ? stats_.failedEffects : stats_.fluids);
    }
}

CyveylVfxExtension::EmitterState* CyveylVfxExtension::emitterState(const GpuEmitterFrame& frame) {
    std::unique_ptr<EmitterState>& state = emitters_[{frame.instance.value, frame.emitterIndex}];
    if (state == nullptr) {
        state = std::make_unique<EmitterState>();
        state->instance = frame.instance;
        state->emitterIndex = frame.emitterIndex;
        state->capacity = frame.constants.frame.w;
        state->eventCapacity = frame.constants.emitter.w;
        const VfxSystem* system = std::as_const(world_).system(frame.instance);
        const CyStatus s = system != nullptr ? createEmitter(*state, *system) : cyError("unknown effect");
        if (!s) {
            memory_->retire(state->buffers);
            state->large.reset();
            state->failed = true;
            reportFailure(state->name, s);
        }
        ++(state->failed ? stats_.failedEffects : stats_.emitters);
    }
    return state->failed ? nullptr : state.get();
}

CyStatus CyveylVfxExtension::createEmitter(EmitterState& state, const VfxSystem& system) {
    EmitterState* st = &state;
    if (st->emitterIndex >= system.emitters().size()) {
        return cyError("unknown emitter");
    }
    const VfxEmitter& emitter = system.emitters()[st->emitterIndex];
    st->name = emitter.name;

    SlangCodegenOptions options;
    options.limits = world_.config().limits;
    options.bindingModel = ShaderBindingModel::CyveylBindless;
    options.emitRenderEntryPoints = config_.renderSprites;
    options.spriteMotionVectors = false;
    const Status gs = SlangCodegen(options).generate(emitter, &system, static_cast<i32>(st->emitterIndex), st->shader);
    if (!gs) {
        return cyError(gs.message());
    }
    if (st->capacity == 0) {
        st->capacity = emitter.capacity;
        st->eventCapacity = st->shader.eventCapacity;
    }

    // ---- buffers ----
    Memory& d = *memory_;
    const u32 padded = AttributeLayout::paddedCapacity(st->capacity);
    const std::string base = "CyNebyr." + emitter.name + ".";
    CyStatus s = d.prepareCommon(st->capacity);
    for (u32 i = 0; i < kMaxFrames && s; ++i) {
        s = d.allocate(st->buffers, sizeof(gpu::GpuRenderConstants), true, false, base + "render" + std::to_string(i), st->render[i]);
    }
    if (s) s = d.allocate(st->buffers, sizeof(gpu::GpuFrameConstants), false, false, base + "frame", st->frame);
    if (s) s = d.allocate(st->buffers, static_cast<u64>(st->shader.layout.streamCount()) * padded * 4u, false, false, base + "attributes", st->attributes);
    if (s) s = d.allocate(st->buffers, gpu::CYN_COUNTER_COUNT * 4u, true, false, base + "counters", st->counters, rhi::MemoryUsage::GpuToCpu);
    if (s) s = d.allocate(st->buffers, static_cast<u64>(st->capacity) * 4u, false, false, base + "aliveA", st->alive[0]);
    if (s) s = d.allocate(st->buffers, static_cast<u64>(st->capacity) * 4u, false, false, base + "aliveB", st->alive[1]);
    if (s) s = d.allocate(st->buffers, static_cast<u64>(st->capacity) * 4u, false, false, base + "dead", st->dead);
    if (s) s = d.allocate(st->buffers, static_cast<u64>(st->shader.params.slotCount) * 16u, false, false, base + "params", st->params);
    if (s) s = d.allocate(st->buffers, sizeof(gpu::GpuIndirectArgs), false, true, base + "indirect", st->indirect);
    if (s && st->eventCapacity != 0) {
        s = d.allocate(st->buffers, static_cast<u64>(st->eventCapacity) * sizeof(gpu::GpuVfxEvent), false, false, base + "events", st->events);
    }
    if (const BindLight* bl = emitter.graph.find<BindLight>(); s && bl != nullptr) {
        const u64 maxLights = bl->maxLights == 0 ? 1u : bl->maxLights;
        st->hasLights = true;
        s = d.allocate(st->buffers, maxLights * sizeof(gpu::GpuLightParticle), false, false, base + "lights", st->lights);
    }
    if (const BindMesh* bm = emitter.graph.find<BindMesh>(); s && bm != nullptr && bm->exportToTlas != 0) {
        st->hasTlasExport = true;
        s = d.allocate(st->buffers, static_cast<u64>(st->capacity) * sizeof(gpu::GpuTlasInstance), false, false, base + "tlasInstances", st->tlas);
    }
    if (emitter.graph.find<BindRibbon>() != nullptr) {
        const u64 ribbons = std::max(st->shader.ribbonCount, 1u);
        const u64 cells = ribbons * std::max(st->shader.ribbonMaxSegments, 1u);
        if (s) s = d.allocate(st->buffers, cells * 8u, false, false, base + "ribbonTable", st->ribbonTable);
        if (s) s = d.allocate(st->buffers, ribbons * 4u, false, false, base + "ribbonHeads", st->ribbonHeads);
        if (s) s = d.allocate(st->buffers, cells * 2u * 48u, false, false, base + "ribbonVertices", st->ribbonVertices);
    }
    if (s) s = bindLargeArrays(*st, emitter);
    if (!s) {
        return s;
    }
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    counters[gpu::CYN_COUNTER_DEAD] = st->capacity;
    std::memcpy(st->buffers[st->counters].mapped, counters.data(), sizeof(counters));

    // ---- shaders / pipelines ----
    std::vector<std::string> entries;
    u32 spriteEntries = 0;
    for (const ShaderEntryPoint& ep : st->shader.entryPoints) {
        if (ep.stage == ShaderStage::Compute) {
            entries.push_back(ep.name); // the ribbon ones are not dispatched yet (future work)
        } else if (config_.renderSprites && (ep.name == "vsSprite" || ep.name == "fsSprite")) {
            ++spriteEntries;
        }
    }
    st->program = program("Emitter", st->shader.source, entries, spriteEntries == 2, st->shader.capabilities, s);
    return s;
}

CyveylVfxExtension::FluidState* CyveylVfxExtension::fluidState(const GpuFluidFrame& frame) {
    std::unique_ptr<FluidState>& state = fluids_[{frame.instance.value, frame.fluidIndex}];
    if (state == nullptr) {
        state = std::make_unique<FluidState>();
        state->instance = frame.instance;
        state->fluidIndex = frame.fluidIndex;
        state->dims = frame.desc.dims;
        const VfxSystem* system = std::as_const(world_).system(frame.instance);
        const CyStatus s = system != nullptr ? createFluid(*state, *system) : cyError("unknown effect");
        if (!s) {
            memory_->retire(state->buffers);
            state->failed = true;
            reportFailure(state->desc.name, s);
        }
        ++(state->failed ? stats_.failedEffects : stats_.fluids);
    }
    return state->failed ? nullptr : state.get();
}

CyStatus CyveylVfxExtension::createFluid(FluidState& state, const VfxSystem& system) {
    FluidState* st = &state;
    if (st->fluidIndex >= system.fluids().size()) {
        return cyError("unknown fluid");
    }
    st->desc = system.fluids()[st->fluidIndex];
    if (st->dims.x != 0) {
        st->desc.dimX = st->dims.x;
        st->desc.dimY = st->dims.y;
        st->desc.dimZ = st->dims.z;
    }
    for (const VfxEmitter& e : system.emitters()) {
        if (const BindVolume* bv = e.graph.find<BindVolume>(); bv != nullptr && bv->fluidName == st->desc.name) {
            st->volumeParams = *bv;
            st->hasVolume = true;
        }
    }
    Memory& d = *memory_;
    const u64 cells = st->desc.cellCount();
    const std::string base = "CyNebyr.Fluid." + st->desc.name + ".";
    CyStatus s = CyStatus::ok();
    for (u32 i = 0; i < kMaxFrames && s; ++i) {
        s = d.allocate(st->buffers, sizeof(gpu::GpuVolumeRenderDesc), true, false, base + "volume" + std::to_string(i), st->volumeRing[i]);
    }
    if (s) s = d.allocate(st->buffers, sizeof(gpu::GpuFluidGridDesc), false, false, base + "desc", st->descriptor);
    if (s) s = d.allocate(st->buffers, cells * 16u, false, false, base + "velocity", st->vel);
    if (s) s = d.allocate(st->buffers, cells * 16u, false, false, base + "velocityTmp", st->velTmp);
    if (s) s = d.allocate(st->buffers, cells * 16u, false, false, base + "scalars", st->scal);
    if (s) s = d.allocate(st->buffers, cells * 16u, false, false, base + "scalarsTmp", st->scalTmp);
    if (s) s = d.allocate(st->buffers, cells * 4u, false, false, base + "pressure", st->pressure);
    if (s) s = d.allocate(st->buffers, cells * 4u, false, false, base + "pressureTmp", st->pressureTmp);
    if (s) s = d.allocate(st->buffers, cells * 16u, false, false, base + "aux", st->aux);
    if (s) s = d.allocate(st->buffers, gpu::CYN_FLUID_MAX_SOURCES * sizeof(gpu::GpuFluidSource), false, false, base + "sources", st->sources);
    if (!s) {
        return s;
    }
    static const std::vector<std::string> kEntries = {"csFluidInject",     "csFluidAdvectVelocity", "csFluidAdvectScalars",
                                       "csFluidCombustion", "csFluidCurl",           "csFluidVorticity",
                                       "csFluidDivergence", "csFluidJacobiEven",     "csFluidJacobiOdd",
                                       "csFluidProject"};
    const Program* solver = program("FluidGrid2D3D", "#define CYN_BINDLESS 1\n#include \"cynebyr/FluidGrid2D3D.slang\"\n",
                                    kEntries, false, {}, s);
    if (solver == nullptr) {
        return s;
    }
    for (std::size_t i = 0; i < st->kernels.size(); ++i) {
        st->kernels[i] = solver->kernel(kEntries[i]);
    }
    if (config_.renderVolumes && st->hasVolume) {
        const Program* volume = program("VolumeRaymarch", "#define CYN_BINDLESS 1\n#include \"cynebyr/VolumeRaymarch.slang\"\n",
                                        {"csVolumeRaymarch"}, false, {}, s);
        if (volume == nullptr) {
            return s;
        }
        st->volume = volume->kernel("csVolumeRaymarch");
    }
    return s;
}

namespace {

std::vector<LargeArrays::Array> largeArraysOf(const VfxEmitter& emitter, const ParamLayout& layout) {
    std::vector<LargeArrays::Array> out;
    for (const ParamSlot& s : layout.slots) {
        if (s.kind != ParamKind::MeshTriangles && s.kind != ParamKind::VectorField) {
            continue;
        }
        LargeArrays::Array& a = out.emplace_back();
        a.kind = s.kind;
        a.count = s.auxCount;
        const VfxModule* m = s.moduleIndex < emitter.graph.size() ? &emitter.graph[s.moduleIndex] : nullptr;
        if (const auto* mesh = std::get_if<InitMeshSurface>(m)) {
            a.values = mesh->triangles;
        } else if (const auto* field = std::get_if<VectorField>(m)) {
            a.values = field->field.data;
        }
    }
    return out;
}

} // namespace

// Chooses the buffer of the meshes and vector fields of an emitter. They are shared arrays (SharedArray): one that
// was changed is another one, which spares looking at the values of those that were not.
CyStatus CyveylVfxExtension::bindLargeArrays(EmitterState& es, const VfxEmitter& emitter) {
    if (es.shader.params.auxCount == 0) {
        return CyStatus::ok();
    }
    using Array = LargeArrays::Array;
    std::vector<Array> now = largeArraysOf(emitter, es.shader.params);
    const auto same = [&now](const std::vector<Array>& known, auto&& equal) {
        return std::equal(now.begin(), now.end(), known.begin(), known.end(), [&](const Array& a, const Array& b) {
            return a.kind == b.kind && a.count == b.count && equal(a.values, b.values);
        });
    };
    if (es.large != nullptr && same(es.arrays, [](const auto& a, const auto& b) { return a.sharesWith(b); })) {
        return CyStatus::ok();
    }
    std::vector<std::shared_ptr<LargeArrays>>& all = memory_->large;
    const auto known = std::find_if(all.begin(), all.end(), [&](const std::shared_ptr<LargeArrays>& l) {
        return same(l->arrays, [](const auto& a, const auto& b) { return a == b; });
    });
    if (known != all.end()) {
        es.large = *known;
    } else {
        if (es.large == nullptr || es.large.use_count() > 2) { // 2: the list and this emitter
            auto created = std::make_shared<LargeArrays>();
            u32 index = 0;
            if (CyStatus s = memory_->allocate(created->buffer, static_cast<u64>(es.shader.params.auxCount) * 16u, false, false,
                                               "CyNebyr." + es.name + ".aux", index); !s) {
                memory_->retire(created->buffer);
                return s;
            }
            all.push_back(created);
            es.large = std::move(created);
        }
        es.large->arrays = now;
        es.large->sent = false;
        es.large->committed = false;
    }
    es.large->idleSince = 0;
    es.arrays = std::move(now);
    return CyStatus::ok();
}

Status CyveylVfxExtension::prepare(const VfxSystem& system, u32 instances) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.prepare");
    if (device_ == nullptr) {
        return Status::error(StatusCode::InvalidArgument, "extension not registered");
    }
    if (const GraphValidationResult valid = validateSystem(system, world_.config().limits); !valid.ok()) {
        return Status::error(StatusCode::ValidationFailed, valid.format());
    }
    std::vector<std::unique_ptr<EmitterState>> emitters;
    std::vector<std::unique_ptr<FluidState>> fluids;
    CyStatus s = CyStatus::ok();
    for (u32 n = 0; n < std::max(instances, 1u) && s; ++n) {
        for (u32 i = 0; i < system.emitters().size() && s; ++i) {
            if (system.emitters()[i].target == SimTarget::Cpu) {
                continue;
            }
            EmitterState& st = *emitters.emplace_back(std::make_unique<EmitterState>());
            st.emitterIndex = i;
            s = createEmitter(st, system);
            if (s && st.program->hasSprite) {
                (void)spritePipeline(*st.program, config_.hdrFormat);
            }
            if (s && st.large != nullptr && !st.large->sent) {
                std::vector<gpu::float4> params, aux;
                packParams(system.emitters()[i], st.shader.params, &system, params, aux);
                s = device_->uploadBuffer(st.large->buffer.front().handle, aux.data(), aux.size() * sizeof(gpu::float4));
                st.large->sent = st.large->committed = static_cast<bool>(s);
            }
            if (!s) {
                reportFailure(system.emitters()[i].name, s);
            }
        }
        for (u32 i = 0; i < system.fluids().size() && s; ++i) {
            if (system.fluids()[i].target == SimTarget::Cpu) {
                continue;
            }
            FluidState& st = *fluids.emplace_back(std::make_unique<FluidState>());
            st.fluidIndex = i;
            s = createFluid(st, system);
            if (!s) {
                reportFailure(system.fluids()[i].name, s);
            }
        }
    }
    for (std::unique_ptr<EmitterState>& st : emitters) {
        memory_->recycle(st->buffers, true);
    }
    for (std::unique_ptr<FluidState>& st : fluids) {
        memory_->recycle(st->buffers, true);
    }
    emitters.clear();
    memory_->trim();
    stats_.createdBuffers = memory_->created;
    stats_.spareBytes = memory_->spareBytes();
    return s ? Status::ok() : Status::error(StatusCode::GpuError, lastError_);
}

rg::RgBufferHandle CyveylVfxExtension::importOnce(rg::RenderGraph& graph, const void* ownedPtr) {
    const Owned& o = *static_cast<const Owned*>(ownedPtr);
    const u64 key = (static_cast<u64>(o.handle.generation) << 32u) | o.handle.index;
    const auto it = imported_.find(key);
    if (it != imported_.end()) {
        return it->second;
    }
    const rg::RgBufferHandle h = graph.importBuffer(o.desc.debugName, o.handle, o.desc, rhi::PipelineStage::AllCommands,
                                                    rhi::AccessFlags::MemoryRead | rhi::AccessFlags::MemoryWrite);
    imported_[key] = h;
    return h;
}

CyveylVfxExtension::EmitterState* CyveylVfxExtension::findEmitter(VfxInstanceHandle h, u32 index) const {
    const auto it = emitters_.find({h.value, index});
    return it != emitters_.end() && !it->second->failed ? it->second.get() : nullptr;
}

CyveylVfxExtension::FluidState* CyveylVfxExtension::findFluid(VfxInstanceHandle h, u32 index) const {
    const auto it = fluids_.find({h.value, index});
    return it != fluids_.end() && !it->second->failed ? it->second.get() : nullptr;
}

// ---- PreCullCompute: fluids then particles ------------------------------------------------------
CyStatus CyveylVfxExtension::recordSimulation(rg::RenderGraph& graph, const rr::FrameBlackboard& bb) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.recordSimulation");
    const u32 slot = bb.frameSlot % framesInFlight_;
    stats_.simulatedEmitters = 0;
    stats_.simulatedFluids = 0;
    stats_.valueUploads = 0;
    onFrameCommitted(slot); // the previous frame, unless it was reported lost
    memory_->frame += memory_->discarded ? 0u : 1u;
    memory_->discarded = false;
    beginUploads(slot);
    releaseFinished();

    // The ticks since the previous frame (none, or several), in order; in each, fluids before particles.
    // An effect that fails is reported and skipped: the others, and the frame, go on without it.
    const std::span<const GpuFluidFrame> fluidSteps = world_.gpuFluidFrames();
    const std::span<const GpuEmitterFrame> emitterSteps = world_.gpuFrames();
    auto fluidStep = fluidSteps.begin();
    auto emitterStep = emitterSteps.begin();
    while (fluidStep != fluidSteps.end() || emitterStep != emitterSteps.end()) {
        const u64 tick = std::min(fluidStep != fluidSteps.end() ? fluidStep->worldTick : ~0ull,
                                  emitterStep != emitterSteps.end() ? emitterStep->worldTick : ~0ull);
        const bool todo = tick > recordedTick_;
        for (; fluidStep != fluidSteps.end() && fluidStep->worldTick == tick; ++fluidStep) {
            if (todo) {
                recordFluidStep(graph, slot, *fluidStep);
            }
        }
        for (; emitterStep != emitterSteps.end() && emitterStep->worldTick == tick; ++emitterStep) {
            if (todo) {
                recordEmitterStep(graph, bb, slot, *emitterStep);
            }
        }
        recordedTick_ = std::max(recordedTick_, tick);
    }
    for (auto& [key, state] : emitters_) {
        recordExports(graph, bb, slot, *state);
    }
    stats_.createdBuffers = memory_->created;
    stats_.spareBytes = memory_->spareBytes();
    return CyStatus::ok();
}

void CyveylVfxExtension::onFrameCommitted(u32) noexcept {
    for (auto& [key, e] : emitters_) {
        e->committedParity = e->parity;
        e->committedTick = e->lastTick;
        e->committedInitialized = e->initialized;
        if (e->large != nullptr) {
            e->large->committed = e->large->sent;
        }
    }
    for (auto& [key, f] : fluids_) {
        f->committedTick = f->lastTick;
        f->committedInitialized = f->initialized;
    }
    committedTick_ = recordedTick_;
    world_.consumeGpuFrames(committedTick_);
}

// Nothing of what was recorded since the last committed frame ran: the next frame records it again.
void CyveylVfxExtension::onFrameDiscarded(u32) noexcept {
    for (auto& [key, e] : emitters_) {
        e->parity = e->committedParity;
        e->lastTick = e->committedTick;
        e->initialized = e->committedInitialized;
        e->paramValues.clear();
        if (e->large != nullptr) {
            e->large->sent = e->large->committed;
        }
    }
    for (auto& [key, f] : fluids_) {
        f->lastTick = f->committedTick;
        f->initialized = f->committedInitialized;
        f->sourceValues.clear();
    }
    if (memory_ != nullptr) {
        memory_->discarded = true;
    }
    recordedTick_ = committedTick_;
}

void CyveylVfxExtension::recordFluidStep(rg::RenderGraph& graph, u32 slot, const GpuFluidFrame& ff) {
    if (std::as_const(world_).system(ff.instance) == nullptr) {
        return; // destroyed since the tick
    }
    FluidState* fs = fluidState(ff);
    if (fs == nullptr) {
        return;
    }
    // Values may change in game, not the size of the grid (as CpuFluidSim::setDesc).
    const VfxSystem& system = *std::as_const(world_).system(ff.instance);
    FluidGridDesc live = system.fluids()[ff.fluidIndex];
    live.dimX = fs->desc.dimX;
    live.dimY = fs->desc.dimY;
    live.dimZ = fs->desc.dimZ;
    std::vector<Upload> uploads;
    if (live.validGrid()) {
        fs->desc = live;
        fs->packed = ff.desc;
        std::vector<gpu::GpuFluidSource> sources;
        packFluidSources(live, sources);
        if (!sameBytes(sources, fs->sourceValues)) {
            const CyStatus s = stageUpload(slot, sources.data(), sources.size() * sizeof(gpu::GpuFluidSource),
                                           fs->buffers[fs->sources].handle, uploads);
            if (!s) {
                reportFailure(fs->desc.name, s);
                return;
            }
            fs->sourceValues = std::move(sources);
            ++stats_.valueUploads;
        }
    } else {
        fs->packed.cellDt.y = ff.desc.cellDt.y;
        fs->packed.cellDt.w = ff.desc.cellDt.w;
    }
    for (const VfxEmitter& e : system.emitters()) {
        if (const BindVolume* bv = e.graph.find<BindVolume>(); bv != nullptr && bv->fluidName == fs->desc.name) {
            fs->volumeParams = *bv;
        }
    }
    CyStatus staged = stageUpload(slot, &fs->packed, sizeof(fs->packed), fs->buffers[fs->descriptor].handle, uploads);
    if (staged && !fs->initialized) {
        for (const u32 b : {fs->vel, fs->velTmp, fs->scalTmp, fs->pressure, fs->pressureTmp, fs->aux, fs->sources}) {
            uploads.push_back({{}, 0u, fs->buffers[b].desc.size, fs->buffers[b].handle, 0u});
        }
        // At rest, at the ambient temperature: one piece, copied as many times as needed.
        const std::vector<Vec4> rest(std::min<std::size_t>(fs->desc.cellCount(), 4096u), Vec4{0.0f, fs->desc.ambientTemperature, 0.0f, 0.0f});
        const u64 total = static_cast<u64>(fs->desc.cellCount()) * sizeof(Vec4);
        staged = stageUpload(slot, rest.data(), rest.size() * sizeof(Vec4), fs->buffers[fs->scal].handle, uploads);
        if (staged) {
            const Upload piece = uploads.back();
            for (u64 at = piece.size; at < total; at += piece.size) {
                uploads.push_back({piece.source, piece.offset, std::min(piece.size, total - at), piece.target, at});
            }
        }
    }
    if (!staged) {
        reportFailure(fs->desc.name, staged);
        return;
    }
    fs->initialized = true;
    gpu::GpuBindlessTable table{};
    setTable(table, gpu::CYN_TABLE_FLUID_DESC, fs->buffers[fs->descriptor].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_VEL, fs->buffers[fs->vel].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_VEL_TMP, fs->buffers[fs->velTmp].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_SCAL, fs->buffers[fs->scal].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_SCAL_TMP, fs->buffers[fs->scalTmp].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_PRESSURE, fs->buffers[fs->pressure].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_PRESSURE_TMP, fs->buffers[fs->pressureTmp].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_AUX, fs->buffers[fs->aux].bindless);
    setTable(table, gpu::CYN_TABLE_FLUID_SOURCES, fs->buffers[fs->sources].bindless);
    std::vector<rg::RgBufferHandle> handles;
    for (const Owned& o : fs->buffers) {
        handles.push_back(importOnce(graph, &o));
    }
    const u32 groups = (fs->desc.cellCount() + 63u) / 64u;
    const u32 jacobi = fs->packed.solver.x;
    graph.addPass(
        "CyNebyr.Fluid." + fs->desc.name, rhi::QueueType::Graphics,
        [handles](rg::PassBuilder& b) {
            for (const rg::RgBufferHandle h : handles) {
                b.writeBuffer(h, rhi::PipelineStage::ComputeShader | rhi::PipelineStage::Transfer,
                              rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::TransferWrite);
            }
            b.setSideEffect(true);
        },
        [fs, table, groups, jacobi, uploads](const rg::RenderGraphContext&, rhi::CommandList& cmd) {
            recordUploads(cmd, uploads);
            auto run = [&](u32 k) {
                cmd.bindComputePipeline(fs->kernels[k]);
                cmd.pushConstants(table);
                cmd.dispatch(groups, 1u, 1u);
                barrier(cmd);
            };
            for (u32 k = 0; k < 7; ++k) {
                run(k);
            }
            for (u32 i = 0; i < jacobi; i += 2) {
                run(7);
                run(8);
            }
            run(9);
        });
    fs->lastTick = ff.worldTick;
    ++stats_.simulatedFluids;
}

void CyveylVfxExtension::recordEmitterStep(rg::RenderGraph& graph, const rr::FrameBlackboard& bb, u32 slot, const GpuEmitterFrame& frame) {
    if (std::as_const(world_).system(frame.instance) == nullptr) {
        return; // destroyed since the tick
    }
    EmitterState* es = emitterState(frame);
    if (es == nullptr) {
        return;
    }
    // Looked up at every step: the parent may be declared after its child, and a parent or a fluid
    // paused by the distance only gets its buffers once it runs.
    const VfxSystem& system = *std::as_const(world_).system(frame.instance);
    const VfxEmitter& emitter = system.emitters()[frame.emitterIndex];
    const SpawnFromEvents* sfe = emitter.graph.find<SpawnFromEvents>();
    const SampleFluidVelocity* sfv = emitter.graph.find<SampleFluidVelocity>();
    const EmitterState* parent =
        sfe != nullptr ? findEmitter(frame.instance, static_cast<u32>(system.emitterIndex(sfe->sourceEmitter))) : nullptr;
    const FluidState* fluid =
        sfv != nullptr ? findFluid(frame.instance, static_cast<u32>(system.fluidIndex(sfv->fluidName))) : nullptr;
    // Camera rows / LWC offsets from Cyveyl's camera snapshot (authoritative for rendering).
    gpu::GpuFrameConstants c = frame.constants;
    const Vec3 simToCamera = cyskalyr::toCameraRelative(frame.simOrigin, bb.cameraUniforms.worldPosition);
    c.simToCamera = {simToCamera.x, simToCamera.y, simToCamera.z, 0.0f};
    for (u32 k = 0; k < 4; ++k) {
        c.viewProj[k] = column(bb.cameraUniforms.viewProj, k);
    }
    c.depthParams = {static_cast<f32>(bb.renderExtent.width), static_cast<f32>(bb.renderExtent.height), 0.0f,
                     bb.cameraUniforms.nearPlane};
    if (fluid != nullptr && fluid->lastTick == frame.worldTick) {
        c.emitter.z |= gpu::CYN_FRAME_FLAG_FLUID_VALID;
    }
    if (bb.tlasBindlessIndex != cy::kInvalidBindlessIndex) {
        c.emitter.z |= gpu::CYN_FRAME_FLAG_TLAS_VALID;
    }
    // Module values: setParam(), or fields written by the game through VfxWorld::system().
    std::vector<Upload> uploads;
    bool auxSent = false;
    {
        CyStatus s = bindLargeArrays(*es, emitter);
        const bool sendAux = s && es->large != nullptr && !es->large->sent;
        std::vector<gpu::float4> params;
        std::vector<gpu::float4> aux;
        if (fluid != nullptr) {
            es->shader.params.fluidDims = {fluid->desc.dimX, fluid->desc.dimY, fluid->desc.dimZ};
        }
        if (sendAux) {
            packParams(emitter, es->shader.params, &system, params, aux);
        } else {
            packParams(emitter, es->shader.params, &system, params);
        }
        const bool sendParams = !sameBytes(params, es->paramValues);
        if (s) s = stageUpload(slot, &c, sizeof(c), es->buffers[es->frame].handle, uploads);
        if (s && sendParams) {
            s = stageUpload(slot, params.data(), params.size() * sizeof(gpu::float4), es->buffers[es->params].handle, uploads);
        }
        if (s && sendAux) {
            s = stageUpload(slot, aux.data(), aux.size() * sizeof(gpu::float4), es->large->buffer.front().handle, uploads);
        }
        if (!s) {
            reportFailure(es->name, s);
            return;
        }
        if (sendParams) {
            es->paramValues = std::move(params);
            ++stats_.valueUploads;
        }
        if (sendAux) {
            es->large->sent = true;
            ++stats_.valueUploads;
        }
        auxSent = sendAux;
    }
    if (!es->initialized) {
        for (const u32 b : {es->attributes, es->alive[0], es->alive[1], es->indirect, es->events, es->lights, es->tlas,
                            es->ribbonTable, es->ribbonHeads, es->ribbonVertices}) {
            if (b != kNoBuffer) {
                uploads.push_back({{}, 0u, es->buffers[b].desc.size, es->buffers[b].handle, 0u});
            }
        }
        const u64 size = static_cast<u64>(es->capacity) * 4u;
        const Owned& numbers = memory_->common[memory_->descending];
        uploads.push_back({numbers.handle, static_cast<u64>(memory_->descendingCount) * 4u - size, size, es->buffers[es->dead].handle, 0u});
        es->initialized = true;
    }

    gpu::GpuBindlessTable t{};
    const u32 none = memory_->common[memory_->zeros].bindless;
    auto idx = [&](u32 o) { return o != kNoBuffer ? es->buffers[o].bindless : none; };
    setTable(t, gpu::CYN_TABLE_FRAME, idx(es->frame));
    setTable(t, gpu::CYN_TABLE_ATTRIBUTES, idx(es->attributes));
    setTable(t, gpu::CYN_TABLE_COUNTERS, idx(es->counters));
    setTable(t, gpu::CYN_TABLE_ALIVE_IN, idx(es->alive[es->parity]));
    setTable(t, gpu::CYN_TABLE_ALIVE_OUT, idx(es->alive[1u - es->parity]));
    setTable(t, gpu::CYN_TABLE_DEAD_LIST, idx(es->dead));
    setTable(t, gpu::CYN_TABLE_PARAMS, idx(es->params));
    setTable(t, gpu::CYN_TABLE_AUX, es->large != nullptr ? es->large->buffer.front().bindless : none);
    setTable(t, gpu::CYN_TABLE_EVENTS_OUT, idx(es->events));
    if (parent != nullptr && parent->events != kNoBuffer) {
        setTable(t, gpu::CYN_TABLE_EVENTS_IN, parent->buffers[parent->events].bindless);
        setTable(t, gpu::CYN_TABLE_EVENTS_IN_COUNT, parent->buffers[parent->counters].bindless);
    } else {
        setTable(t, gpu::CYN_TABLE_EVENTS_IN, none);
        setTable(t, gpu::CYN_TABLE_EVENTS_IN_COUNT, none);
    }
    setTable(t, gpu::CYN_TABLE_INDIRECT, idx(es->indirect));
    if (fluid != nullptr) {
        setTable(t, gpu::CYN_TABLE_FLUID_VELOCITY, fluid->buffers[fluid->vel].bindless);
    } else {
        setTable(t, gpu::CYN_TABLE_FLUID_VELOCITY, none);
    }
    setTable(t, gpu::CYN_TABLE_LIGHTS_OUT, idx(es->lights));
    setTable(t, gpu::CYN_TABLE_RENDER, idx(es->render[slot]));
    setTable(t, gpu::CYN_TABLE_RIBBON_TABLE, idx(es->ribbonTable));
    setTable(t, gpu::CYN_TABLE_RIBBON_HEADS, idx(es->ribbonHeads));
    setTable(t, gpu::CYN_TABLE_RIBBON_VERTICES, idx(es->ribbonVertices));
    setTable(t, gpu::CYN_TABLE_TLAS_INSTANCES, idx(es->tlas));
    setTable(t, gpu::CYN_TABLE_MESH_VERTICES, none);
    setTable(t, gpu::CYN_TABLE_DEPTH_TEXTURE, 0u);
    setTable(t, gpu::CYN_TABLE_NORMALS_TEXTURE, 0u);
    setTable(t, gpu::CYN_TABLE_HIZ_TEXTURE, 0u);
    setTable(t, gpu::CYN_TABLE_TLAS, bb.tlasBindlessIndex != cy::kInvalidBindlessIndex ? bb.tlasBindlessIndex : 0u);
    es->table = t;

    std::vector<rg::RgBufferHandle> handles;
    for (const Owned& o : es->buffers) {
        handles.push_back(importOnce(graph, &o));
    }
    if (parent != nullptr && parent->events != kNoBuffer) {
        handles.push_back(importOnce(graph, &parent->buffers[parent->events]));
        handles.push_back(importOnce(graph, &parent->buffers[parent->counters]));
    }
    if (fluid != nullptr) {
        handles.push_back(importOnce(graph, &fluid->buffers[fluid->vel]));
    }
    const rg::RgBufferHandle indirect = handles[es->indirect];
    const rhi::BufferHandle indirectBuffer = es->buffers[es->indirect].handle;
    rg::RgBufferHandle aux{}; // read, but by the step that sends it: other effects may have the same
    if (es->large != nullptr) {
        aux = importOnce(graph, &es->large->buffer.front());
        if (auxSent) {
            handles.push_back(aux);
        }
    }
    const bool readsAux = es->large != nullptr && !auxSent;
    graph.addPass(
        "CyNebyr.Simulate." + es->name, rhi::QueueType::Graphics,
        [handles, indirect, aux, readsAux](rg::PassBuilder& b) {
            if (readsAux) {
                b.readBuffer(aux, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
            }
            for (const rg::RgBufferHandle h : handles) {
                rhi::PipelineStage stage = rhi::PipelineStage::ComputeShader | rhi::PipelineStage::Transfer;
                rhi::AccessFlags access =
                    rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::TransferWrite;
                if (h.index == indirect.index) {
                    stage = stage | rhi::PipelineStage::DrawIndirect;
                    access = access | rhi::AccessFlags::IndirectCommandRead;
                }
                b.writeBuffer(h, stage, access);
            }
            b.setSideEffect(true);
        },
        [es, t, indirectBuffer, uploads](const rg::RenderGraphContext&, rhi::CommandList& cmd) {
            recordUploads(cmd, uploads);
            const Program& p = *es->program;
            constexpr u64 kDispatch = gpu::CYN_INDIRECT_DISPATCH_OFFSET_UINTS * 4u;
            auto bind = [&](rhi::PipelineHandle pipeline) {
                cmd.bindComputePipeline(pipeline);
                cmd.pushConstants(t);
            };
            bind(p.kernel("csBeginFrame"));
            cmd.dispatch(1u, 1u, 1u);
            barrier(cmd);
            bind(p.kernel("csUpdate"));
            cmd.dispatchIndirect(indirectBuffer, kDispatch);
            barrier(cmd);
            bind(p.kernel("csPrepareSpawn"));
            cmd.dispatch(1u, 1u, 1u);
            barrier(cmd);
            bind(p.kernel("csSpawn"));
            cmd.dispatchIndirect(indirectBuffer, kDispatch);
            barrier(cmd);
            bind(p.kernel("csEndFrame"));
            cmd.dispatch(1u, 1u, 1u);
            barrier(cmd);
        });
    es->parity ^= 1u;
    es->lastTick = frame.worldTick;
    es->simOrigin = frame.simOrigin;
    es->constants = c;
    ++stats_.simulatedEmitters;
}

// Lights and TLAS instances are relative to the camera: written at every frame, even without a new step.
void CyveylVfxExtension::recordExports(rg::RenderGraph& graph, const rr::FrameBlackboard& bb, u32 slot, EmitterState& es) {
    if (!drawable(es)) {
        return;
    }
    std::vector<rhi::PipelineHandle> kernels;
    for (const char* entry : {"csExportLights", "csExportTlasInstances"}) {
        if (const rhi::PipelineHandle k = es.program->kernel(entry); k.valid()) {
            kernels.push_back(k);
        }
    }
    if (kernels.empty()) {
        return;
    }
    const Vec3 simToCamera = cyskalyr::toCameraRelative(drawOrigin(es), bb.cameraUniforms.worldPosition);
    es.constants.simToCamera = {simToCamera.x, simToCamera.y, simToCamera.z, 0.0f};
    std::vector<Upload> uploads;
    CyStatus s = stageUpload(slot, &es.constants, sizeof(es.constants), es.buffers[es.frame].handle, uploads);
    for (const u32 counter : {gpu::CYN_COUNTER_LIGHTS, gpu::CYN_COUNTER_TLAS_INSTANCES}) { // the exports append
        const u32 zero = 0;
        if (s) s = stageUpload(slot, &zero, sizeof(zero), es.buffers[es.counters].handle, uploads, counter * sizeof(u32));
    }
    if (!s) {
        reportFailure(es.name, s);
        return;
    }
    gpu::GpuBindlessTable t = es.table;
    setTable(t, gpu::CYN_TABLE_ALIVE_OUT, es.buffers[es.alive[es.parity]].bindless); // the last one written
    std::vector<rg::RgBufferHandle> handles;
    for (const Owned& o : es.buffers) {
        handles.push_back(importOnce(graph, &o));
    }
    const rhi::BufferHandle indirectBuffer = es.buffers[es.indirect].handle;
    graph.addPass(
        "CyNebyr.Export." + es.name, rhi::QueueType::Graphics,
        [handles](rg::PassBuilder& b) {
            for (const rg::RgBufferHandle h : handles) {
                b.writeBuffer(h, rhi::PipelineStage::ComputeShader | rhi::PipelineStage::Transfer | rhi::PipelineStage::DrawIndirect,
                              rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::TransferWrite |
                                  rhi::AccessFlags::IndirectCommandRead);
            }
            b.setSideEffect(true);
        },
        [kernels, t, indirectBuffer, uploads](const rg::RenderGraphContext&, rhi::CommandList& cmd) {
            recordUploads(cmd, uploads);
            for (const rhi::PipelineHandle k : kernels) {
                cmd.bindComputePipeline(k);
                cmd.pushConstants(t);
                cmd.dispatchIndirect(indirectBuffer, gpu::CYN_INDIRECT_DISPATCH_OFFSET_UINTS * 4u);
                barrier(cmd);
            }
        });
}

// Has particles to show: simulated at least once, and not paused by its distance or the frustum.
bool CyveylVfxExtension::drawable(const EmitterState& es) const {
    return !es.failed && es.lastTick != 0 && world_.emitterInfo(es.instance, es.emitterIndex).active;
}

// The particles of a Local emitter go with their effect; the others stay where the last step left them.
WorldPos CyveylVfxExtension::drawOrigin(const EmitterState& es) const {
    const VfxSystem* system = std::as_const(world_).system(es.instance);
    return system != nullptr && system->emitters()[es.emitterIndex].space == SimSpace::Local ? world_.instancePosition(es.instance)
                                                                                             : es.simOrigin;
}

// ---- TransparentAndVolumetric: sprites + volumes into HDR --------------------------------------
CyStatus CyveylVfxExtension::recordTransparent(rg::RenderGraph& graph, const rr::FrameBlackboard& bb) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.recordTransparent");
    stats_.spriteDraws = 0;
    stats_.volumeDraws = 0;
    if (!bb.hdrColorTarget.valid()) {
        return CyStatus::ok();
    }
    const u32 slot = bb.frameSlot % framesInFlight_;
    const WorldPos camera = bb.cameraUniforms.worldPosition;
    const WorldPos prevCamera = bb.cameraUniforms.prevWorldPosition;
    const rg::RgTextureHandle hdr = bb.hdrColorTarget;
    const rg::RgTextureHandle depth = bb.depthBuffer;
    const cy::Extent2D extent{bb.renderExtent.width, bb.renderExtent.height};

    if (config_.renderSprites) {
        for (auto& [key, state] : emitters_) {
            EmitterState* es = state.get();
            if (!drawable(*es) || !es->program->hasSprite) {
                continue;
            }
            gpu::GpuRenderConstants rc{};
            for (u32 k = 0; k < 4; ++k) {
                rc.viewProj[k] = column(bb.cameraUniforms.viewProj, k);
                rc.prevViewProj[k] = column(bb.cameraUniforms.prevViewProj, k);
            }
            // Cyveyl's view matrix has the rows (forward, right, up) of the camera: rows 1 and 2.
            const cyskalyr::Mat4& v = bb.cameraUniforms.view;
            rc.cameraRight = {v.at(1, 0), v.at(1, 1), v.at(1, 2), 0.0f};
            rc.cameraUp = {v.at(2, 0), v.at(2, 1), v.at(2, 2), bb.cameraUniforms.deltaTime};
            const WorldPos simOrigin = drawOrigin(*es);
            const Vec3 s2c = cyskalyr::toCameraRelative(simOrigin, camera);
            const Vec3 ps2c = cyskalyr::toCameraRelative(simOrigin, prevCamera);
            rc.simToCamera = {s2c.x, s2c.y, s2c.z, 0.0f};
            rc.prevSimToCamera = {ps2c.x, ps2c.y, ps2c.z, 0.0f};
            rc.viewport = {static_cast<f32>(extent.width), static_cast<f32>(extent.height), bb.cameraUniforms.nearPlane, 0.0f};
            rc.params = {bb.cameraUniforms.frameIndex, 0u, 0u, 0u};
            std::memcpy(es->buffers[es->render[slot]].mapped, &rc, sizeof(rc));
            gpu::GpuBindlessTable t = es->table;
            // After the simulation pass the freshly written alive list is the one the renderer reads.
            setTable(t, gpu::CYN_TABLE_ALIVE_OUT, es->buffers[es->alive[es->parity]].bindless);
            setTable(t, gpu::CYN_TABLE_RENDER, es->buffers[es->render[slot]].bindless);
            std::vector<rg::RgBufferHandle> handles;
            for (const Owned& o : es->buffers) {
                handles.push_back(importOnce(graph, &o));
            }
            const rg::RgBufferHandle indirect = handles[es->indirect];
            const rhi::BufferHandle indirectBuffer = es->buffers[es->indirect].handle;
            rhi::Device* device = device_;
            graph.addPass(
                "CyNebyr.Sprites." + es->name, rhi::QueueType::Graphics,
                [handles, indirect, hdr](rg::PassBuilder& b) {
                    b.readWriteColorAttachment(hdr);
                    for (const rg::RgBufferHandle h : handles) {
                        if (h.index == indirect.index) {
                            b.readBuffer(h, rhi::PipelineStage::DrawIndirect, rhi::AccessFlags::IndirectCommandRead);
                        } else {
                            b.readBuffer(h, rhi::PipelineStage::VertexShader | rhi::PipelineStage::FragmentShader,
                                         rhi::AccessFlags::ShaderRead);
                        }
                    }
                    b.setSideEffect(true);
                },
                [this, es, t, indirectBuffer, hdr, extent, device](const rg::RenderGraphContext& ctx, rhi::CommandList& cmd) {
                    const rhi::TextureHandle target = ctx.texture(hdr);
                    auto info = device->textureInfo(target);
                    if (!info) {
                        return;
                    }
                    const rhi::PipelineHandle pipeline = spritePipeline(*es->program, info.value().format);
                    if (!pipeline.valid()) {
                        return;
                    }
                    rhi::RenderingInfo ri;
                    ri.renderArea = {{0, 0}, extent};
                    rhi::RenderingAttachment a;
                    a.texture = target;
                    a.layout = rhi::TextureLayout::ColorAttachment;
                    a.loadOp = rhi::LoadOp::Load;
                    a.storeOp = rhi::StoreOp::Store;
                    ri.colorAttachments.push_back(a);
                    cmd.beginRendering(ri);
                    cmd.setViewport({0.0f, 0.0f, static_cast<f32>(extent.width), static_cast<f32>(extent.height), 0.0f, 1.0f});
                    cmd.setScissor({{0, 0}, extent});
                    cmd.bindGraphicsPipeline(pipeline);
                    cmd.pushConstants(t);
                    cmd.drawIndirect(indirectBuffer, gpu::CYN_INDIRECT_DRAW_OFFSET_UINTS * 4u, 1u, 16u);
                    cmd.endRendering();
                });
            ++stats_.spriteDraws;
        }
    }

    if (config_.renderVolumes) {
        for (auto& [key, state] : fluids_) {
            FluidState* fs = state.get();
            // An active fluid is stepped at every tick.
            if (fs->failed || fs->lastTick == 0 || fs->lastTick != world_.tickCount() || !fs->volume.valid()) {
                continue;
            }
            // The rays are brought to the axes and units of the effect, where the grid is straight.
            const VfxPlacement placement = world_.instancePlacement(fs->instance);
            const Vec3 gridMin = placement.toEffect(cyskalyr::toCameraRelative(world_.instancePosition(fs->instance), camera)) + fs->desc.origin;
            gpu::GpuVolumeRenderDesc vd{};
            const Vec3 ext = fs->desc.extent();
            vd.gridMinCamRel = {gridMin.x, gridMin.y, gridMin.z, fs->desc.cellSize};
            vd.gridMaxCamRel = {gridMin.x + ext.x, gridMin.y + ext.y, gridMin.z + ext.z,
                                fs->desc.cellSize * 0.75f};
            vd.extinction = {fs->volumeParams.extinction, fs->volumeParams.albedo, fs->volumeParams.emissionScale, 0.001f};
            const Vec3 l = placement.turnBack(cyskalyr::normalizeOr(config_.volumeLightDir, cyskalyr::Vec3::up()));
            vd.lightDir = {l.x, l.y, l.z, 4.0f};
            vd.lightColor = {config_.volumeLightColor.x, config_.volumeLightColor.y, config_.volumeLightColor.z,
                             config_.volumeAmbient};
            for (u32 k = 0; k < 4; ++k) {
                const gpu::float4 c = column(bb.cameraUniforms.invViewProj, k);
                const Vec3 xyz = placement.toEffect({c.x, c.y, c.z});
                vd.invViewProj[k] = {xyz.x, xyz.y, xyz.z, c.w};
            }
            vd.params = {extent.width, extent.height, 256u, 1u};
            std::memcpy(fs->buffers[fs->volumeRing[slot]].mapped, &vd, sizeof(vd));
            const rg::RgBufferHandle volH = importOnce(graph, &fs->buffers[fs->volumeRing[slot]]);
            const rg::RgBufferHandle scalH = importOnce(graph, &fs->buffers[fs->scal]);
            const rg::RgBufferHandle gridH = importOnce(graph, &fs->buffers[fs->descriptor]);
            gpu::GpuBindlessTable t{};
            setTable(t, gpu::CYN_TABLE_VOLUME_DESC, fs->buffers[fs->volumeRing[slot]].bindless);
            setTable(t, gpu::CYN_TABLE_VOLUME_SCALARS, fs->buffers[fs->scal].bindless);
            setTable(t, gpu::CYN_TABLE_VOLUME_GRID, fs->buffers[fs->descriptor].bindless);
            rhi::Device* device = device_;
            const bool hasDepth = depth.valid();
            graph.addPass(
                "CyNebyr.Volume." + fs->desc.name, rhi::QueueType::Graphics,
                [hdr, depth, hasDepth, volH, scalH, gridH](rg::PassBuilder& b) {
                    b.writeStorageTexture(hdr, rhi::PipelineStage::ComputeShader);
                    if (hasDepth) {
                        b.readSampledTexture(depth, rhi::PipelineStage::ComputeShader);
                    }
                    b.readBuffer(volH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
                    b.readBuffer(scalH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
                    b.readBuffer(gridH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
                    b.setSideEffect(true);
                },
                [fs, t, hdr, depth, hasDepth, extent, device](const rg::RenderGraphContext& ctx, rhi::CommandList& cmd) {
                    gpu::GpuBindlessTable table = t;
                    auto hi = device->textureInfo(ctx.texture(hdr));
                    if (!hi || hi.value().bindlessStorageIndex == cy::kInvalidBindlessIndex) {
                        return;
                    }
                    setTable(table, gpu::CYN_TABLE_VOLUME_HDR, hi.value().bindlessStorageIndex);
                    u32 depthIndex = cy::kInvalidBindlessIndex;
                    if (hasDepth) {
                        auto di = device->textureInfo(ctx.texture(depth));
                        if (di) {
                            depthIndex = di.value().bindlessSampledIndex;
                        }
                    }
                    if (depthIndex == cy::kInvalidBindlessIndex) {
                        return; // the ray-march always tests opaque occlusion
                    }
                    setTable(table, gpu::CYN_TABLE_VOLUME_DEPTH, depthIndex);
                    cmd.bindComputePipeline(fs->volume);
                    cmd.pushConstants(table);
                    cmd.dispatch((extent.width + 7u) / 8u, (extent.height + 7u) / 8u, 1u);
                });
            ++stats_.volumeDraws;
        }
    }
    return CyStatus::ok();
}

CyStatus CyveylVfxExtension::recordPasses(rr::RenderStage stage, rg::RenderGraph& graph, const rr::FrameBlackboard& bb) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.recordPasses");
    if (device_ == nullptr) {
        return cyError("extension not registered");
    }
    if (importedGraph_ != &graph || importedFrame_ != bb.cameraUniforms.frameIndex) {
        imported_.clear();
        importedGraph_ = &graph;
        importedFrame_ = bb.cameraUniforms.frameIndex;
    }
    switch (stage) {
    case rr::RenderStage::PreCullCompute: return recordSimulation(graph, bb);
    case rr::RenderStage::PreRayTrace:
        // Light particles (ReSTIR DI) and TLAS instance records were written by the simulation
        // pass; they are published through lightBuffer() / tlasInstanceBuffer().
        return CyStatus::ok();
    case rr::RenderStage::TransparentAndVolumetric: return recordTransparent(graph, bb);
    default: return CyStatus::ok();
    }
}

Status CyveylVfxExtension::readCounters(VfxInstanceHandle instance, u32 emitterIndex,
                                        std::array<u32, gpu::CYN_COUNTER_COUNT>& out) {
    const EmitterState* es = findEmitter(instance, emitterIndex);
    if (es == nullptr || device_ == nullptr) {
        return Status::error(StatusCode::NotFound, "emitter has no GPU state yet");
    }
    const CyStatus s = device_->readBuffer(es->buffers[es->counters].handle, out.data(), sizeof(u32) * out.size());
    return s ? Status::ok() : Status::error(StatusCode::GpuError, s.message);
}

rhi::BufferHandle CyveylVfxExtension::lightBuffer(VfxInstanceHandle instance, u32 emitterIndex) const {
    const EmitterState* es = findEmitter(instance, emitterIndex);
    return es != nullptr && es->hasLights ? es->buffers[es->lights].handle : rhi::BufferHandle{};
}

rhi::BufferHandle CyveylVfxExtension::tlasInstanceBuffer(VfxInstanceHandle instance, u32 emitterIndex) const {
    const EmitterState* es = findEmitter(instance, emitterIndex);
    return es != nullptr && es->hasTlasExport ? es->buffers[es->tlas].handle : rhi::BufferHandle{};
}

rhi::BufferHandle CyveylVfxExtension::fluidScalarsBuffer(VfxInstanceHandle instance, u32 fluidIndex) const {
    const FluidState* fs = findFluid(instance, fluidIndex);
    return fs != nullptr ? fs->buffers[fs->scal].handle : rhi::BufferHandle{};
}

} // namespace cynebyr::integration
