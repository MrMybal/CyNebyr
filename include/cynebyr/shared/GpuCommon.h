#ifndef CYNEBYR_SHARED_GPU_COMMON_H
#define CYNEBYR_SHARED_GPU_COMMON_H

// Dual-language header: compiled both as C++20 and as Slang (#include from CyNebyrShared.slang).
// Rules for every shared/ header:
//   * only `uint`, `int`, `float`, `float4`, `uint4` fields;
//   * every struct is a multiple of 16 bytes, float4/uint4 fields start on a 16-byte offset;
//   * no matrices (columns are stored as float4 and multiplied explicitly) -> no layout ambiguity;
//   * the C++ side static_asserts sizes and offsets (tests/Contracts.cpp re-checks them).

#if defined(__SLANG__) || defined(CYN_SLANG)
#define CYN_LANG_SLANG 1
#define CYN_GPU_NAMESPACE_BEGIN
#define CYN_GPU_NAMESPACE_END
#define CYN_STATIC_ASSERT(cond, msg)
#define CYN_CONST(T, name, value) static const T name = value
#define CYN_OFFSET_CHECK(S, field, off)
#else
#define CYN_LANG_SLANG 0
#include <cstddef>
#include <cstdint>
#define CYN_GPU_NAMESPACE_BEGIN namespace cynebyr::gpu {
#define CYN_GPU_NAMESPACE_END }
#define CYN_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#define CYN_CONST(T, name, value) inline constexpr T name = value
#define CYN_OFFSET_CHECK(S, field, off) static_assert(offsetof(S, field) == (off), #S "::" #field " offset mismatch")

namespace cynebyr::gpu {
using uint = std::uint32_t;
struct alignas(16) float4 {
    float x, y, z, w;
};
struct alignas(16) uint4 {
    uint x, y, z, w;
};
static_assert(sizeof(float4) == 16 && sizeof(uint4) == 16, "vector size");
} // namespace cynebyr::gpu
#endif

#define CYN_SIZE_CHECK(S, bytes) CYN_STATIC_ASSERT(sizeof(S) == (bytes) && (sizeof(S) % 16) == 0, #S " size mismatch")

CYN_GPU_NAMESPACE_BEGIN

// Default compute workgroup size used by every generated particle kernel.
CYN_CONST(uint, CYN_THREAD_GROUP_SIZE, 64u);

CYN_GPU_NAMESPACE_END

#endif // CYNEBYR_SHARED_GPU_COMMON_H
