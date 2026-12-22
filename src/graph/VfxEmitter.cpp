#include "cynebyr/graph/VfxEmitter.h"
#include "../core/Prelude.h"

#include <cmath>

namespace cynebyr {
namespace {

constexpr u64 kMost = 0xFFFFFFFFu;

// A whole number of particles: none if it is not a number.
template <class Real>
u64 held(Real count) noexcept {
    return !(count > Real(0)) ? 0u : count < Real(4294967296.0) ? static_cast<u64>(count) : kMost;
}

// How many of its shots a burst that fired `fired` of them has made at `now`. `Real` is f32, then f64 once the
// emitter has run for long (advanceClock).
template <class Real>
u32 shotsAt(const SpawnBurst& burst, u32 fired, Real now) noexcept {
    const bool repeats = burst.interval > 0.0f;
    const u32 most = !repeats ? 1u : burst.cycles != 0 ? burst.cycles : static_cast<u32>(kMost);
    const Real interval = repeats ? static_cast<Real>(cyskalyr::max(burst.interval, kMinBurstInterval)) : Real(0);
    const auto made = [&](u32 shot) { return static_cast<Real>(burst.time) + static_cast<Real>(shot) * interval <= now; };
    if (fired >= most || !made(fired)) {
        return fired;
    }
    if (!repeats) {
        return 1u;
    }
    // About, by division; then exactly those whose time has come, as rounded.
    const f64 about = (static_cast<f64>(now) - static_cast<f64>(burst.time)) / static_cast<f64>(interval);
    u32 shots = about >= static_cast<f64>(most) ? most : cyskalyr::max(static_cast<u32>(about), fired + 1u);
    while (shots > fired + 1u && !made(shots - 1u)) {
        --shots;
    }
    while (shots < most && made(shots)) {
        ++shots;
    }
    return shots;
}

// Its shots are all there will ever be.
bool endsForGood(const VfxEmitter& emitter, const SpawnBurst& burst) noexcept {
    return (burst.interval <= 0.0f || burst.cycles != 0) && (emitter.duration <= 0.0f || emitter.looping == 0);
}

// Every shot not made yet whose time is <= t1 (loop-local) is made now (catch-up after long frames). Those that do
// not come again wait while nothing can be born; the ones already due at `before`, the end of the last step, are
// given up at `now` once their particles would be dead.
template <class Real>
u64 fireBursts(const VfxEmitter& emitter, EmitterSpawnState& state, Real t1, f32 rateScale, Real before = Real(0),
               Real now = Real(0)) noexcept {
    u64 spawned = 0;
    u64 once = 0;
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
        const bool lastChance = endsForGood(emitter, *burst);
        if (lastChance && before > Real(0) && shotsAt(*burst, fired, cyskalyr::min(before, t1)) != fired) {
            const Real dead = now - static_cast<Real>(longestLifetime(emitter));
            fired = shotsAt(*burst, fired, cyskalyr::min(cyskalyr::min(before, t1), dead));
        }
        if (lastChance && !(rateScale > 0.0f)) {
            continue;
        }
        const u32 shots = shotsAt(*burst, fired, t1);
        const f32 scaled = cyskalyr::floor(static_cast<f32>(burst->count) * rateScale + 0.5f);
        const u64 each = held(burst->count != 0 && rateScale > 0.0f ? cyskalyr::max(scaled, 1.0f) : scaled);
        const u64 particles = cyskalyr::min((shots - fired) * each, kMost);
        spawned += particles;
        once += lastChance ? particles : 0u;
        fired = shots;
    }
    state.onceSpawned = static_cast<u32>(cyskalyr::min(once, kMost));
    return cyskalyr::min(spawned, kMost);
}

// A burst whose time has come waits for its particles.
template <class Real>
bool burstsWait(const VfxEmitter& emitter, const EmitterSpawnState& state, Real t1) noexcept {
    u32 burstIndex = 0;
    for (const VfxModule& m : emitter.graph.modules()) {
        if (const SpawnBurst* burst = std::get_if<SpawnBurst>(&m)) {
            if (burstIndex >= EmitterSpawnState::kMaxBurstModules) {
                break;
            }
            const u32 fired = state.burstsFired[burstIndex++];
            if (burst->count != 0 && shotsAt(*burst, fired, t1) != fired) {
                return true;
            }
        }
    }
    return false;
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
u64 spawnBetween(const VfxEmitter& emitter, EmitterSpawnState& state, Real from, Real to, f32 rateScale) noexcept {
    const Real t0 = from - static_cast<Real>(emitter.startDelay);
    const Real t1 = to - static_cast<Real>(emitter.startDelay);
    if (t1 <= Real(0)) {
        return 0;
    }
    const Real start = t0 > Real(0) ? t0 : Real(0);
    const Real duration = static_cast<Real>(emitter.duration);
    const bool bounded = emitter.duration > 0.0f;
    const bool looping = emitter.looping != 0;

    u64 spawned = 0;
    Real activeDt = t1 - start;

    if (bounded && !looping) {
        const Real end = t1 < duration ? t1 : duration;
        spawned += fireBursts(emitter, state, end, rateScale, t0, t1);
        if (start >= duration) {
            state.finished = !burstsWait(emitter, state, duration);
            return spawned;
        }
        activeDt = end - start;
    } else if (bounded && looping) {
        const Real loopTime = cyskalyr::max(duration, static_cast<Real>(kMinLoopDuration));
        const Real loop0 = cyskalyr::floor(start / loopTime);
        const Real loop1 = cyskalyr::floor(t1 / loopTime);
        const Real local1 = t1 - loop1 * loopTime;
        if (loop1 > loop0) {
            spawned += fireBursts(emitter, state, loopTime, rateScale);
            state.burstsFired.fill(0);
            if (const Real whole = loop1 - loop0 - Real(1); whole > Real(0)) { // those the step goes through
                const u64 each = fireBursts(emitter, state, loopTime, rateScale);
                spawned += cyskalyr::min(each * held(whole), kMost);
                state.burstsFired.fill(0);
            }
            spawned += fireBursts(emitter, state, local1, rateScale);
        } else {
            spawned += fireBursts(emitter, state, local1, rateScale);
        }
    } else {
        spawned += fireBursts(emitter, state, t1, rateScale, t0, t1);
    }

    state.rateAccumulator += totalRate(emitter) * rateScale * static_cast<f32>(activeDt);
    const f32 whole = cyskalyr::floor(state.rateAccumulator);
    spawned += held(whole);
    state.rateAccumulator = whole < 4294967296.0f ? state.rateAccumulator - whole : 0.0f;
    return spawned;
}

} // namespace

u32 advanceSpawnTimeline(const VfxEmitter& emitter, EmitterSpawnState& state, f32 dt, f32 rateScale) noexcept {
    state.onceSpawned = 0;
    if (state.finished || dt <= 0.0f) {
        return 0;
    }
    const f32 before = state.time;
    const f64 preciseBefore = state.preciseTime != 0.0 ? state.preciseTime : static_cast<f64>(before);
    advanceClock(state.time, state.preciseTime, dt);
    const u64 spawned = state.preciseTime != 0.0
                            ? spawnBetween<f64>(emitter, state, preciseBefore, state.preciseTime, rateScale)
                            : spawnBetween<f32>(emitter, state, before, state.time, rateScale);
    return static_cast<u32>(cyskalyr::min(spawned, kMost));
}

bool spawnTimelineOver(const VfxEmitter& emitter, const EmitterSpawnState& state) noexcept {
    const bool bounded = emitter.duration > 0.0f;
    if (state.finished) {
        return true;
    }
    if (bounded && emitter.looping == 0) {
        const f64 time = state.preciseTime != 0.0 ? state.preciseTime : static_cast<f64>(state.time);
        if (time - static_cast<f64>(emitter.startDelay) >= static_cast<f64>(emitter.duration)) {
            return !(state.preciseTime != 0.0 ? burstsWait(emitter, state, static_cast<f64>(emitter.duration)) // as spawnBetween()
                                              : burstsWait(emitter, state, emitter.duration));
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
