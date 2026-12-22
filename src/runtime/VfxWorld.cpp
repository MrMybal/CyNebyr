#include "../core/Trace.h"
#include "cynebyr/runtime/VfxWorld.h"
#include "../core/Prelude.h"

#include "cynebyr/compiler/GraphValidator.h"

#include <algorithm>
#include <cmath>

namespace cynebyr {
namespace {
CYN_TRACE_COUNTER_DEFINE(traceWorldAlive, "CyNebyr.World.CpuAlive", "particles");
CYN_TRACE_COUNTER_DEFINE(traceWorldInstances, "CyNebyr.World.Instances", "instances");
CYN_TRACE_COUNTER_DEFINE(traceWorldCulled, "CyNebyr.World.CulledEmitters", "emitters");
CYN_TRACE_COUNTER_DEFINE(traceWorldEvents, "CyNebyr.World.EventsForwarded", "events");
CYN_TRACE_COUNTER_DEFINE(traceWorldGpu, "CyNebyr.World.GpuFrames", "emitters");
}

struct VfxWorld::EmitterRuntime {
    EmitterSpawnState spawn{};
    CpuParticleSim sim{};
    bool cpu = false;
    // Simulated at its last turn (not culled, paused...): its events are new. A child reads this before
    // the turn of its parent (the previous tick's) or after it (this tick's), hence each event once.
    bool stepped = false;
    Vec3 pendingShift{};
    VfxPlacement placement{}; // of the effect at its last step
    f32 lowRateAccum = 0.0f;
    bool clear = false; // GPU: its next step has to kill what lives there (CullBehavior::Kill)
    EmitterRuntimeInfo info{};
    i32 parentIndex = -1; // SpawnFromEvents source emitter
    // As they were at spawn(), like the buffers of whoever simulates it, whatever the game does to them since.
    u32 capacity = 0;
    u32 eventCapacity = 0;
    u32 eventReserve = 0; // ids reserved per frame for event spawns
    // For isFinished().
    u32 stillTicks = 0;    // for how many ticks nothing is left, nor to come but from events
    f32 sinceSpawn = 0.0f; // GPU: simulated time since a particle may have been born last,
    f32 longestLife = 0.0f; // and the longest life of those born until then
    f32 givenUp = 0.0f;     // GPU: time of the steps given up since the timeline had particles born last,
    u32 bornAgain = 0;      // and what the bursts of these steps still have to give

