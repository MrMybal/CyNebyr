#include "cynebyr/graph/VfxEmitter.h"
#include "../core/Prelude.h"

#include <cmath>

namespace cynebyr {
namespace {

// Bursts firing in the loop-local window (t0, t1]. `Real` is f32, then f64 once the emitter has run for long
// (advanceClock).
template <class Real>
u32 fireBursts(const VfxEmitter& emitter, EmitterSpawnState& state, Real /*t0*/, Real t1, f32 rateScale) noexcept {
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
            const Real fireTime = static_cast<Real>(burst->time) +
                                  (repeats ? static_cast<Real>(fired) * static_cast<Real>(burst->interval) : Real(0));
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

// The timeline between `from` and `to` (seconds since the emitter was made).
template <class Real>
u32 spawnBetween(const VfxEmitter& emitter, EmitterSpawnState& state, Real from, Real to, f32 rateScale) noexcept {
    const Real t0 = from - static_cast<Real>(emitter.startDelay);
    const Real t1 = to - static_cast<Real>(emitter.startDelay);
    if (t1 <= Real(0)) {
        return 0;
    }
    const Real start = t0 > Real(0) ? t0 : Real(0);
    const Real duration = static_cast<Real>(emitter.duration);
    const bool bounded = emitter.duration > 0.0f;
    const bool looping = emitter.looping != 0;

    u32 spawned = 0;
    Real activeDt = t1 - start;

    if (bounded && !looping) {
        if (start >= duration) {
            state.finished = true;
            return 0;
        }
        const Real end = t1 < duration ? t1 : duration;
        activeDt = end - start;
        spawned += fireBursts(emitter, state, start, end, rateScale);
    } else if (bounded && looping) {
        const Real loop0 = cyskalyr::floor(start / duration);
        const Real loop1 = cyskalyr::floor(t1 / duration);
        const Real local0 = start - loop0 * duration;
        const Real local1 = t1 - loop1 * duration;
        if (loop1 > loop0) {
            spawned += fireBursts(emitter, state, local0, duration, rateScale);
            state.burstsFired.fill(0);
            spawned += fireBursts(emitter, state, Real(0), local1, rateScale);
        } else {
            spawned += fireBursts(emitter, state, local0, local1, rateScale);
        }
    } else {
        spawned += fireBursts(emitter, state, start, t1, rateScale);
    }

    state.rateAccumulator += totalRate(emitter) * rateScale * static_cast<f32>(activeDt);
    const f32 whole = cyskalyr::floor(state.rateAccumulator);
    state.rateAccumulator -= whole;
    spawned += static_cast<u32>(whole);
    return spawned;
}

} // namespace

u32 advanceSpawnTimeline(const VfxEmitter& emitter, EmitterSpawnState& state, f32 dt, f32 rateScale) noexcept {
    if (state.finished || dt <= 0.0f) {
        return 0;
    }
    const f32 before = state.time;
    const f64 preciseBefore = state.preciseTime != 0.0 ? state.preciseTime : static_cast<f64>(before);
    advanceClock(state.time, state.preciseTime, dt);
    if (state.preciseTime != 0.0) {
        return spawnBetween<f64>(emitter, state, preciseBefore, state.preciseTime, rateScale);
    }
    return spawnBetween<f32>(emitter, state, before, state.time, rateScale);
}

bool spawnTimelineOver(const VfxEmitter& emitter, const EmitterSpawnState& state) noexcept {
    const bool bounded = emitter.duration > 0.0f;
    if (state.finished) {
        return true;
    }
    if (bounded && emitter.looping == 0) {
        const f64 time = state.preciseTime != 0.0 ? state.preciseTime : static_cast<f64>(state.time);
        if (time - static_cast<f64>(emitter.startDelay) >= static_cast<f64>(emitter.duration)) {
            return true;
        }
    }
    if (totalRate(emitter) > 0.0f) {
        return false;
    }
    u32 burstIndex = 0;
    for (const VfxModule& m : emitter.graph.modules()) {
        const SpawnBurst* burst = std::get_if<SpawnBurst>(&m);
        if (burst == nullptr) {
            continue;
        }
        if (burstIndex >= EmitterSpawnState::kMaxBurstModules) {
            break;
        }
        const u32 fired = state.burstsFired[burstIndex++];
        const u32 cycles = burst->interval > 0.0f ? burst->cycles : 1u;
        const bool again = (bounded && emitter.looping != 0) || cycles == 0 || fired < cycles;
        if (burst->count != 0 && again) {
            return false;
        }
    }
    return true;
}

f32 longestLifetime(const VfxEmitter& emitter) noexcept {
    f32 longest = 0.0f;
    bool any = false;
    for (const VfxModule& m : emitter.graph.modules()) {
        if (const InitLifetime* life = std::get_if<InitLifetime>(&m)) {
            longest = cyskalyr::max(longest, cyskalyr::max(life->min, life->max));
            any = true;
        }
    }
    return any ? longest : 1.0f; // what a particle gets without the module
}

} // namespace cynebyr
