#pragma once

#include "cynebyr/core/Types.h"

namespace cynebyr {

inline constexpr cysokl::u32 kVersionMajor = 2;
inline constexpr cysokl::u32 kVersionMinor = 0;
inline constexpr cysokl::u32 kVersionPatch = 1;
inline constexpr const char* kVersionString = "2.0.1";

// Binary .cynebyr asset format version (bumped on incompatible changes: fields are tagged, unknown
// fields are skipped by readers). Version 2 (CyNebyr 2.0): Cyngine's frame and unit (+X forward,
// +Z up, cm), InitCone::halfAngle in radians. Version 1 files (CyNebyr 1.x: +Y up, metres) are
// refused: their values would be read in the wrong frame and unit.
inline constexpr cysokl::u32 kAssetFormatVersion = 2;

} // namespace cynebyr