    // What planEmitter() decided for the simulator, done by runPlan().
    enum class Plan : u8 { Nothing, Step, Clear };
    Plan plan = Plan::Nothing;
    bool readsParent = false; // its events, as they are when the turn of this emitter comes
    CpuStepContext step{};
};

struct VfxWorld::Instance {
    u32 generation = 0;
    bool alive = false;
    bool finished = false;
    bool autoDestroy = false;
    VfxInstanceHandle handle{};
    VfxSystem system;
    WorldPos position{};
    VfxPlacement placement{};
    WorldPos origin{}; // of its WorldSpace particles (VfxWorldConfig::originPerInstance)
    std::vector<EmitterRuntime> emitters;
    std::vector<std::unique_ptr<CpuFluidSim>> fluids; // nullptr for GPU fluids
    struct FluidRuntime {
        f32 time = 0.0f;
        f64 preciseTime = 0.0;
        bool plannedStep = false; // CPU, for runPlan()
        f32 left = 0.0f; // of what the sources brought, at most: 1 as long as one is on
        gpu::uint4 dims{}; // of the grid, as it was at spawn()
    };
    std::vector<FluidRuntime> fluidTime;
    u64 work = 0;      // of the planned steps, about: in particles
    u64 splitWork = 0; // the part of it several threads can share
};

namespace {

// A handle: the place of the effect from 1, and above how many were made in this place.
constexpr u32 kIndexBits = 32;
constexpr u64 kIndexMask = (u64{1} << kIndexBits) - 1u;

// The default frustum contains everything: culling is off until the caller sets planes.
bool sphereOutside(const Frustum& f, const Vec3& c, f32 r) noexcept {
    return !cyskalyr::overlaps(f, cyskalyr::Sphere{c, r});
}

// What a step of `dt` leaves of the smoke of a fluid that nothing feeds.
f32 fadeOf(const FluidGridDesc& d, f32 dt) noexcept {
    f32 slowest = d.densityDissipation;
    for (const FluidSource& s : d.sources) { // those that are off did count
        if (s.fuelRate > 0.0f) {
            slowest = cyskalyr::min(slowest, d.fuelDissipation);
        }
        if (s.fuelRate > 0.0f || s.temperatureRate > 0.0f) {
            slowest = cyskalyr::min(slowest, d.temperatureDissipation);
        }
    }
    return 1.0f / (1.0f + cyskalyr::max(slowest, 0.0f) * dt); // as the solver does
}

bool isFed(const FluidGridDesc& d) noexcept {
    return std::any_of(d.sources.begin(), d.sources.end(), [](const FluidSource& s) {
        return s.enabled != 0 && (s.densityRate > 0.0f || s.fuelRate > 0.0f || s.temperatureRate > 0.0f);
    });
}

constexpr f32 kSmokeGone = 0.001f;

gpu::float4 packQuat(const Quat& q) noexcept {
    return {q.x, q.y, q.z, q.w};
}

void packTurn(GpuEmitterFrame& f) noexcept {
    gpu::GpuFrameConstants& c = f.constants;
    const VfxPlacement change = f.placement.since(f.formerPlacement);
    c.emitter.z &= ~gpu::CYN_FRAME_FLAG_TURNED;
    if (!change.isIdentity()) {
        c.emitter.z |= gpu::CYN_FRAME_FLAG_TURNED;
        c.turn = packQuat(change.rotation);
        c.originShift.w = change.scale;
    }
}

} // namespace

VfxWorld::VfxWorld(const VfxWorldConfig& config) : config_(config) {}
VfxWorld::~VfxWorld() = default;

VfxWorld::Instance* VfxWorld::find(VfxInstanceHandle h) noexcept {
    const u64 idx = h.value & kIndexMask;
    if (idx == 0 || idx > instances_.size()) {
        return nullptr;
    }
    Instance* inst = instances_[idx - 1].get();
    return inst->alive && inst->generation == (h.value >> kIndexBits) ? inst : nullptr;
}

const VfxWorld::Instance* VfxWorld::find(VfxInstanceHandle h) const noexcept {
    return const_cast<VfxWorld*>(this)->find(h);
}

// `current`, or a better origin for what is at `place` when it is too far.
WorldPos VfxWorld::originNear(const WorldPos& place, const WorldPos& current) const noexcept {
    const f64 away = cyskalyr::distance(place, current);
    if (!std::isfinite(away) || away <= config_.rebaseDistance) {
        return current;
    }
    return config_.rebaseSnap > 0.0 ? cyskalyr::snapOrigin(place, config_.rebaseSnap) : place;
}

const WorldPos& VfxWorld::worldSpaceOrigin(const Instance& inst) const noexcept {
    return config_.originPerInstance ? inst.origin : origin_;
}

// The origin of an instance goes with it when it is far, its particles staying in place.
void VfxWorld::followInstance(Instance& inst) noexcept {
    const WorldPos next = originNear(inst.position, inst.origin);
    if (!config_.originPerInstance || next == inst.origin) {
        return;
    }
    // Both origins are multiples of the snap step -> the float delta is exact.
    const Vec3 delta = cyskalyr::toCameraRelative(next, inst.origin);
    inst.origin = next;
    ++stats_.rebases;
    for (u32 i = 0; i < inst.emitters.size(); ++i) {
        if (inst.system.emitters()[i].space == SimSpace::World) {
            inst.emitters[i].pendingShift += delta;
        }
    }
}

// Large memory is slow to get: every page of it is new. What an effect leaves serves the next one.
void VfxWorld::keepSimulators(Instance& inst) {
    const auto keep = [this](Spare spare) {
        if (spare.bytes != 0 && spare.bytes <= config_.spareSimulatorBytes) {
            spareBytes_ += spare.bytes;
            spares_.push_back(std::move(spare));
        }
    };
    for (EmitterRuntime& rt : inst.emitters) {
        const std::size_t bytes = rt.sim.memoryBytes();
        keep({std::move(rt.sim), nullptr, bytes});
    }
    for (std::unique_ptr<CpuFluidSim>& fluid : inst.fluids) {
        const std::size_t bytes = fluid != nullptr ? fluid->memoryBytes() : 0u;
        keep({{}, std::move(fluid), bytes});
    }
    std::size_t tooOld = 0;
    while (spareBytes_ > config_.spareSimulatorBytes) {
        spareBytes_ -= spares_[tooOld++].bytes;
    }
    spares_.erase(spares_.begin(), spares_.begin() + static_cast<std::ptrdiff_t>(tooOld));
    inst.emitters.clear();
    inst.fluids.clear();
}

// The smallest that is enough, unless it is far too large.
VfxWorld::Spare VfxWorld::takeSpare(bool fluid, std::size_t bytes) {
    auto best = spares_.end();
    for (auto it = spares_.begin(); it != spares_.end(); ++it) {
        if ((it->fluid != nullptr) == fluid && it->bytes >= bytes && it->bytes / 4u <= bytes + 16384u &&
            (best == spares_.end() || it->bytes < best->bytes)) {
            best = it;
        }
    }
    if (best == spares_.end()) {
        return {};
    }
    Spare taken = std::move(*best);
    spares_.erase(best);
    spareBytes_ -= taken.bytes;
    return taken;
}

// Room for `count` elements. Twice as much as before at the least, so that effects made one by one do not move
// everything each time.
template <class T>
static void makeRoom(std::vector<T>& v, std::size_t count) {
    if (v.capacity() < count) {
        v.reserve(cyskalyr::max(count, v.capacity() * 2u));
    }
}

// tick() never allocates: the steps of the living effects, for every tick that may be queued, after those that wait
// already (some are of effects destroyed since).
void VfxWorld::reserveGpuFrames() {
    const std::size_t ticks = queueGpu_ ? cyskalyr::max(config_.maxQueuedGpuTicks, 1u) : 1u;
    makeRoom(gpuFrames_, gpuFrames_.size() + liveGpuEmitters_ * ticks);
    makeRoom(gpuFluidFrames_, gpuFluidFrames_.size() + liveGpuFluids_ * ticks);
}

VfxInstanceHandle VfxWorld::spawn(const VfxSystem& system, const WorldPos& position, Status* status) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.spawn");
    auto refuse = [status](Status why) {
        CYN_TRACE_LOG(Error, "CyNebyr.World", "Effect refused at spawn");
        if (status != nullptr) {
            *status = std::move(why);
        }
        return VfxInstanceHandle{};
    };
    if (const GraphValidationResult valid = validateSystem(system, config_.limits); !valid.ok()) {
        return refuse(Status::error(StatusCode::ValidationFailed, valid.format()));
    }
    u32 slot = 0;
    for (; slot < instances_.size(); ++slot) {
        if (!instances_[slot]->alive) {
            break;
        }
    }
    if (slot == instances_.size()) {
        if (slot >= kIndexMask) {
            return refuse(Status::error(StatusCode::OutOfMemory, "too many effect instances"));
        }
        instances_.push_back(std::make_unique<Instance>());
    }
    smallInstances_.reserve(instances_.capacity());
    const std::size_t simulators = system.emitters().size() + system.fluids().size();
    makeRoom(spares_, spares_.size() + liveSimulators_ + simulators);
    Instance& inst = *instances_[slot];
    ++inst.generation;
    inst.alive = true;
    inst.finished = false;
    inst.autoDestroy = config_.autoDestroy;
    inst.system = system;
    inst.position = position;
    inst.placement = {};
    inst.origin = originNear(position, {});
    inst.emitters.clear();
    inst.emitters.resize(inst.system.emitters().size());
    inst.fluids.clear();
    inst.fluidTime.assign(inst.system.fluids().size(), {});
    std::size_t gpuFluids = 0;
    for (const FluidGridDesc& fd : inst.system.fluids()) {
        inst.fluidTime[inst.fluids.size()].dims = {fd.dimX, fd.dimY, fd.dimZ, fd.is3D() ? 1u : 0u};
        if (fd.target == SimTarget::Cpu) {
            std::unique_ptr<CpuFluidSim> sim = takeSpare(true, CpuFluidSim::memoryFor(fd)).fluid;
            if (sim == nullptr) {
                sim = std::make_unique<CpuFluidSim>();
            }
            if (Status s = sim->initialize(fd, config_.jobs); !s) {
                inst.alive = false;
                keepSimulators(inst);
                return refuse(std::move(s));
            }
            inst.fluids.push_back(std::move(sim));
        } else {
            inst.fluids.push_back(nullptr);
            ++gpuFluids;
        }
    }

