#pragma once

// Files and child processes, for the shader tools and the asset files (not used while simulating).

#include "cynebyr/core/Status.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cynebyr {

// For messages (path::string() refuses what the code page of Windows does not have).
[[nodiscard]] std::string utf8(const std::filesystem::path& path);
// A name next to `path`, with the same extension, that no other thread or process uses.
[[nodiscard]] std::filesystem::path temporaryName(const std::filesystem::path& path);
// All its bytes, none if it cannot be read.
[[nodiscard]] std::string readFile(const std::filesystem::path& path);
// Puts `from` in the place of `to` in one step: a reader sees the old file or the new one, never a part. `to` is left
// alone if it has the same bytes already: another process may have made it, and be reading it.
[[nodiscard]] Status replaceFile(const std::filesystem::path& from, const std::filesystem::path& to);
// Writes a file through temporaryName() and replaceFile(): on failure the previous one is untouched.
[[nodiscard]] Status writeFile(const std::filesystem::path& path, std::string_view bytes);

struct ProcessResult {
    bool started = false;
    int exitCode = -1;
    std::string output; // stdout and stderr
};

// Runs an executable with these arguments, given to it as they are: no shell reads them.
[[nodiscard]] ProcessResult runProcess(const std::filesystem::path& executable,
                                       const std::vector<std::filesystem::path>& arguments);

} // namespace cynebyr
