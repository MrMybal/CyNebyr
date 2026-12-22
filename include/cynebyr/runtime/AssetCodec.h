#pragma once

// Standalone binary `.cynebyr` asset format + IVfxAssetCodec (future CyKive backend).
//
// Layout (little endian):
//   "CYNB" | u32 formatVersion | u32 flags | u64 payloadHash (FNV-1a of the payload) | payload
// Payload = tagged records (u64 nameHash, u8 typeTag, u32 byteSize, bytes): unknown records are
// skipped by readers, so newer writers stay readable by older readers (forward compatible).

#include "cynebyr/core/Status.h"
#include "cynebyr/graph/VfxLimits.h"
#include "cynebyr/graph/VfxSystem.h"

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace cynebyr {

class IVfxAssetCodec {
public:
    virtual ~IVfxAssetCodec() = default;
    [[nodiscard]] virtual std::string_view formatName() const noexcept = 0;
    [[nodiscard]] virtual Status encode(const VfxSystem& system, std::vector<cysokl::u8>& out) const = 0;
    [[nodiscard]] virtual Status decode(std::span<const cysokl::u8> bytes, VfxSystem& out) const = 0;
};

class CyNebyrBinaryCodec final : public IVfxAssetCodec {
public:
    [[nodiscard]] std::string_view formatName() const noexcept override { return "cynebyr-binary-v1"; }
    [[nodiscard]] Status encode(const VfxSystem& system, std::vector<cysokl::u8>& out) const override;
    [[nodiscard]] Status decode(std::span<const cysokl::u8> bytes, VfxSystem& out) const override;
};

// Writes another file, then puts it in the place of `path`: on failure the former file is whole. Windows refuses while
// a program keeps the former one open; the call then tries again for a moment before it gives up.
[[nodiscard]] Status saveVfxSystem(const VfxSystem& system, const std::filesystem::path& path,
                                   const IVfxAssetCodec* codec = nullptr);
// Refuses, with a message and without touching `out`, an effect larger than `limits`.
[[nodiscard]] Status loadVfxSystem(const std::filesystem::path& path, VfxSystem& out,
                                   const IVfxAssetCodec* codec = nullptr, const VfxLimits& limits = {});

} // namespace cynebyr