    std::size_t extraEvents = 0;
    std::size_t extraGpu = 0;
    for (u32 i = 0; i < inst.emitters.size(); ++i) {
        const VfxEmitter& e = inst.system.emitters()[i];
        EmitterRuntime& rt = inst.emitters[i];
        rt.cpu = e.target == SimTarget::Cpu;
        rt.capacity = e.capacity;
        rt.eventCapacity = eventBufferCapacity(e);
        rt.info.simOrigin = e.space == SimSpace::World ? worldSpaceOrigin(inst) : position;
        if (const SpawnFromEvents* sfe = e.graph.find<SpawnFromEvents>()) {
            rt.parentIndex = inst.system.emitterIndex(sfe->sourceEmitter);
            rt.eventReserve = sfe->maxSpawnsPerFrame;
        }
        if (rt.cpu) {
            CpuSimConfig cfg;
            cfg.simd = config_.simd;
            cfg.jobs = config_.jobs;
            cfg.grain = config_.grain;
            cfg.physics = config_.physics;
            cfg.events = nullptr; // forwarded (with LWC positions) by the world
            cfg.emitterIndex = i;
            rt.sim = takeSpare(false, CpuParticleSim::memoryFor(e)).particles;
            rt.sim.bindVelocityField(nullptr);
            if (Status s = rt.sim.initialize(e, cfg); !s) {
                inst.alive = false;
                keepSimulators(inst);
                return refuse(std::move(s));
            }
            // Fluid -> particle coupling (system-space grids, CPU path).
            if (const SampleFluidVelocity* sf = e.graph.find<SampleFluidVelocity>()) {
                const i32 fi = inst.system.fluidIndex(sf->fluidName);
                if (fi >= 0 && inst.fluids[static_cast<u32>(fi)] != nullptr) {
                    rt.sim.bindVelocityField(inst.fluids[static_cast<u32>(fi)].get());
                }
            }
            extraEvents += rt.sim.eventCapacity();
        } else {
            ++extraGpu;
        }
    }
    if (eventStaging_.capacity() < extraEvents) {
        eventStaging_.reserve(extraEvents);
    }
    liveGpuEmitters_ += extraGpu;
    liveGpuFluids_ += gpuFluids;
    reserveGpuFrames();
    inst.handle = {(static_cast<u64>(inst.generation) << kIndexBits) | (slot + 1u)};
    liveSimulators_ += simulators;
    if (status != nullptr) {
        *status = Status::ok();
    }
    return inst.handle;
}

bool VfxWorld::destroy(VfxInstanceHandle h) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.destroy");
    Instance* inst = find(h);
    if (inst == nullptr) {
        return false;
    }
    remove(*inst);
    return true;
}

void VfxWorld::remove(Instance& inst) {
    inst.alive = false;
    liveSimulators_ -= inst.emitters.size() + inst.fluids.size();
    liveGpuEmitters_ -= static_cast<std::size_t>(std::count_if(inst.emitters.begin(), inst.emitters.end(), [](const auto& e) { return !e.cpu; }));
    liveGpuFluids_ -= static_cast<std::size_t>(std::count(inst.fluids.begin(), inst.fluids.end(), nullptr));
    keepSimulators(inst);
    inst.system = VfxSystem{}; // its large arrays are those of other copies
}

bool VfxWorld::isFinished(VfxInstanceHandle h) const noexcept {
    const Instance* inst = find(h);
    return inst == nullptr || inst->finished;
}

bool VfxWorld::setAutoDestroy(VfxInstanceHandle h, bool enabled) noexcept {
    Instance* inst = find(h);
    if (inst == nullptr) {
        return false;
    }
    inst->autoDestroy = enabled;
    return true;
}

// After the steps of a tick.
void VfxWorld::updateFinished(Instance& inst) noexcept {
    bool finished = true;
    for (u32 i = 0; i < inst.emitters.size(); ++i) {
        const VfxEmitter& e = inst.system.emitters()[i];
        EmitterRuntime& rt = inst.emitters[i];
        // The clock of the shader adds up the same steps, rounded.
        const bool empty = rt.cpu ? rt.sim.aliveCount() == 0 : rt.clear || rt.sinceSpawn > rt.longestLife * 1.001f;
        rt.stillTicks = empty && spawnTimelineOver(e, rt.spawn) ? cyskalyr::min(rt.stillTicks + 1u, 2u) : 0u;
        finished = finished && rt.stillTicks >= 2u; // a child declared first reads the last events one tick later
    }
    for (u32 f = 0; f < inst.fluids.size(); ++f) {
        finished = finished && inst.fluidTime[f].left < kSmokeGone && inst.fluidTime[f].time > 0.0f;
    }
    inst.finished = finished;
}

