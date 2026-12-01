#pragma once

// Static validation of VFX graphs before CPU simulation or Slang code generation:
// type / value checks, SpawnFromEvents cycles, dead writes ("dead code"), reads of attributes
// nobody writes, GPU-specific rules, and the minimal SoA AttributeLayout of each emitter.

#include "cynebyr/graph/AttributeLayout.h"
#include "cynebyr/graph/VfxSystem.h"
#include "cynebyr/shared/GpuFluidDesc.h"

#include <string>
#include <vector>

namespace cynebyr {

enum class DiagnosticSeverity : cysokl::u8 {
    Info = 0,
    Warning = 1,
    Error = 2,
};

struct GraphDiagnostic {
    DiagnosticSeverity severity = DiagnosticSeverity::Info;
    cysokl::i32 emitterIndex = -1;
    cysokl::i32 moduleIndex = -1;
    std::string code;    // stable machine-readable id, e.g. "dead-write", "event-cycle"
    std::string message; // human-readable explanation
};

struct GraphValidationResult {
    std::vector<GraphDiagnostic> diagnostics;
    std::vector<AttributeLayout> layouts; // one per validated emitter

    [[nodiscard]] cysokl::u32 count(DiagnosticSeverity s) const noexcept;
    [[nodiscard]] bool ok() const noexcept { return count(DiagnosticSeverity::Error) == 0; }
    [[nodiscard]] bool has(std::string_view code) const noexcept;
    [[nodiscard]] std::string format() const;
};

// Validates one emitter. `system` (optional) resolves SpawnFromEvents sources and fluid names.
[[nodiscard]] GraphValidationResult validateEmitter(const VfxEmitter& emitter, const VfxSystem* system = nullptr,
                                                    cysokl::i32 emitterIndex = -1);
// Validates every emitter + system-level rules (event graph cycles, fluids, bindings).
[[nodiscard]] GraphValidationResult validateSystem(const VfxSystem& system);

// Total GPU event buffer capacity of an emitter (sum of EmitEvent* maxPerFrame budgets).
[[nodiscard]] cysokl::u32 eventBufferCapacity(const VfxEmitter& emitter) noexcept;

} // namespace cynebyr
