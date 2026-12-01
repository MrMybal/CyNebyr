#include "cynebyr/graph/VfxModules.h"
#include "../core/Prelude.h"

#include <algorithm>
#include <array>
#include <utility>

namespace cynebyr {
namespace {

template <std::size_t... I>
constexpr bool checkVariantOrder(std::index_sequence<I...>) {
    return ((static_cast<std::size_t>(std::variant_alternative_t<I, VfxModule>::kType) == I) && ...);
}
static_assert(checkVariantOrder(std::make_index_sequence<std::variant_size_v<VfxModule>>{}),
              "VfxModule variant order must match ModuleType");

template <std::size_t... I>
constexpr auto makeNameTable(std::index_sequence<I...>) {
    return std::array<std::string_view, sizeof...(I)>{std::variant_alternative_t<I, VfxModule>::kName...};
}
template <std::size_t... I>
constexpr auto makeStageTable(std::index_sequence<I...>) {
    return std::array<ModuleStage, sizeof...(I)>{std::variant_alternative_t<I, VfxModule>::kStage...};
}
template <std::size_t... I>
constexpr auto makeReadTable(std::index_sequence<I...>) {
    return std::array<AttributeMask, sizeof...(I)>{std::variant_alternative_t<I, VfxModule>::kReads...};
}
template <std::size_t... I>
constexpr auto makeWriteTable(std::index_sequence<I...>) {
    return std::array<AttributeMask, sizeof...(I)>{std::variant_alternative_t<I, VfxModule>::kWrites...};
}
using Seq = std::make_index_sequence<std::variant_size_v<VfxModule>>;
constexpr auto kNames = makeNameTable(Seq{});
constexpr auto kStages = makeStageTable(Seq{});
constexpr auto kReadsTable = makeReadTable(Seq{});
constexpr auto kWritesTable = makeWriteTable(Seq{});

template <std::size_t I>
VfxModule makeAt() {
    return VfxModule{std::in_place_index<I>};
}
template <std::size_t... I>
constexpr auto makeFactoryTable(std::index_sequence<I...>) {
    return std::array<VfxModule (*)(), sizeof...(I)>{&makeAt<I>...};
}
constexpr auto kFactories = makeFactoryTable(Seq{});

} // namespace

ModuleType moduleType(const VfxModule& m) noexcept { return static_cast<ModuleType>(m.index()); }
ModuleStage moduleStage(const VfxModule& m) noexcept { return kStages[m.index()]; }
ModuleStage moduleStage(ModuleType t) noexcept { return kStages[static_cast<std::size_t>(t)]; }
std::string_view moduleName(ModuleType t) noexcept {
    const auto i = static_cast<std::size_t>(t);
    return i < kNames.size() ? kNames[i] : std::string_view{"Unknown"};
}
std::string_view moduleName(const VfxModule& m) noexcept { return kNames[m.index()]; }
bool moduleTypeFromName(std::string_view name, ModuleType& out) noexcept {
    for (std::size_t i = 0; i < kNames.size(); ++i) {
        if (kNames[i] == name) {
            out = static_cast<ModuleType>(i);
            return true;
        }
    }
    return false;
}
AttributeMask moduleReads(const VfxModule& m) noexcept { return kReadsTable[m.index()]; }
AttributeMask moduleWrites(const VfxModule& m) noexcept { return kWritesTable[m.index()]; }

VfxModule makeModule(ModuleType t) {
    const auto i = static_cast<std::size_t>(t);
    return i < kFactories.size() ? kFactories[i]() : VfxModule{};
}

std::string_view toString(ModuleStage s) noexcept {
    switch (s) {
    case ModuleStage::Spawn: return "Spawn";
    case ModuleStage::Init: return "Init";
    case ModuleStage::Update: return "Update";
    case ModuleStage::Collision: return "Collision";
    case ModuleStage::Event: return "Event";
    case ModuleStage::Render: return "Render";
    case ModuleStage::Count: break;
    }
    return "Unknown";
}

RenderType renderTypeOf(ModuleType t) noexcept {
    switch (t) {
    case ModuleType::BindSprite: return RenderType::Sprite;
    case ModuleType::BindRibbon: return RenderType::Ribbon;
    case ModuleType::BindMesh: return RenderType::Mesh;
    case ModuleType::BindLight: return RenderType::Light;
    case ModuleType::BindVolume: return RenderType::Volume;
    default: return RenderType::None;
    }
}

bool VfxModuleGraph::hasType(ModuleType t) const noexcept {
    return std::any_of(modules_.begin(), modules_.end(), [t](const VfxModule& m) { return moduleType(m) == t; });
}

bool VfxModuleGraph::hasStage(ModuleStage s) const noexcept {
    return std::any_of(modules_.begin(), modules_.end(), [s](const VfxModule& m) { return moduleStage(m) == s; });
}

AttributeLayout computeMinimalLayout(const VfxModuleGraph& graph) noexcept {
    AttributeMask mask = kMandatoryAttributes;
    for (const VfxModule& m : graph.modules()) {
        mask |= moduleWrites(m);
    }
    return AttributeLayout(mask);
}

std::vector<u32> VfxModuleGraph::executionOrder() const {
    std::vector<u32> order(modules_.size());
    for (u32 i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [this](u32 a, u32 b) {
        return static_cast<u32>(moduleStage(modules_[a])) < static_cast<u32>(moduleStage(modules_[b]));
    });
    return order;
}

} // namespace cynebyr