bool VfxWorld::setPosition(VfxInstanceHandle h, const WorldPos& position) {
    Instance* inst = find(h);
    if (inst == nullptr) {
        return false;
    }
    inst->position = position;
    followInstance(*inst);
    return true;
}

bool VfxWorld::setRotation(VfxInstanceHandle h, const Quat& rotation) noexcept {
    Instance* inst = find(h);
    const Quat unit = cyskalyr::normalizeOr(rotation, Quat{0.0f, 0.0f, 0.0f, 0.0f});
    if (inst == nullptr || unit == Quat{0.0f, 0.0f, 0.0f, 0.0f}) {
        return false;
    }
    inst->placement.rotation = unit;
    return true;
}

bool VfxWorld::setScale(VfxInstanceHandle h, f32 scale) noexcept {
    Instance* inst = find(h);
    if (inst == nullptr || !(scale > 0.0f) || !std::isfinite(scale)) {
        return false;
    }
    inst->placement.scale = scale;
    return true;
}

Status VfxWorld::setParam(VfxInstanceHandle h, std::string_view name, Vec4 value) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.setParam");
    Instance* inst = find(h);
    if (inst == nullptr) {
        return Status::error(StatusCode::NotFound, "invalid VfxWorld instance");
    }
    return inst->system.setParam(name, value);
}

VfxSystem* VfxWorld::system(VfxInstanceHandle h) noexcept {
    Instance* inst = find(h);
    return inst != nullptr ? &inst->system : nullptr;
}

const VfxSystem* VfxWorld::system(VfxInstanceHandle h) const noexcept {
    const Instance* inst = find(h);
    return inst != nullptr ? &inst->system : nullptr;
}

void VfxWorld::setCamera(const VfxCamera& camera) {
    camera_ = camera;
    if (cyskalyr::distance(camera.position, origin_) > config_.rebaseDistance) {
        rebaseOrigin(camera.position);
    }
}

void VfxWorld::rebaseOrigin(const WorldPos& newOriginRaw) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.rebaseOrigin");
    const WorldPos newOrigin =
        config_.rebaseSnap > 0.0 ? cyskalyr::snapOrigin(newOriginRaw, config_.rebaseSnap) : newOriginRaw;
    const Vec3 delta = cyskalyr::toCameraRelative(newOrigin, origin_);
    origin_ = newOrigin;
    if (config_.originPerInstance) {
        return; // no particle is relative to it
    }
    ++stats_.rebases;
    for (auto& inst : instances_) {
        if (!inst->alive) {
            continue;
        }
        for (u32 i = 0; i < inst->emitters.size(); ++i) {
            if (inst->system.emitters()[i].space == SimSpace::World) {
                inst->emitters[i].pendingShift += delta;
            }
        }
    }
}

const CpuParticleSim* VfxWorld::cpuSimulator(VfxInstanceHandle h, u32 emitterIndex) const noexcept {
    const Instance* inst = find(h);
    if (inst == nullptr || emitterIndex >= inst->emitters.size() || !inst->emitters[emitterIndex].cpu) {
        return nullptr;
    }
    return &inst->emitters[emitterIndex].sim;
}

EmitterRuntimeInfo VfxWorld::emitterInfo(VfxInstanceHandle h, u32 emitterIndex) const noexcept {
    const Instance* inst = find(h);
    if (inst == nullptr || emitterIndex >= inst->emitters.size()) {
        return {};
    }
    return inst->emitters[emitterIndex].info;
}

WorldPos VfxWorld::simulationOrigin(VfxInstanceHandle h, u32 emitterIndex) const noexcept {
    const Instance* inst = find(h);
    if (inst == nullptr || emitterIndex >= inst->emitters.size()) {
        return {};
    }
    return inst->system.emitters()[emitterIndex].space == SimSpace::World ? inst->emitters[emitterIndex].info.simOrigin
                                                                          : inst->position;
}

WorldPos VfxWorld::instancePosition(VfxInstanceHandle h) const noexcept {
    const Instance* inst = find(h);
    return inst != nullptr ? inst->position : WorldPos{};
}

VfxPlacement VfxWorld::instancePlacement(VfxInstanceHandle h) const noexcept {
    const Instance* inst = find(h);
    return inst != nullptr ? inst->placement : VfxPlacement{};
}

void VfxWorld::bindVelocityField(VfxInstanceHandle h, u32 emitterIndex, const IVfxVelocityField* field) noexcept {
    Instance* inst = find(h);
    if (inst != nullptr && emitterIndex < inst->emitters.size()) {
        inst->emitters[emitterIndex].sim.bindVelocityField(field);
    }
}

const CpuFluidSim* VfxWorld::cpuFluid(VfxInstanceHandle h, u32 fluidIndex) const noexcept {
    const Instance* inst = find(h);
    if (inst == nullptr || fluidIndex >= inst->fluids.size()) {
        return nullptr;
    }
    return inst->fluids[fluidIndex].get();
}

void VfxWorld::queueGpuFrames(bool enabled) {
    queueGpu_ = enabled;
    reserveGpuFrames();
}

void VfxWorld::consumeGpuFrames(u64 worldTick) {
    const auto done = [worldTick](const auto& f) { return f.worldTick <= worldTick; };
    gpuFrames_.erase(gpuFrames_.begin(), std::find_if_not(gpuFrames_.begin(), gpuFrames_.end(), done));
    gpuFluidFrames_.erase(gpuFluidFrames_.begin(), std::find_if_not(gpuFluidFrames_.begin(), gpuFluidFrames_.end(), done));
}

