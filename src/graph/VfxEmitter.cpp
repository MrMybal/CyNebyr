#include "cynebyr/graph/VfxEmitter.h"
#include "../core/Prelude.h"

#include <cmath>

namespace cynebyr {
namespace {

// Bursts firing in the loop-local window (t0, t1].
u32 fireBursts(const VfxEmitter& emitter, EmitterSpawnState& state, f32 /*t0*/, f32 t1, f32 rateScale) noexcept {
    u32 spawned = 0;
    u32 burstIndex = 0;
    for (const VfxModule& m : emitter.graph.modules()) {
        const SpawnBurst* burst = std::get_if<SpawnBurst>(&m);
        if (burst == nullptr) {
            continue;
        }
        if (burstIndex >= EmitterSpawnState::kMaxBurstModules) {
            break;
        }
        u32& fired = state.burstsFired[burstIndex++];
        const bool repeats = burst->interval > 0.0f;
        const u32 maxCycles = repeats ? burst->cycles : 1u;
        for (;;) {
            if (maxCycles != 0 && fired >= maxCycles) {
                break;
            }
            const f32 fireTime = burst->time + (repeats ? static_cast<f32>(fired) * burst->interval : 0.0f);
            if (fireTime > t1) {
                break;
            }
            // Every not-yet-fired burst whose time is <= t1 fires now (catch-up after long frames).
            spawned += static_cast<u32>(cyskalyr::floor(static_cast<f32>(burst->count) * rateScale + 0.5f));
            ++fired;
        }
    }
    return spawned;
}

f32 totalRate(const VfxEmitter& emitter) noexcept {
    f32 rate = 0.0f;
    for (const VfxModule& m : emitter.graph.modules()) {
        if (const SpawnRate* r = std::get_if<SpawnRate>(&m)) {
            rate += r->rate > 0.0f ? r->rate : 0.0f;
        }
    }
    return rate;
}

} // namespace

u32 advanceSpawnTimeline(const VfxEmitter& emitter, EmitterSpawnState& state, f32 dt, f32 rateScale) noexcept {
    if (state.finished || dt <= 0.0f) {
        return 0;
    }
    const f32 t0 = state.time - emitter.startDelay;
    state.time += dt;
    const f32 t1 = state.time - emitter.startDelay;
    if (t1 <= 0.0f) {
        return 0;
    }
    const f32 start = t0 > 0.0f ? t0 : 0.0f;
    const bool bounded = emitter.duration > 0.0f;
    const bool looping = emitter.looping != 0;

    u32 spawned = 0;
    f32 activeDt = t1 - start;

    if (bounded && !looping) {
        if (start >= emitter.duration) {
            state.finished = true;
            return 0;
        }
        const f32 end = t1 < emitter.duration ? t1 : emitter.duration;
        activeDt = end - start;
        spawned += fireBursts(emitter, state, start, end, rateScale);
    } else if (bounded && looping) {
        const f32 d = emitter.duration;
        const f32 loop0 = cyskalyr::floor(start / d);
        const f32 loop1 = cyskalyr::floor(t1 / d);
        const f32 local0 = start - loop0 * d;
        const f32 local1 = t1 - loop1 * d;
        if (loop1 > loop0) {
            spawned += fireBursts(emitter, state, local0, d, rateScale);
            state.burstsFired.fill(0);
            spawned += fireBursts(emitter, state, 0.0f, local1, rateScale);
        } else {
            spawned += fireBursts(emitter, state, local0, local1, rateScale);
        }
    } else {
        spawned += fireBursts(emitter, state, start, t1, rateScale);
    }

    state.rateAccumulator += totalRate(emitter) * rateScale * activeDt;
    const f32 whole = cyskalyr::floor(state.rateAccumulator);
    state.rateAccumulator -= whole;
    spawned += static_cast<u32>(whole);
    return spawned;
}

} // namespace cynebyr
