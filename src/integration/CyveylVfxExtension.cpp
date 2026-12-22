#include "../core/Trace.h"
#include "cynebyr/integration/CyveylVfxExtension.h"
#include "../core/Prelude.h"
#include "../core/System.h"

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/fluid/CpuFluidSim.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <functional>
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

constexpr u32 kDispatchArgs = gpu::CYN_INDIRECT_DISPATCH_OFFSET_UINTS * 4u;
constexpr u32 kMaxReadEvents = 4096; // of a step: more would be read for nothing

constexpr std::array<const char*, 3> kVertexEntries = {"vsSprite", "vsRibbon", "vsMesh"}; // by CyveylVfxExtension::Draw
constexpr std::array<const char*, 3> kFragmentEntries = {"fsSprite", "fsRibbon", "fsMesh"};

// Sampled by the shaders of `stage`. Cyveyl's descriptor of a depth image expects this layout.
void readDepth(rg::PassBuilder& b, rg::RgTextureHandle depth, rhi::Format format, rhi::PipelineStage stage) {
    b.readTexture(depth, stage, rhi::AccessFlags::ShaderRead,
                  rhi::isDepthFormat(format) ? rhi::TextureLayout::DepthStencilReadOnly : rhi::TextureLayout::ShaderReadOnly);
}

rhi::RenderingInfo renderingInto(rhi::TextureHandle color, const cy::Extent2D& extent) {
    rhi::RenderingInfo ri;
    ri.renderArea = {{0, 0}, extent};
    rhi::RenderingAttachment a;
    a.texture = color;
    a.layout = rhi::TextureLayout::ColorAttachment;
    a.loadOp = rhi::LoadOp::Load;
    a.storeOp = rhi::StoreOp::Store;
    ri.colorAttachments.push_back(a);
    return ri;
}

void setWholeView(rhi::CommandList& cmd, const cy::Extent2D& extent) {
    cmd.setViewport({0.0f, 0.0f, static_cast<f32>(extent.width), static_cast<f32>(extent.height), 0.0f, 1.0f});
    cmd.setScissor({{0, 0}, extent});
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
    u32 render[kDraws][kMaxFrames]{}; // of what it draws
    std::vector<gpu::float4> paramValues; // last sent to the params buffer
    std::shared_ptr<LargeArrays> large;   // null without any
    std::vector<LargeArrays::Array> arrays; // of the emitter when `large` was chosen
    u32 attributes = 0, counters = 0, alive[2]{}, dead = 0, params = 0, indirect = 0;
    u32 events = kNoBuffer, lights = kNoBuffer, tlas = kNoBuffer, ribbonTable = kNoBuffer, ribbonHeads = kNoBuffer,
        ribbonVertices = kNoBuffer;
    u32 sortPairs = kNoBuffer, sortArgs = kNoBuffer, sorted = kNoBuffer; // once its sprites hide what is behind (kBlendAlpha)
    u32 meshArgs = kNoBuffer;
    bool drawSorted = false;  // in this frame
    bool sortRefused = false; // no second try before retryFailedEffects()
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
    std::array<bool, kDraws> draws{};
    struct Variant { // a refused pipeline is kept too: trying again at every frame would not help
        Draw kind = Draw::Sprite;
        u32 blend = 0;
        rhi::Format color = rhi::Format::Undefined;
        rhi::Format depth = rhi::Format::Undefined;
        rhi::PipelineHandle pipeline{};
    };
    std::vector<Variant> variants;

    [[nodiscard]] bool has(Draw kind) const { return draws[static_cast<std::size_t>(kind)]; }

    [[nodiscard]] rhi::PipelineHandle kernel(std::string_view entry) const {
        const auto it = kernels.find(entry);
        return it != kernels.end() ? it->second : rhi::PipelineHandle{};
    }
};

struct CyveylVfxExtension::Mesh {
    std::vector<Owned> buffer; // one: position + u, normal + v of each corner
    u32 corners = 0;
};

// The counters and events of a step, copied where the host reads them once the frame ran.
struct CyveylVfxExtension::EventReadback {
    std::vector<Owned> buffer; // one
    u32 capacity = 0;          // events it has room for
    u64 instance = 0;
    SystemId system{};
    WorldPos simOrigin{};
};

struct CyveylVfxExtension::ParticleDraw {
    Draw kind = Draw::Sprite;
    u32 materialId = 0;
    u32 blend = kBlendAdditive;
    u32 vertices = 0;  // ribbons: per instance
    u32 instances = 0;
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
    return rr::RenderStageMask::PreCullCompute | rr::RenderStageMask::PreRayTrace | rr::RenderStageMask::OpaqueLighting |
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
    stats_.droppedEvents = 0;
    for (std::size_t i = 0; i < kDraws; ++i) {
        rhi::SamplerDesc sd;
        sd.addressU = static_cast<Draw>(i) != Draw::Sprite ? rhi::SamplerAddressMode::Repeat : rhi::SamplerAddressMode::ClampToEdge;
        sd.addressV = static_cast<Draw>(i) == Draw::Mesh ? rhi::SamplerAddressMode::Repeat : rhi::SamplerAddressMode::ClampToEdge;
        sd.debugName = "CyNebyr.Sampler" + std::to_string(i);
        auto sampler = device_->createSampler(sd);
        if (!sampler) {
            return sampler.status();
        }
        samplers_[i] = sampler.value();
    }
    return CyStatus::ok();
}