// The particles on the GPU still have to follow the moves of the origin and the turns of the effect, and to be
// killed, as the steps they will never run said.
void VfxWorld::dropGpuFrames(u64 upToTick) {
    const auto kept = std::find_if(gpuFrames_.begin(), gpuFrames_.end(), [=](const GpuEmitterFrame& f) { return f.worldTick > upToTick; });
    for (auto f = kept; f != gpuFrames_.begin();) { // the oldest last: its former placement is the one that counts
        --f;
        const gpu::float4 shift = f->constants.originShift;
        Instance* inst = find(f->instance);
        if (inst != nullptr) { // they did not live this time
            EmitterRuntime& rt = inst->emitters[f->emitterIndex];
            const bool waits = rt.givenUp <= rt.longestLife;
            if (waits) {
                rt.givenUp += f->constants.time.x;
                rt.sinceSpawn -= f->constants.time.x;
            }
            const auto kills = [&](const GpuEmitterFrame& n) {
                return n.instance == f->instance && n.emitterIndex == f->emitterIndex &&
                       (n.constants.emitter.z & gpu::CYN_FRAME_FLAG_CLEAR) != 0u;
            };
            if (waits && f->onceSpawned != 0 && !rt.clear && std::none_of(kept, gpuFrames_.end(), kills)) {
                rt.bornAgain += cyskalyr::min(f->onceSpawned, 0xFFFFFFFFu - rt.bornAgain);
            }
        }
        const auto next = std::find_if(kept, gpuFrames_.end(), [&](const GpuEmitterFrame& n) {
            return n.instance == f->instance && n.emitterIndex == f->emitterIndex;
        });
        if (next != gpuFrames_.end()) {
            gpu::float4& to = next->constants.originShift;
            to = {to.x + shift.x, to.y + shift.y, to.z + shift.z, to.w};
            next->constants.emitter.z |= f->constants.emitter.z & gpu::CYN_FRAME_FLAG_CLEAR;
            if (f->formerPlacement != f->placement) {
                next->formerPlacement = f->formerPlacement;
                packTurn(*next);
            }
        } else if (inst != nullptr) {
            inst->emitters[f->emitterIndex].pendingShift += Vec3{shift.x, shift.y, shift.z};
            inst->emitters[f->emitterIndex].placement = f->formerPlacement;
            inst->emitters[f->emitterIndex].clear |= (f->constants.emitter.z & gpu::CYN_FRAME_FLAG_CLEAR) != 0u;
        }
    }
    for (const GpuFluidFrame& f : gpuFluidFrames_) {
        if (Instance* inst = f.worldTick <= upToTick ? find(f.instance) : nullptr) {
            f32& left = inst->fluidTime[f.fluidIndex].left;
            left = cyskalyr::min(left / fadeOf(inst->system.fluids()[f.fluidIndex], f.desc.cellDt.y), 1.0f);
        }
    }
    stats_.droppedGpuFrames += static_cast<u64>(kept - gpuFrames_.begin());
    consumeGpuFrames(upToTick);
}

void VfxWorld::postEvents(std::span<const VfxEvent> events) {
    if (config_.events == nullptr || events.empty()) {
        return;
    }
    if (posted_.capacity() < config_.maxPostedEvents) { // both at once: tick() never allocates
        posted_.reserve(config_.maxPostedEvents);
        delivering_.reserve(config_.maxPostedEvents);
    }
    const std::size_t room = config_.maxPostedEvents - std::min<std::size_t>(posted_.size(), config_.maxPostedEvents);
    const std::size_t taken = std::min(events.size(), room);
    posted_.insert(posted_.end(), events.begin(), events.begin() + static_cast<std::ptrdiff_t>(taken));
    stats_.droppedEvents += events.size() - taken;
}

void VfxWorld::deliverPostedEvents() {
    delivering_.swap(posted_);
    posted_.clear();
    for (std::size_t first = 0; first < delivering_.size();) {
        const VfxEvent& a = delivering_[first];
        std::size_t last = first + 1;
        while (last < delivering_.size() && delivering_[last].instance == a.instance &&
               delivering_[last].emitterIndex == a.emitterIndex && delivering_[last].tick == a.tick) {
            ++last;
        }
        stats_.eventsForwarded += static_cast<u32>(last - first);
        config_.events->onVfxEvents({delivering_.data() + first, last - first});
        first = last;
    }
    delivering_.clear();
}

// After every emitter stepped, so that the sink sees a finished tick and may do anything to the world:
// spawn() then moves neither the events being read (staged apart) nor the instances being simulated.
void VfxWorld::deliverEvents() {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.deliverEvents");
    const std::size_t instanceCount = instances_.size(); // those spawned meanwhile have no event yet
    for (std::size_t slot = 0; slot < instanceCount; ++slot) {
        const VfxInstanceHandle handle = instances_[slot]->handle;
        for (u32 i = 0;; ++i) {
            const Instance* inst = find(handle); // gone once the sink destroyed it
            if (inst == nullptr || i >= inst->emitters.size()) {
                break;
            }
            const EmitterRuntime& rt = inst->emitters[i];
            if (!rt.cpu || !rt.stepped || rt.sim.frameEvents().empty()) {
                continue;
            }
            std::vector<VfxEvent> staged = std::move(eventStaging_); // spawn() may grow the member
            staged.clear();
            for (const VfxEvent& ev : rt.sim.frameEvents()) {
                if (staged.size() == staged.capacity()) {
                    break; // never allocate in tick
                }
                VfxEvent out = ev;
                out.instance = handle.value;
                out.system = inst->system.id();
                out.worldPosition = cyskalyr::toWorld(ev.position, rt.info.simOrigin);
                staged.push_back(out);
            }
            stats_.eventsForwarded += static_cast<u32>(staged.size());
            config_.events->onVfxEvents(staged);
            if (staged.capacity() >= eventStaging_.capacity()) {
                eventStaging_ = std::move(staged);
            }
        }
    }
}

