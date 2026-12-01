#pragma once

#include "cynebyr/core/Types.h"

#include <string>
#include <string_view>
#include <utility>

namespace cynebyr {

enum class StatusCode : cysokl::u32 {
    Ok = 0,
    InvalidArgument,
    OutOfMemory,
    NotFound,
    ParseError,
    VersionMismatch,
    ValidationFailed,
    Unsupported,
    IoError,
    GpuError,
};

[[nodiscard]] constexpr std::string_view toString(StatusCode code) noexcept {
    switch (code) {
    case StatusCode::Ok: return "Ok";
    case StatusCode::InvalidArgument: return "InvalidArgument";
    case StatusCode::OutOfMemory: return "OutOfMemory";
    case StatusCode::NotFound: return "NotFound";
    case StatusCode::ParseError: return "ParseError";
    case StatusCode::VersionMismatch: return "VersionMismatch";
    case StatusCode::ValidationFailed: return "ValidationFailed";
    case StatusCode::Unsupported: return "Unsupported";
    case StatusCode::IoError: return "IoError";
    case StatusCode::GpuError: return "GpuError";
    }
    return "Unknown";
}

// Lightweight result type. The message string is only allocated on error paths.
class [[nodiscard]] Status {
public:
    Status() noexcept = default;
    Status(StatusCode code, std::string message) : code_(code), message_(std::move(message)) {}

    [[nodiscard]] static Status ok() noexcept { return {}; }
    [[nodiscard]] static Status error(StatusCode code, std::string message) { return {code, std::move(message)}; }

    [[nodiscard]] bool isOk() const noexcept { return code_ == StatusCode::Ok; }
    [[nodiscard]] explicit operator bool() const noexcept { return isOk(); }
    [[nodiscard]] StatusCode code() const noexcept { return code_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }

private:
    StatusCode code_ = StatusCode::Ok;
    std::string message_;
};

} // namespace cynebyr