void CyveylVfxExtension::onUnregister() {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.onUnregister");
    if (device_ == nullptr) {
        return;
    }
    (void)device_->waitIdle();
    for (u32 i = 1; i <= framesInFlight_; ++i) { // the oldest frame first
        collectEvents((recordedSlot_ + i) % framesInFlight_);
    }
    for (rhi::SamplerHandle& sampler : samplers_) {
        if (sampler.valid()) {
            device_->destroySampler(sampler);
        }
        sampler = {};
    }
    for (auto& [id, mesh] : meshes_) {
        for (const Owned& o : mesh->buffer) {
            device_->destroyBuffer(o.handle);
        }
    }
    meshes_.clear();
    materials_.clear();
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
        for (const Program::Variant& v : program->variants) {
            if (v.pipeline.valid()) {
                device_->destroyPipeline(v.pipeline);
            }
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

std::vector<ShaderEntryPoint> computeEntries(std::initializer_list<const char*> names) {
    std::vector<ShaderEntryPoint> out;
    for (const char* name : names) {
        out.push_back({name, ShaderStage::Compute, 64u});
    }
    return out;
}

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
    const bool same = std::filesystem::exists(src, ec) && readFile(src) == source;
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
                                                         const std::vector<ShaderEntryPoint>& entries,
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
    for (const ShaderEntryPoint& e : entries) {
        jobs.push_back({e.name,
                        e.stage == ShaderStage::Vertex     ? rhi::ShaderStage::Vertex
                        : e.stage == ShaderStage::Fragment ? rhi::ShaderStage::Fragment
                                                           : rhi::ShaderStage::Compute,
                        {},
                        {}});
    }
    status = compileAndRegister(*shaders_, config_, stem, source, jobs, capabilities, stats_.compiledShaders);
    if (!status) {
        refusedPrograms_.emplace(stem, status);
        return nullptr;
    }
    auto p = std::make_unique<Program>();
    p->stem = stem;
    for (const ShaderEntryPoint& e : entries) {
        if (e.stage != ShaderStage::Compute) {
            for (std::size_t i = 0; i < kDraws; ++i) {
                p->draws[i] = p->draws[i] || e.name == kVertexEntries[i];
            }
            continue;
        }
        auto pipeline = device_->createComputePipeline({shaders_->getShader(shaderKey(stem, e.name)), shaderKey(stem, e.name)});
        if (!pipeline) {
            status = pipeline.status();
            for (const auto& [entry, created] : p->kernels) {
                device_->destroyPipeline(created);
            }
            refusedPrograms_.emplace(stem, status);
            return nullptr;
        }
        p->kernels.emplace(e.name, pipeline.value());
    }
    return programs_.emplace(stem, std::move(p)).first->second.get();
}

rhi::PipelineHandle CyveylVfxExtension::drawPipeline(Program& p, Draw kind, u32 blend, rhi::Format color, rhi::Format depth) {
    for (const Program::Variant& v : p.variants) {
        if (v.kind == kind && v.blend == blend && v.color == color && v.depth == depth) {
            return v.pipeline;
        }
    }
    rhi::GraphicsPipelineDesc gd;
    gd.vertexShader = shaders_->getShader(shaderKey(p.stem, kVertexEntries[static_cast<std::size_t>(kind)]));
    gd.fragmentShader = shaders_->getShader(shaderKey(p.stem, kFragmentEntries[static_cast<std::size_t>(kind)]));
    gd.colorFormats = {color};
    if (kind == Draw::Mesh) {
        gd.depthFormat = depth;
        gd.depthTestEnable = true;
        gd.depthWriteEnable = true;
        gd.blendMode = rhi::BlendMode::Opaque;
    } else {
        gd.blendMode = blend == kBlendAlpha ? rhi::BlendMode::AlphaBlend : rhi::BlendMode::Additive;
    }
    gd.debugName = "CyNebyr." + p.stem + "." + kVertexEntries[static_cast<std::size_t>(kind)];
    auto created = device_->createGraphicsPipeline(gd);
    p.variants.push_back({kind, blend, color, depth, created ? created.value() : rhi::PipelineHandle{}});
    if (!created) {
        CYN_TRACE_LOG(Error, "CyNebyr.Cyveyl", "Drawing pipeline refused");
    }
    return p.variants.back().pipeline;
}

void CyveylVfxExtension::reportFailure(std::string_view name, const CyStatus& why) {
    lastError_ = std::string(name) + ": " + why.message;
    CYN_TRACE_LOG(Error, "CyNebyr.Cyveyl", "An effect cannot run on the GPU, see CyveylVfxExtension::lastError()");
}

void CyveylVfxExtension::retryFailedEffects() {
    refusedPrograms_.clear();
    std::erase_if(emitters_, [](const auto& entry) { return entry.second->failed; });
    for (auto& [key, state] : emitters_) {
        state->sortRefused = false;
    }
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
    options.emitRenderEntryPoints = config_.renderSprites || config_.renderRibbons || config_.renderMeshes;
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
    const BindSprite* sprite = config_.renderSprites ? emitter.graph.find<BindSprite>() : nullptr;
    const BindRibbon* ribbon = config_.renderRibbons ? emitter.graph.find<BindRibbon>() : nullptr;
    const BindMesh* mesh = config_.renderMeshes ? emitter.graph.find<BindMesh>() : nullptr;
    const std::array<bool, kDraws> draws = {sprite != nullptr, ribbon != nullptr, mesh != nullptr};
    for (u32 i = 0; i < kDraws * kMaxFrames && s; ++i) {
        if (draws[i / kMaxFrames]) {
            s = d.allocate(st->buffers, sizeof(gpu::GpuRenderConstants), true, false, base + "render" + std::to_string(i),
                           st->render[i / kMaxFrames][i % kMaxFrames]);
        }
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
    if (ribbon != nullptr) {
        const u64 ribbons = std::max(st->shader.ribbonCount, 1u);
        const u64 cells = ribbons * std::max(st->shader.ribbonMaxSegments, 1u);
        if (s) s = d.allocate(st->buffers, cells * 8u, false, false, base + "ribbonTable", st->ribbonTable);
        if (s) s = d.allocate(st->buffers, ribbons * 4u, false, false, base + "ribbonHeads", st->ribbonHeads);
        if (s) s = d.allocate(st->buffers, cells * 2u * 48u, false, false, base + "ribbonVertices", st->ribbonVertices);
    }
    if (s && mesh != nullptr) {
        s = d.allocate(st->buffers, 16u, false, true, base + "meshArgs", st->meshArgs);
    }
    if (s && sprite != nullptr && sprite->blend == kBlendAlpha) {
        s = prepareSort(*st);
    }
    if (s) s = bindLargeArrays(*st, emitter);
    if (!s) {
        return s;
    }
    std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
    counters[gpu::CYN_COUNTER_DEAD] = st->capacity;
    std::memcpy(st->buffers[st->counters].mapped, counters.data(), sizeof(counters));

    // ---- shaders / pipelines ----
    std::vector<ShaderEntryPoint> entries;
    for (const ShaderEntryPoint& ep : st->shader.entryPoints) {
        bool wanted = ep.stage == ShaderStage::Compute;
        for (std::size_t i = 0; i < kDraws; ++i) {
            wanted = wanted || (draws[i] && (ep.name == kVertexEntries[i] || ep.name == kFragmentEntries[i]));
        }
        if (wanted) {
            entries.push_back(ep);
        }
    }
    st->program = program("Emitter", st->shader.source, entries, st->shader.capabilities, s);
    return s;
}

// The shaders and the memory that put the particles of an emitter in order.
CyStatus CyveylVfxExtension::prepareSort(EmitterState& es) {
    CyStatus s = CyStatus::ok();
    static const std::vector<ShaderEntryPoint> kEntries = computeEntries(
        {"csSortBegin", "csSortKeys", "csSortBlocks", "csSortFlip", "csSortDisperse", "csSortMergeBlocks", "csSortWrite"});
    if (program("ParticleSort", "#define CYN_BINDLESS 1\n#include \"cynebyr/ParticleSort.slang\"\n", kEntries, {}, s) == nullptr) {
        return s;
    }
    const std::string base = "CyNebyr." + es.name + ".";
    const u64 capacity = es.capacity;
    u32 pairs = kNoBuffer, args = kNoBuffer, sorted = kNoBuffer;
    s = memory_->allocate(es.buffers, capacity * 8u, false, false, base + "sortPairs", pairs);
    if (s) s = memory_->allocate(es.buffers, static_cast<u64>(gpu::CYN_SORT_ARGS_COUNT) * 16u, false, true, base + "sortArgs", args);
    if (s) s = memory_->allocate(es.buffers, capacity * 4u, false, false, base + "sorted", sorted);
    if (s) {
        es.sortPairs = pairs;
        es.sortArgs = args;
        es.sorted = sorted;
    }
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
    static const std::vector<ShaderEntryPoint> kEntries = computeEntries(
        {"csFluidInject", "csFluidAdvectVelocity", "csFluidAdvectScalars", "csFluidCombustion", "csFluidCurl",
         "csFluidVorticity", "csFluidDivergence", "csFluidJacobiEven", "csFluidJacobiOdd", "csFluidProject"});
    const Program* solver = program("FluidGrid2D3D", "#define CYN_BINDLESS 1\n#include \"cynebyr/FluidGrid2D3D.slang\"\n",
                                    kEntries, {}, s);
    if (solver == nullptr) {
        return s;
    }
    for (std::size_t i = 0; i < st->kernels.size(); ++i) {
        st->kernels[i] = solver->kernel(kEntries[i].name);
    }
    if (config_.renderVolumes && st->hasVolume) {
        const Program* volume = program("VolumeRaymarch", "#define CYN_BINDLESS 1\n#include \"cynebyr/VolumeRaymarch.slang\"\n",
                                        computeEntries({"csVolumeRaymarch"}), {}, s);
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

void CyveylVfxExtension::setMaterial(u32 materialId, const CyveylVfxMaterial& material) { materials_[materialId] = material; }

void CyveylVfxExtension::removeMaterial(u32 materialId) { materials_.erase(materialId); }

Status CyveylVfxExtension::setMesh(u32 meshId, const CyveylVfxMesh& mesh) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.setMesh");
    if (device_ == nullptr) {
        return Status::error(StatusCode::InvalidArgument, "extension not registered");
    }
    const std::size_t points = mesh.positions.size();
    const std::size_t corners = mesh.indices.empty() ? points : mesh.indices.size();
    if (corners == 0 || corners % 3 != 0 || corners > 0xFFFFFFFFu || (!mesh.normals.empty() && mesh.normals.size() != points) ||
        (!mesh.uvs.empty() && mesh.uvs.size() != points) ||
        std::any_of(mesh.indices.begin(), mesh.indices.end(), [points](u32 i) { return i >= points; })) {
        return Status::error(StatusCode::InvalidArgument, "a mesh needs triangles, and normals and uvs for every position or none");
    }
    const auto at = [&mesh](std::size_t corner) { return mesh.indices.empty() ? corner : mesh.indices[corner]; };
    std::vector<gpu::float4> vertices;
    vertices.reserve(corners * 2);
    for (std::size_t c = 0; c < corners; ++c) {
        const std::size_t first = c / 3 * 3;
        const Vec3 p = mesh.positions[at(c)];
        const Vec3 a = mesh.positions[at(first)];
        const Vec3 face = cyskalyr::cross(mesh.positions[at(first + 1)] - a, mesh.positions[at(first + 2)] - a);
        const Vec3 n = mesh.normals.empty() ? cyskalyr::normalizeOr(face, Vec3::up()) : mesh.normals[at(c)];
        const cyskalyr::Vec2 uv = mesh.uvs.empty() ? cyskalyr::Vec2{} : mesh.uvs[at(c)];
        vertices.push_back({p.x, p.y, p.z, uv.x});
        vertices.push_back({n.x, n.y, n.z, uv.y});
    }
    auto created = std::make_unique<Mesh>();
    created->corners = static_cast<u32>(corners);
    u32 index = 0;
    CyStatus s = memory_->allocate(created->buffer, vertices.size() * sizeof(gpu::float4), false, false, "CyNebyr.Mesh", index);
    if (s) s = device_->uploadBuffer(created->buffer[index].handle, vertices.data(), vertices.size() * sizeof(gpu::float4));
    if (!s) {
        memory_->retire(created->buffer);
        return Status::error(StatusCode::GpuError, s.message);
    }
    removeMesh(meshId);
    meshes_[meshId] = std::move(created);
    return Status::ok();
}

void CyveylVfxExtension::removeMesh(u32 meshId) {
    if (const auto it = meshes_.find(meshId); it != meshes_.end()) {
        memory_->retire(it->second->buffer); // once the frames in flight are done with it
        meshes_.erase(it);
    }
}

void CyveylVfxExtension::collectEvents(u32 slot) {
    std::vector<VfxEvent> events;
    for (EventReadback& r : readbacks_[slot]) {
        const u8* data = static_cast<const u8*>(r.buffer.front().mapped);
        std::array<u32, gpu::CYN_COUNTER_COUNT> counters{};
        std::memcpy(counters.data(), data, sizeof(counters));
        const u32 made = counters[gpu::CYN_COUNTER_EVENTS];
        const u32 count = std::min(made, r.capacity);
        stats_.droppedEvents += counters[gpu::CYN_COUNTER_EVENTS_DROPPED];
        std::vector<gpu::GpuVfxEvent> read(count);
        std::memcpy(read.data(), data + sizeof(counters), count * sizeof(gpu::GpuVfxEvent));
        if (read.size() > config_.maxEventsPerStep) { // as EventReadbackRing
            std::nth_element(read.begin(), read.begin() + config_.maxEventsPerStep, read.end(), [](const auto& a, const auto& b) {
                return a.velocitySpeed.w != b.velocitySpeed.w ? a.velocitySpeed.w > b.velocitySpeed.w : a.particleId < b.particleId;
            });
            stats_.droppedEvents += read.size() - config_.maxEventsPerStep;
            read.resize(config_.maxEventsPerStep);
        }
        // The GPU writes them in no order.
        std::sort(read.begin(), read.end(), [](const auto& a, const auto& b) {
            return a.particleId != b.particleId ? a.particleId < b.particleId : a.type < b.type;
        });
        for (const gpu::GpuVfxEvent& e : read) {
            VfxEvent& out = events.emplace_back(fromGpuEvent(e));
            out.instance = r.instance;
            out.system = r.system;
            out.worldPosition = cyskalyr::toWorld(out.position, r.simOrigin);
        }
        memory_->recycle(r.buffer, true);
    }
    readbacks_[slot].clear();
    stats_.readEvents = static_cast<u32>(events.size());
    world_.postEvents(events);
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
            if (s) {
                const auto& graph = system.emitters()[i].graph;
                if (st.program->has(Draw::Sprite)) {
                    (void)drawPipeline(*st.program, Draw::Sprite, graph.find<BindSprite>()->blend, config_.hdrFormat, rhi::Format::Undefined);
                }
                if (st.program->has(Draw::Ribbon)) {
                    (void)drawPipeline(*st.program, Draw::Ribbon, graph.find<BindRibbon>()->blend, config_.hdrFormat, rhi::Format::Undefined);
                }
                if (st.program->has(Draw::Mesh)) {
                    (void)drawPipeline(*st.program, Draw::Mesh, 0u, config_.hdrFormat, config_.depthFormat);
                }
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
    stats_.sortedEmitters = 0;
    stats_.spriteDraws = 0; // here: some modes of Cyveyl draw without one of the stages below
    stats_.ribbonDraws = 0;
    stats_.meshDraws = 0;
    stats_.volumeDraws = 0;
    onFrameCommitted(slot); // the previous frame, unless it was reported lost
    memory_->frame += memory_->discarded ? 0u : 1u;
    memory_->discarded = false;
    beginUploads(slot);
    collectEvents(slot);
    recordedSlot_ = slot;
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
        for (EventReadback& r : readbacks_[recordedSlot_]) {
            memory_->recycle(r.buffer, true);
        }
        readbacks_[recordedSlot_].clear();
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
        for (const u32 b : {es->attributes, es->alive[0], es->alive[1], es->indirect, es->events, es->lights, es->tlas}) {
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
    setTable(t, gpu::CYN_TABLE_RENDER, none); // what draws has its own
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
    // Hybrid: the game hears of the events, a few frames later.
    rhi::BufferHandle readback{};
    u64 readBytes = 0;
    if ((c.emitter.z & gpu::CYN_FRAME_FLAG_EVENTS_TO_CPU) != 0u && es->events != kNoBuffer && world_.config().events != nullptr) {
        EventReadback r;
        r.capacity = std::min(es->eventCapacity, kMaxReadEvents);
        r.instance = frame.instance.value;
        r.system = system.id();
        r.simOrigin = frame.simOrigin;
        readBytes = static_cast<u64>(r.capacity) * sizeof(gpu::GpuVfxEvent);
        u32 index = 0;
        const CyStatus s = memory_->allocate(r.buffer, gpu::CYN_COUNTER_COUNT * 4u + readBytes, true, false, "CyNebyr.EventReadback",
                                             index, rhi::MemoryUsage::GpuToCpu);
        if (s) {
            readback = r.buffer[index].handle;
            readbacks_[slot].push_back(std::move(r));
        } else { // the effect goes on without them
            memory_->retire(r.buffer);
            reportFailure(es->name, s);
        }
    }
    const rhi::BufferHandle countersBuffer = es->buffers[es->counters].handle;
    const rhi::BufferHandle eventsBuffer = readback.valid() ? es->buffers[es->events].handle : rhi::BufferHandle{};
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
        [es, t, indirectBuffer, uploads, readback, readBytes, countersBuffer,
         eventsBuffer](const rg::RenderGraphContext&, rhi::CommandList& cmd) {
            recordUploads(cmd, uploads);
            const Program& p = *es->program;
            constexpr u64 kDispatch = kDispatchArgs;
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
            if (readback.valid()) {
                constexpr u64 kCounters = gpu::CYN_COUNTER_COUNT * 4u;
                rhi::BarrierBatch before;
                before.memoryBarriers.push_back({rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderWrite,
                                                 rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferRead});
                cmd.pipelineBarrier(before);
                cmd.copyBuffer(countersBuffer, readback, kCounters);
                cmd.copyBuffer(eventsBuffer, readback, readBytes, 0u, kCounters);
                rhi::BarrierBatch after;
                after.memoryBarriers.push_back({rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                                rhi::PipelineStage::Host, rhi::AccessFlags::HostRead});
                cmd.pipelineBarrier(after);
            }
        });
    es->parity ^= 1u;
    es->lastTick = frame.worldTick;
    es->simOrigin = frame.simOrigin;
    es->constants = c;
    ++stats_.simulatedEmitters;
}

// All of this depends on the camera: written at every frame, even without a new step.
void CyveylVfxExtension::recordExports(rg::RenderGraph& graph, const rr::FrameBlackboard& bb, u32 slot, EmitterState& es) {
    es.drawSorted = false;
    const VfxEmitter* emitter = drawable(es) ? liveEmitter(es) : nullptr;
    if (emitter == nullptr) {
        return;
    }
    struct Dispatch {
        rhi::PipelineHandle pipeline{};
        gpu::GpuBindlessTable table{};
        rhi::BufferHandle args{}; // none: `groups`
        u64 offset = 0;
        u32 groups = 0;
    };
    std::vector<Dispatch> work;
    const Vec3 simToCamera = cyskalyr::toCameraRelative(drawOrigin(es), bb.cameraUniforms.worldPosition);
    const rhi::BufferHandle indirectBuffer = es.buffers[es.indirect].handle;
    gpu::GpuBindlessTable t = es.table;
    setTable(t, gpu::CYN_TABLE_ALIVE_OUT, es.buffers[es.alive[es.parity]].bindless); // the last one written
    for (const char* entry : {"csExportLights", "csExportTlasInstances"}) {
        if (const rhi::PipelineHandle k = es.program->kernel(entry); k.valid()) {
            work.push_back({k, t, indirectBuffer, kDispatchArgs, 0u});
        }
    }
    if (es.program->has(Draw::Ribbon)) {
        const u32 groups = (std::max(es.shader.ribbonCount, 1u) * std::max(es.shader.ribbonMaxSegments, 1u) + 63u) / 64u;
        work.push_back({es.program->kernel("csRibbonClear"), t, {}, 0u, groups});
        work.push_back({es.program->kernel("csRibbonScatter"), t, indirectBuffer, kDispatchArgs, 0u});
        work.push_back({es.program->kernel("csRibbonBuild"), t, {}, 0u, groups});
    }
    const BindSprite* sprite = es.program->has(Draw::Sprite) ? emitter->graph.find<BindSprite>() : nullptr;
    if (sprite != nullptr && sprite->blend == kBlendAlpha) {
        CyStatus s = CyStatus::ok();
        if (es.sorted == kNoBuffer && !es.sortRefused) { // it was additive until now
            s = prepareSort(es);
            es.sortRefused = !s;
        }
        if (!s) {
            reportFailure(es.name, s);
        }
        if (es.sorted != kNoBuffer) { // else drawn in the order it has
            const auto sorter = std::find_if(programs_.begin(), programs_.end(), [](const auto& p) { return p.first.starts_with("ParticleSort_"); });
            const Program& p = *sorter->second;
            const rhi::BufferHandle args = es.buffers[es.sortArgs].handle;
            gpu::GpuBindlessTable st{};
            setTable(st, gpu::CYN_TABLE_SORT_ALIVE, es.buffers[es.alive[es.parity]].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_ATTRIBUTES, es.buffers[es.attributes].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_COUNTERS, es.buffers[es.counters].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_PAIRS, es.buffers[es.sortPairs].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_SORTED, es.buffers[es.sorted].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_ARGS, es.buffers[es.sortArgs].bindless);
            setTable(st, gpu::CYN_TABLE_SORT_STREAM, es.shader.layout.stream(AttributeId::Position));
            setTable(st, gpu::CYN_TABLE_SORT_PADDED_CAPACITY, AttributeLayout::paddedCapacity(es.capacity));
            // The fourth row of the matrix gives the depth of a place relative to the camera.
            const cyskalyr::Mat4& m = bb.cameraUniforms.viewProj;
            const std::array<f32, 4> toDepth = {m.at(3, 0), m.at(3, 1), m.at(3, 2),
                                                m.at(3, 0) * simToCamera.x + m.at(3, 1) * simToCamera.y + m.at(3, 2) * simToCamera.z + m.at(3, 3)};
            for (u32 i = 0; i < 4; ++i) {
                setTable(st, gpu::CYN_TABLE_SORT_DEPTH + i, std::bit_cast<u32>(toDepth[i]));
            }
            const auto pass = [&](const char* entry, u32 index, u32 block = 0u) {
                setTable(st, gpu::CYN_TABLE_SORT_BLOCK, block);
                work.push_back({p.kernel(entry), st, args, index * 16ull, 0u});
            };
            work.push_back({p.kernel("csSortBegin"), st, {}, 0u, 1u});
            pass("csSortKeys", 0u);
            pass("csSortBlocks", 1u);
            u32 level = 1u;
            for (u64 half = gpu::CYN_SORT_LOCAL_BLOCK; half < es.capacity; half *= 2u, ++level) {
                pass("csSortFlip", level * 2u, static_cast<u32>(half * 2u));
                for (u64 part = half; part > gpu::CYN_SORT_LOCAL_BLOCK; part /= 2u) {
                    pass("csSortDisperse", level * 2u, static_cast<u32>(part));
                }
                pass("csSortMergeBlocks", level * 2u + 1u);
            }
            pass("csSortWrite", 0u);
            es.drawSorted = true;
            ++stats_.sortedEmitters;
        }
    }
    if (work.empty()) {
        return;
    }
    es.constants.simToCamera = {simToCamera.x, simToCamera.y, simToCamera.z, 0.0f};
    std::vector<Upload> uploads;
    CyStatus s = stageUpload(slot, &es.constants, sizeof(es.constants), es.buffers[es.frame].handle, uploads);
    for (const u32 counter : {gpu::CYN_COUNTER_LIGHTS, gpu::CYN_COUNTER_TLAS_INSTANCES}) { // the exports append
        const u32 zero = 0;
        if (s) s = stageUpload(slot, &zero, sizeof(zero), es.buffers[es.counters].handle, uploads, counter * sizeof(u32));
    }
    if (!s) {
        reportFailure(es.name, s);
        es.drawSorted = false;
        return;
    }
    std::vector<rg::RgBufferHandle> handles;
    for (const Owned& o : es.buffers) {
        handles.push_back(importOnce(graph, &o));
    }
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
        [work, uploads](const rg::RenderGraphContext&, rhi::CommandList& cmd) {
            recordUploads(cmd, uploads);
            for (const Dispatch& d : work) {
                cmd.bindComputePipeline(d.pipeline);
                cmd.pushConstants(d.table);
                if (d.args.valid()) {
                    cmd.dispatchIndirect(d.args, d.offset);
                } else {
                    cmd.dispatch(d.groups, 1u, 1u);
                }
                barrier(cmd);
            }
        });
}

// The emitter as the game has it now.
const VfxEmitter* CyveylVfxExtension::liveEmitter(const EmitterState& es) const {
    const VfxSystem* system = std::as_const(world_).system(es.instance);
    return system != nullptr && es.emitterIndex < system->emitters().size() ? &system->emitters()[es.emitterIndex] : nullptr;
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

// ---- OpaqueLighting: meshes. TransparentAndVolumetric: sprites, ribbons, volumes ----------------
void CyveylVfxExtension::recordDraw(rg::RenderGraph& graph, const rr::FrameBlackboard& bb, EmitterState& es, const ParticleDraw& draw) {
    const u32 slot = bb.frameSlot % framesInFlight_;
    const std::size_t kind = static_cast<std::size_t>(draw.kind);
    const bool isMesh = draw.kind == Draw::Mesh;
    const Mesh* mesh = nullptr;
    if (isMesh) {
        const auto known = meshes_.find(liveEmitter(es)->graph.find<BindMesh>()->meshId);
        if (known == meshes_.end()) {
            return;
        }
        mesh = known->second.get();
    }
    const rg::RgTextureHandle hdr = bb.hdrColorTarget;
    const rg::RgTextureHandle depth = bb.depthBuffer;
    const rhi::Format depthFormat = graph.textureFormat(depth);
    const rhi::PipelineHandle pipeline =
        drawPipeline(*es.program, draw.kind, draw.blend, graph.textureFormat(hdr), isMesh ? depthFormat : rhi::Format::Undefined);
    if (!pipeline.valid()) {
        return;
    }
    const cy::Extent2D extent{bb.renderExtent.width, bb.renderExtent.height};

    gpu::GpuRenderConstants rc{};
    for (u32 k = 0; k < 4; ++k) {
        rc.viewProj[k] = column(bb.cameraUniforms.viewProj, k);
        rc.prevViewProj[k] = column(bb.cameraUniforms.prevViewProj, k);
    }
    // Cyveyl's view matrix has the rows (forward, right, up) of the camera: rows 1 and 2.
    const cyskalyr::Mat4& v = bb.cameraUniforms.view;
    rc.cameraRight = {v.at(1, 0), v.at(1, 1), v.at(1, 2), 0.0f};
    rc.cameraUp = {v.at(2, 0), v.at(2, 1), v.at(2, 2), bb.cameraUniforms.deltaTime};
    const WorldPos simOrigin = drawOrigin(es);
    const Vec3 s2c = cyskalyr::toCameraRelative(simOrigin, bb.cameraUniforms.worldPosition);
    const Vec3 ps2c = cyskalyr::toCameraRelative(simOrigin, bb.cameraUniforms.prevWorldPosition);
    rc.simToCamera = {s2c.x, s2c.y, s2c.z, 0.0f};
    rc.prevSimToCamera = {ps2c.x, ps2c.y, ps2c.z, 0.0f};
    rc.viewport = {static_cast<f32>(extent.width), static_cast<f32>(extent.height), bb.cameraUniforms.nearPlane, 0.0f};
    rc.params = {bb.cameraUniforms.frameIndex, draw.blend == kBlendAlpha ? gpu::CYN_RENDER_FLAG_STRAIGHT_ALPHA : 0u, 0u, 0u};
    if (const auto m = materials_.find(draw.materialId); m != materials_.end()) {
        const auto info = device_->textureInfo(m->second.texture);
        const u32 sampler = device_->getSamplerBindlessIndex(m->second.sampler.valid() ? m->second.sampler : samplers_[kind]);
        if (info && info.value().bindlessSampledIndex != cy::kInvalidBindlessIndex && sampler != cy::kInvalidBindlessIndex) {
            rc.params.z = info.value().bindlessSampledIndex + 1u;
            rc.params.w = sampler;
        }
    }
    if (isMesh) {
        Vec3 direction = config_.volumeLightDir;
        Vec3 light = config_.volumeLightColor;
        if (bb.scene != nullptr) {
            const std::vector<cy::scene::LightDesc>& lights = bb.scene->lights();
            const auto sun = std::find_if(lights.begin(), lights.end(), [](const cy::scene::LightDesc& l) {
                return l.type == cy::scene::LightType::Directional;
            });
            light = sun != lights.end() ? sun->color * (sun->intensity / bb.scene->luminanceUnit()) : Vec3{};
            direction = sun != lights.end() ? sun->direction : direction;
        }
        const Vec3 d = cyskalyr::normalizeOr(direction, Vec3::up());
        rc.params.y |= gpu::CYN_RENDER_FLAG_SUN;
        rc.sunDirection = {d.x, d.y, d.z, config_.volumeAmbient};
        rc.sunColor = {light.x, light.y, light.z, 0.0f};
    }

    const Owned& constants = es.buffers[es.render[kind][slot]];
    gpu::GpuBindlessTable t = es.table;
    // After the simulation pass the freshly written alive list is the one the renderer reads.
    setTable(t, gpu::CYN_TABLE_ALIVE_OUT, es.buffers[draw.kind == Draw::Sprite && es.drawSorted ? es.sorted : es.alive[es.parity]].bindless);
    setTable(t, gpu::CYN_TABLE_RENDER, constants.bindless);
    std::vector<rg::RgBufferHandle> handles;
    for (const Owned& o : es.buffers) {
        handles.push_back(importOnce(graph, &o));
    }
    if (mesh != nullptr) {
        setTable(t, gpu::CYN_TABLE_MESH_VERTICES, mesh->buffer.front().bindless);
        handles.push_back(importOnce(graph, &mesh->buffer.front()));
    }
    const u32 indirect = handles[es.indirect].index;
    const u32 meshArgs = es.meshArgs != kNoBuffer ? handles[es.meshArgs].index : kNoBuffer;
    const rhi::BufferHandle indirectBuffer = es.buffers[es.indirect].handle;
    const rhi::BufferHandle meshArgsBuffer = isMesh ? es.buffers[es.meshArgs].handle : rhi::BufferHandle{};
    const u32 corners = mesh != nullptr ? mesh->corners : 0u;
    rhi::Device* device = device_;
    constexpr std::array<const char*, kDraws> kNames = {"CyNebyr.Sprites.", "CyNebyr.Ribbons.", "CyNebyr.Meshes."};
    graph.addPass(
        kNames[kind] + es.name, rhi::QueueType::Graphics,
        [handles, indirect, meshArgs, hdr, depth, depthFormat, isMesh](rg::PassBuilder& b) {
            b.readWriteColorAttachment(hdr);
            if (isMesh) {
                b.writeDepthAttachment(depth);
            } else if (depth.valid()) {
                readDepth(b, depth, depthFormat, rhi::PipelineStage::FragmentShader);
            }
            for (const rg::RgBufferHandle h : handles) {
                if (h.index == meshArgs && isMesh) {
                    b.writeBuffer(h, rhi::PipelineStage::Transfer | rhi::PipelineStage::DrawIndirect,
                                  rhi::AccessFlags::TransferWrite | rhi::AccessFlags::IndirectCommandRead);
                } else if (h.index == indirect) {
                    b.readBuffer(h, rhi::PipelineStage::DrawIndirect | rhi::PipelineStage::Transfer,
                                 rhi::AccessFlags::IndirectCommandRead | rhi::AccessFlags::TransferRead);
                } else {
                    b.readBuffer(h, rhi::PipelineStage::VertexShader | rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead);
                }
            }
            b.setSideEffect(true);
        },
        [=, mapped = constants.mapped](const rg::RenderGraphContext& ctx, rhi::CommandList& cmd) {
            gpu::GpuBindlessTable table = t;
            gpu::GpuRenderConstants values = rc;
            rhi::RenderingInfo ri = renderingInto(ctx.texture(hdr), extent);
            if (isMesh) {
                ri.hasDepthAttachment = true;
                ri.depthAttachment.texture = ctx.texture(depth);
                ri.depthAttachment.layout = rhi::TextureLayout::DepthStencilAttachment;
                ri.depthAttachment.loadOp = rhi::LoadOp::Load;
                ri.depthAttachment.storeOp = rhi::StoreOp::Store;
                // Its own arguments: the corners of the mesh, for each living particle.
                cmd.fillBuffer(meshArgsBuffer, 0u, 4u, corners);
                cmd.copyBuffer(indirectBuffer, meshArgsBuffer, 4u, 4u, 4u);
                cmd.fillBuffer(meshArgsBuffer, 8u, 8u, 0u);
                rhi::BarrierBatch ready;
                ready.memoryBarriers.push_back({rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                                rhi::PipelineStage::DrawIndirect, rhi::AccessFlags::IndirectCommandRead});
                cmd.pipelineBarrier(ready);
            } else if (depth.valid()) {
                const auto info = device->textureInfo(ctx.texture(depth));
                if (info && info.value().bindlessSampledIndex != cy::kInvalidBindlessIndex) {
                    setTable(table, gpu::CYN_TABLE_DEPTH_TEXTURE, info.value().bindlessSampledIndex);
                    values.viewport.w = 1.0f;
                }
            }
            std::memcpy(mapped, &values, sizeof(values));
            cmd.beginRendering(ri);
            setWholeView(cmd, extent);
            cmd.bindGraphicsPipeline(pipeline);
            cmd.pushConstants(table);
            if (draw.instances != 0u) {
                cmd.draw(draw.vertices, draw.instances);
            } else if (isMesh) {
                cmd.drawIndirect(meshArgsBuffer, 0u, 1u, 16u);
            } else {
                cmd.drawIndirect(indirectBuffer, gpu::CYN_INDIRECT_DRAW_OFFSET_UINTS * 4u, 1u, 16u);
            }
            cmd.endRendering();
        });
    ++(draw.kind == Draw::Sprite ? stats_.spriteDraws : isMesh ? stats_.meshDraws : stats_.ribbonDraws);
}

void CyveylVfxExtension::recordMeshes(rg::RenderGraph& graph, const rr::FrameBlackboard& bb) {
    if (bb.isStereo || !bb.hdrColorTarget.valid() || !rhi::isDepthFormat(graph.textureFormat(bb.depthBuffer))) {
        return;
    }
    for (auto& [key, state] : emitters_) {
        const VfxEmitter* emitter = drawable(*state) && state->program->has(Draw::Mesh) ? liveEmitter(*state) : nullptr;
        if (const BindMesh* mesh = emitter != nullptr ? emitter->graph.find<BindMesh>() : nullptr; mesh != nullptr) {
            recordDraw(graph, bb, *state, {Draw::Mesh, mesh->materialId});
        }
    }
}

void CyveylVfxExtension::recordTransparent(rg::RenderGraph& graph, const rr::FrameBlackboard& bb) {
    CYN_TRACE_SCOPE("CyNebyr.CyveylVfxExtension.recordTransparent");
    if (bb.isStereo || !bb.hdrColorTarget.valid()) { // two layers: nothing rather than an effect in one eye
        return;
    }
    // What hides is drawn over what is behind it: the farthest effect first, and all of an effect together.
    struct Item {
        f64 distance = 0.0;
        StateKey key{};
        EmitterState* emitter = nullptr; // one or the other
        FluidState* fluid = nullptr;
    };
    std::vector<Item> items;
    const auto distanceOf = [&](VfxInstanceHandle h) { return cyskalyr::distance(bb.cameraUniforms.worldPosition, world_.instancePosition(h)); };
    for (auto& [key, state] : emitters_) {
        if (drawable(*state) && (state->program->has(Draw::Sprite) || state->program->has(Draw::Ribbon))) {
            items.push_back({distanceOf(state->instance), key, state.get(), nullptr});
        }
    }
    for (auto& [key, state] : fluids_) {
        // An active fluid is stepped at every tick.
        if (config_.renderVolumes && !state->failed && state->lastTick != 0 && state->lastTick == world_.tickCount() && state->volume.valid()) {
            items.push_back({distanceOf(state->instance), key, nullptr, state.get()});
        }
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.distance != b.distance) {
            return a.distance > b.distance;
        }
        if (a.key.first != b.key.first) {
            return a.key.first < b.key.first;
        }
        return (a.fluid == nullptr) != (b.fluid == nullptr) ? a.fluid == nullptr : a.key.second < b.key.second;
    });
    for (const Item& item : items) {
        if (item.fluid != nullptr) {
            recordVolume(graph, bb, *item.fluid);
            continue;
        }
        EmitterState& es = *item.emitter;
        const auto& modules = liveEmitter(es)->graph;
        if (const BindRibbon* r = es.program->has(Draw::Ribbon) ? modules.find<BindRibbon>() : nullptr; r != nullptr) {
            const u32 segments = std::max(es.shader.ribbonMaxSegments, 2u) - 1u;
            recordDraw(graph, bb, es, {Draw::Ribbon, r->materialId, r->blend == kBlendAlpha ? kBlendAlpha : kBlendAdditive, segments * 6u, std::max(es.shader.ribbonCount, 1u)});
        }
        if (const BindSprite* s = es.program->has(Draw::Sprite) ? modules.find<BindSprite>() : nullptr; s != nullptr) {
            recordDraw(graph, bb, es, {Draw::Sprite, s->materialId, s->blend == kBlendAlpha ? kBlendAlpha : kBlendAdditive});
        }
    }
}

void CyveylVfxExtension::recordVolume(rg::RenderGraph& graph, const rr::FrameBlackboard& bb, FluidState& fs) {
    const u32 slot = bb.frameSlot % framesInFlight_;
    const WorldPos camera = bb.cameraUniforms.worldPosition;
    const rg::RgTextureHandle hdr = bb.hdrColorTarget;
    const rg::RgTextureHandle depth = bb.depthBuffer;
    const cy::Extent2D extent{bb.renderExtent.width, bb.renderExtent.height};
    // The rays are brought to the axes and units of the effect, where the grid is straight.
    const VfxPlacement placement = world_.instancePlacement(fs.instance);
    const Vec3 gridMin = placement.toEffect(cyskalyr::toCameraRelative(world_.instancePosition(fs.instance), camera)) + fs.desc.origin;
    gpu::GpuVolumeRenderDesc vd{};
    const Vec3 ext = fs.desc.extent();
    vd.gridMinCamRel = {gridMin.x, gridMin.y, gridMin.z, fs.desc.cellSize};
    vd.gridMaxCamRel = {gridMin.x + ext.x, gridMin.y + ext.y, gridMin.z + ext.z,
                        fs.desc.cellSize * 0.75f};
    vd.extinction = {fs.volumeParams.extinction, fs.volumeParams.albedo, fs.volumeParams.emissionScale, 0.001f};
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
    std::memcpy(fs.buffers[fs.volumeRing[slot]].mapped, &vd, sizeof(vd));
    const rg::RgBufferHandle volH = importOnce(graph, &fs.buffers[fs.volumeRing[slot]]);
    const rg::RgBufferHandle scalH = importOnce(graph, &fs.buffers[fs.scal]);
    const rg::RgBufferHandle gridH = importOnce(graph, &fs.buffers[fs.descriptor]);
    gpu::GpuBindlessTable t{};
    setTable(t, gpu::CYN_TABLE_VOLUME_DESC, fs.buffers[fs.volumeRing[slot]].bindless);
    setTable(t, gpu::CYN_TABLE_VOLUME_SCALARS, fs.buffers[fs.scal].bindless);
    setTable(t, gpu::CYN_TABLE_VOLUME_GRID, fs.buffers[fs.descriptor].bindless);
    rhi::Device* device = device_;
    const bool hasDepth = depth.valid();
    graph.addPass(
        "CyNebyr.Volume." + fs.desc.name, rhi::QueueType::Graphics,
        [hdr, depth, depthFormat = graph.textureFormat(depth), hasDepth, volH, scalH, gridH](rg::PassBuilder& b) {
            b.writeStorageTexture(hdr, rhi::PipelineStage::ComputeShader);
            if (hasDepth) {
                readDepth(b, depth, depthFormat, rhi::PipelineStage::ComputeShader);
            }
            b.readBuffer(volH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
            b.readBuffer(scalH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
            b.readBuffer(gridH, rhi::PipelineStage::ComputeShader, rhi::AccessFlags::ShaderRead);
            b.setSideEffect(true);
        },
        [pipeline = fs.volume, t, hdr, depth, hasDepth, extent, device](const rg::RenderGraphContext& ctx, rhi::CommandList& cmd) {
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
            cmd.bindComputePipeline(pipeline);
            cmd.pushConstants(table);
            cmd.dispatch((extent.width + 7u) / 8u, (extent.height + 7u) / 8u, 1u);
        });
    ++stats_.volumeDraws;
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
    case rr::RenderStage::OpaqueLighting: recordMeshes(graph, bb); return CyStatus::ok();
    case rr::RenderStage::TransparentAndVolumetric: recordTransparent(graph, bb); return CyStatus::ok();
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