void VfxWorld::tick(f32 dt) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.tick");
    if (ticking_) { // from the event sink
        CYN_TRACE_LOG(Error, "CyNebyr.World", "tick() called from the event sink: ignored");
        return;
    }
    ticking_ = true;
    ++tick_;
    if (!queueGpu_) {
        gpuFrames_.clear();
        gpuFluidFrames_.clear();
    } else if (tick_ > cyskalyr::max(config_.maxQueuedGpuTicks, 1u)) {
        dropGpuFrames(tick_ - cyskalyr::max(config_.maxQueuedGpuTicks, 1u));
    }
    const u32 prevCpuAlive = stats_.cpuAlive;
    stats_.instances = 0;
    stats_.cpuEmitters = 0;
    stats_.gpuEmitters = 0;
    stats_.cpuAlive = 0;
    stats_.culledEmitters = 0;
    stats_.eventsForwarded = 0;

    // Global budgets: stop spawning on CPU when the budget is exhausted, scale GPU spawns to the
    // GPU capacity budget.
    const f32 cpuScale = prevCpuAlive >= config_.maxCpuParticles ? 0.0f : 1.0f;
    u64 gpuCapacity = 0;
    for (const auto& inst : instances_) {
        if (inst->alive) {
            for (u32 i = 0; i < inst->emitters.size(); ++i) {
                if (!inst->emitters[i].cpu) {
                    gpuCapacity += inst->emitters[i].capacity;
                }
            }
        }
    }
    const f32 gpuScale = gpuCapacity > config_.maxGpuParticles
                             ? static_cast<f32>(static_cast<f64>(config_.maxGpuParticles) / static_cast<f64>(gpuCapacity))
                             : 1.0f;

    // In order, on this thread: what each effect has to do. Then the simulations, on every thread.
    for (auto& inst : instances_) {
        if (!inst->alive) {
            continue;
        }
        ++stats_.instances;
        inst->work = 0;
        inst->splitWork = 0;
        // Fluids first (particles sample the updated velocity field). 3D grids pause beyond the
        // smallest disableFluid3DDistance of the emitters of the system.
        const f64 d = cyskalyr::distance(camera_.position, inst->position);
        f64 fluidLimit = 1e300;
        for (const VfxEmitter& e : inst->system.emitters()) {
            fluidLimit = cyskalyr::min(fluidLimit, static_cast<f64>(e.lod.disableFluid3DDistance));
        }
        for (u32 f = 0; f < inst->fluids.size(); ++f) {
            const FluidGridDesc& fd = inst->system.fluids()[f];
            inst->fluidTime[f].plannedStep = false;
            if (inst->fluidTime[f].dims.w != 0u && d > fluidLimit) {
                continue;
            }
            if (inst->fluids[f] != nullptr) {
                inst->fluidTime[f].plannedStep = true;
                const u64 work = static_cast<u64>(inst->fluids[f]->cellCount()) * 4u; // a cell costs a few particles
                inst->work += work;
                inst->splitWork += work > config_.grain ? work : 0u;
            } else if (gpuFluidFrames_.size() < gpuFluidFrames_.capacity()) {
                GpuFluidFrame frame;
                frame.instance = inst->handle;
                frame.fluidIndex = f;
                frame.worldTick = tick_;
                frame.desc = packFluidGridDesc(fd, dt, inst->fluidTime[f].time, inst->placement.rotation);
                frame.desc.dims = inst->fluidTime[f].dims;
                frame.placement = inst->placement;
                frame.gridOriginCamRel = cyskalyr::toCameraRelative(inst->position, camera_.position) + inst->placement.toWorld(fd.origin);
                gpuFluidFrames_.push_back(frame);
            }
            f32& left = inst->fluidTime[f].left;
            left = isFed(fd) ? 1.0f : left * fadeOf(fd, dt);
            advanceClock(inst->fluidTime[f].time, inst->fluidTime[f].preciseTime, dt);
        }
        for (u32 i = 0; i < inst->emitters.size(); ++i) {
            inst->emitters[i].stepped = false;
            inst->emitters[i].plan = EmitterRuntime::Plan::Nothing;
            planEmitter(*inst, i, dt, cpuScale, gpuScale);
        }
    }
    runPlans(dt);
    for (const auto& inst : instances_) {
        if (inst->alive) {
            updateFinished(*inst);
        }
    }
    if (config_.events != nullptr) {
        deliverPostedEvents();
        deliverEvents();
    }
    for (const auto& inst : instances_) {
        if (inst->alive && inst->finished && inst->autoDestroy) {
            remove(*inst);
        }
    }
    ticking_ = false;
    CYN_TRACE_COUNTER_SET(traceWorldAlive, stats_.cpuAlive);
    CYN_TRACE_COUNTER_SET(traceWorldInstances, stats_.instances);
    CYN_TRACE_COUNTER_SET(traceWorldCulled, stats_.culledEmitters);
    CYN_TRACE_COUNTER_SET(traceWorldEvents, stats_.eventsForwarded);
    CYN_TRACE_COUNTER_SET(traceWorldGpu, gpuFrames_.size());
}

// The CPU simulations of an effect, in the order of its emitters: a sub-emitter reads the events of its parent.
void VfxWorld::runPlan(Instance& inst, f32 dt, IJobSystem* jobs) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.runPlan");
    for (u32 f = 0; f < inst.fluids.size(); ++f) {
        if (!inst.fluidTime[f].plannedStep) {
            continue;
        }
        CpuFluidSim& fluid = *inst.fluids[f];
        if (const FluidGridDesc& fd = inst.system.fluids()[f]; fluid.desc() != fd) { // values changed in game
            fluid.setDesc(fd);
        }
        fluid.setRotation(inst.placement.rotation);
        fluid.setJobSystem(jobs);
        fluid.step(dt);
    }
    for (EmitterRuntime& rt : inst.emitters) {
        if (rt.plan == EmitterRuntime::Plan::Clear) {
            rt.sim.clear();
        } else if (rt.plan == EmitterRuntime::Plan::Step) {
            if (rt.readsParent) {
                rt.step.parentEvents = inst.emitters[static_cast<u32>(rt.parentIndex)].sim.frameEvents();
            }
            rt.sim.setJobSystem(jobs);
            rt.sim.step(rt.step);
        }
    }
}

