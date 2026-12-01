#pragma once

#include "cynebyr/core/Types.h"

namespace cynebyr {

inline constexpr u32 kVersionMajor = 1;
inline constexpr u32 kVersionMinor = 0;
inline constexpr u32 kVersionPatch = 0;
inline constexpr const char* kVersionString = "1.0.0";

// Binary .cynebyr asset format version (bumped on incompatible layout changes only:
// fields are tagged, unknown fields are skipped by readers).
inline constexpr u32 kAssetFormatVersion = 1;

} // namespace cynebyr