// Sharing out the effects is what pays when there are many; sharing an emitter or a fluid, when it holds more
// than its share of the work. Never both at once: a job system may not allow parallelFor() inside a job.
void VfxWorld::runPlans(f32 dt) {
    CYN_TRACE_SCOPE("CyNebyr.VfxWorld.runPlans");
    const u32 workers = config_.jobs != nullptr ? cyskalyr::max(config_.jobs->workerCount(), 1u) : 1u;
    u64 total = 0;
    for (const auto& inst : instances_) {
        total += inst->alive ? inst->work : 0u;
    }
    const bool share = workers > 1 && total > config_.grain; // waking the threads has a cost
    const u64 large = cyskalyr::max(total / workers, static_cast<u64>(config_.grain));
    smallInstances_.clear();
    for (const auto& inst : instances_) {
        if (!inst->alive) {
            continue;
        }
        if (share && inst->splitWork <= large) {
            smallInstances_.push_back(inst.get()); // capacity reserved at spawn
        } else {
            runPlan(*inst, dt, config_.jobs);
        }
    }
    if (!smallInstances_.empty()) {
        const u32 count = static_cast<u32>(smallInstances_.size());
        config_.jobs->parallelFor(count, cyskalyr::max(count / (workers * 8u), 1u), [&](u32 b, u32 e, u32) {
            for (u32 i = b; i < e; ++i) {
                runPlan(*smallInstances_[i], dt, nullptr);
            }
        });
    }
    for (const auto& inst : instances_) {
        for (const EmitterRuntime& rt : inst->emitters) {
            stats_.cpuAlive += rt.plan == EmitterRuntime::Plan::Step ? rt.sim.aliveCount() : 0u;
        }
    }
}

// LOD, culling, spawn timeline: decides the step of an emitter, and records it if it is for the GPU.
void VfxWorld::planEmitter(Instance& inst, u32 index, f32 dt, f32 cpuBudgetScale, f32 gpuBudgetScale) {
    const VfxEmitter& e = inst.system.emitters()[index];
    EmitterRuntime& rt = inst.emitters[index];
    EmitterRuntimeInfo& info = rt.info;

    // ---- LOD / culling ----
    const f64 d = cyskalyr::distance(camera_.position, inst.position);
    u32 level = 0;
    for (const f32 threshold : e.lod.distances) {
        level += d > threshold ? 1u : 0u;
    }
    info.lodLevel = level;
    const Vec3 camRel = cyskalyr::toCameraRelative(inst.position, camera_.position);
    const bool culled = e.lod.cullBehavior != CullBehavior::None &&
                        (d > e.lod.maxDistance ||
                         (e.lod.frustumCulling != 0 && sphereOutside(camera_.frustum, camRel, e.boundsRadius * inst.placement.scale)));
    info.culled = culled;
    info.rateScale = e.lod.spawnRateScale[level] * (rt.cpu ? cpuBudgetScale : gpuBudgetScale);
    info.collisions = d <= e.lod.disableCollisionDistance;
    info.fluids = d <= e.lod.disableFluid3DDistance;
    info.active = !culled || e.lod.cullBehavior == CullBehavior::TickLowRate;

    f32 stepDt = dt;
    if (culled) {
        ++stats_.culledEmitters;
        switch (e.lod.cullBehavior) {
        case CullBehavior::Pause: return;
        case CullBehavior::Kill:
            if (rt.cpu) {
                rt.plan = EmitterRuntime::Plan::Clear;
            } else {
                rt.clear = true;
                rt.bornAgain = 0;
            }
            return;
        case CullBehavior::TickLowRate:
            rt.lowRateAccum += dt;
            if (rt.lowRateAccum < e.lod.lowRateInterval) {
                return;
            }
            stepDt = rt.lowRateAccum;
            rt.lowRateAccum = 0.0f;
            break;
        case CullBehavior::None: break;
        }
    }

    info.simOrigin = e.space == SimSpace::World ? worldSpaceOrigin(inst) : inst.position;

    // ---- timeline ----
    u32 spawnCount = advanceSpawnTimeline(e, rt.spawn, stepDt, info.rateScale);
    if (spawnCount != 0) {
        rt.givenUp = 0.0f;
    }
    const u32 again = cyskalyr::min(rt.bornAgain, 0xFFFFFFFFu - spawnCount);
    rt.bornAgain = 0;
    spawnCount += again;
    const u32 spawnBase = rt.spawn.nextParticleId;
    rt.spawn.nextParticleId += spawnCount;
    const u32 eventBase = rt.spawn.nextParticleId;
    rt.spawn.nextParticleId += rt.eventReserve;

    const Vec3 systemToSim = e.space == SimSpace::World ? cyskalyr::toCameraRelative(inst.position, info.simOrigin) : Vec3{};
    const VfxPlacement& placement = inst.placement;
    const Vec3 spawnOrigin = systemToSim + placement.toWorld(e.localOffset);
    // The particles of a World emitter do not turn with the effect.
    const VfxPlacement formerPlacement = e.space == SimSpace::World ? placement : rt.placement;
    rt.placement = placement;
    const Vec3 shift = rt.pendingShift;
    rt.pendingShift = {};
    const u32 tick = info.tick++;

    // A parent that did not step keeps its last events, already read.
    // They are placed in its simulation space, as it was when it emitted them. Between
    // two Local emitters that is the effect itself, wherever it went since.
    const EmitterRuntime* parent = rt.parentIndex >= 0 ? &inst.emitters[static_cast<u32>(rt.parentIndex)] : nullptr;
    if (parent != nullptr && !parent->stepped) {
        parent = nullptr;
    }
    Vec3 parentToSim{};
    VfxPlacement parentChange{};
    if (parent != nullptr) {
        if (e.space == SimSpace::World || inst.system.emitters()[static_cast<u32>(rt.parentIndex)].space == SimSpace::World) {
            parentToSim = cyskalyr::toCameraRelative(parent->info.simOrigin, info.simOrigin);
        } else {
            parentChange = placement.since(parent->placement);
        }
    }

    if (rt.cpu) {
        ++stats_.cpuEmitters;
        CpuStepContext& ctx = rt.step;
        ctx = {};
        ctx.dt = stepDt;
        ctx.time = rt.spawn.time;
        ctx.tick = tick;
        ctx.spawnCount = spawnCount;
        ctx.spawnBaseId = spawnBase;
        ctx.eventSpawnBaseId = eventBase;
        ctx.eventSpawnIds = rt.eventReserve;
        ctx.spawnOrigin = spawnOrigin;
        ctx.originShift = shift;
        ctx.simOrigin = info.simOrigin;
        ctx.systemToSim = systemToSim;
        ctx.collisionsEnabled = info.collisions;
        ctx.fluidEnabled = info.fluids;
        rt.readsParent = parent != nullptr && parent->cpu;
        ctx.parentToSim = parentToSim;
        ctx.placement = placement;
        ctx.change = placement.since(formerPlacement);
        ctx.parentChange = parentChange;
        rt.plan = EmitterRuntime::Plan::Step;
        rt.stepped = true;
        const u64 work = static_cast<u64>(rt.sim.aliveCount()) + cyskalyr::min(spawnCount, rt.capacity) + 16u;
        inst.work += work;
        inst.splitWork += work > config_.grain ? work : 0u;
    } else {
        ++stats_.gpuEmitters;
        // The last events of a parent are read in the tick after them at the latest.
        const bool mayGetEvents = rt.parentIndex >= 0 && inst.emitters[static_cast<u32>(rt.parentIndex)].stillTicks < 2u;
        if (spawnCount > 0 || mayGetEvents) {
            rt.sinceSpawn = 0.0f;
            rt.longestLife = cyskalyr::max(rt.longestLife, longestLifetime(e));
        } else {
            rt.sinceSpawn += stepDt;
        }
        if (gpuFrames_.size() == gpuFrames_.capacity()) {
            return; // capacity reserved at spawn; never allocate in tick
        }
        GpuEmitterFrame f{};
        f.instance = inst.handle;
        f.emitterIndex = index;
        f.target = e.target;
        f.lodLevel = level;
        f.worldTick = tick_;
        f.simOrigin = info.simOrigin;
        f.placement = placement;
        f.formerPlacement = formerPlacement;
        f.onceSpawned = again + cyskalyr::min(rt.spawn.onceSpawned, 0xFFFFFFFFu - again);
        gpu::GpuFrameConstants& c = f.constants;
        c.time = {stepDt, rt.spawn.time, info.rateScale, stepDt > 0.0f ? 1.0f / stepDt : 0.0f};
        c.frame = {tick, spawnCount, spawnBase, rt.capacity};
        u32 flags = info.collisions ? gpu::CYN_FRAME_FLAG_COLLISIONS : 0u;
        if (e.target == SimTarget::Hybrid) {
            flags |= gpu::CYN_FRAME_FLAG_EVENTS_TO_CPU;
        }
        if (rt.clear) {
            flags |= gpu::CYN_FRAME_FLAG_CLEAR;
            rt.clear = false;
        }
        if (!placement.isIdentity()) {
            flags |= gpu::CYN_FRAME_FLAG_PLACED | (e.space == SimSpace::Local ? gpu::CYN_FRAME_FLAG_PLACED_MODULES : 0u);
        }
        if (!parentChange.isIdentity()) {
            flags |= gpu::CYN_FRAME_FLAG_EVENTS_TURNED;
        }
        c.emitter = {e.seed, index, flags, rt.eventCapacity};
        c.originShift = {shift.x, shift.y, shift.z, 0.0f};
        c.emitterOrigin = {spawnOrigin.x, spawnOrigin.y, spawnOrigin.z, placement.scale};
        c.rotation = packQuat(placement.rotation);
        packTurn(f);
        c.systemToSim = {systemToSim.x, systemToSim.y, systemToSim.z, 0.0f};
        if (e.space == SimSpace::World) {
            const Vec3 worldToSim = cyskalyr::toCameraRelative(WorldPos{}, info.simOrigin);
            c.worldToSim = {worldToSim.x, worldToSim.y, worldToSim.z, 0.0f};
        }
        const Vec3 simToCam = cyskalyr::toCameraRelative(info.simOrigin, camera_.position);
        c.simToCamera = {simToCam.x, simToCam.y, simToCam.z, 0.0f};
        if (const SpawnFromEvents* sfe = e.graph.find<SpawnFromEvents>()) {
            c.eventSpawn = {sfe->countPerEvent, sfe->eventType, cyskalyr::min(sfe->maxSpawnsPerFrame, rt.eventReserve), eventBase};
            const u32 parentCapacity = parent != nullptr ? parent->eventCapacity : 0u;
            c.eventSpawnParams = {sfe->velocityInherit, static_cast<f32>(parentCapacity), 0.0f, 0.0f};
            c.parentToSim = {parentToSim.x, parentToSim.y, parentToSim.z, parentChange.scale};
            c.eventTurn = packQuat(parentChange.rotation);
        }
        gpuFrames_.push_back(f);
        rt.stepped = true;
    }
}

} // namespace cynebyr
