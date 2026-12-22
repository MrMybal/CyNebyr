#include "System.h"
#include "Prelude.h"

#include <atomic>
#include <fstream>
#include <iterator>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace cynebyr {

std::string utf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

std::filesystem::path temporaryName(const std::filesystem::path& path) {
    static std::atomic<u32> counter{0};
#if defined(_WIN32)
    const unsigned long process = ::GetCurrentProcessId();
#else
    const long process = static_cast<long>(::getpid());
#endif
    std::filesystem::path name = path.stem();
    name += ".tmp" + std::to_string(process) + "_" + std::to_string(counter.fetch_add(1));
    name += path.extension();
    return path.parent_path() / name;
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

Status replaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(to, ec) && std::filesystem::file_size(to, ec) == std::filesystem::file_size(from, ec) &&
        !ec && readFile(to) == readFile(from)) {
        std::filesystem::remove(from, ec);
        return Status::ok();
    }
    std::filesystem::rename(from, to, ec); // replaces an existing file, on Windows too
#if defined(_WIN32)
    // Not while another program or thread reads it: that does not last.
    std::error_code unknown;
    for (int attempt = 0; attempt < 50 && ec && std::filesystem::is_regular_file(to, unknown); ++attempt) {
        ::Sleep(2);
        std::filesystem::rename(from, to, ec);
    }
#endif
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(from, ignored);
        return Status::error(StatusCode::IoError, "cannot write " + utf8(to) + ": " + ec.message());
    }
    return Status::ok();
}

Status writeFile(const std::filesystem::path& path, std::string_view bytes) {
    const std::filesystem::path temporary = temporaryName(path);
    std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close(); // what is still in memory is written here: a full disk may only show now
    if (!f) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return Status::error(StatusCode::IoError, "cannot write " + utf8(path));
    }
    return replaceFile(temporary, path);
}

#if defined(_WIN32)
namespace {

// The rules every C runtime follows to split a command line (CommandLineToArgvW).
void appendArgument(std::wstring& line, const std::wstring& argument) {
    if (!line.empty()) {
        line += L' ';
    }
    line += L'"';
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        line.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        line += c;
    }
    line.append(backslashes * 2, L'\\');
    line += L'"';
}

} // namespace

ProcessResult runProcess(const std::filesystem::path& executable, const std::vector<std::filesystem::path>& arguments) {
    ProcessResult result;
    // Windows gives scripts to cmd.exe, which reads the arguments in its own way.
    std::wstring extension = executable.extension().wstring();
    for (wchar_t& c : extension) {
        c = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    }
    if (extension == L".bat" || extension == L".cmd") {
        result.output = "a script cannot be used here, an executable is needed";
        return result;
    }
    std::wstring line;
    appendArgument(line, executable.wstring());
    for (const std::filesystem::path& a : arguments) {
        appendArgument(line, a.native());
    }

    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd = nullptr;
    HANDLE writeEnd = nullptr;
    if (::CreatePipe(&readEnd, &writeEnd, &inherited, 0) == 0) {
        return result;
    }
    ::SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nothing = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);

    // Only these handles go to the child: several are started at the same time, and one that held the pipe
    // of another would keep it open.
    HANDLE handles[2] = {writeEnd, nothing};
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nothing;
    startup.StartupInfo.hStdOutput = writeEnd;
    startup.StartupInfo.hStdError = writeEnd;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    PROCESS_INFORMATION process{};
    if (nothing != INVALID_HANDLE_VALUE && ::InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size) != 0) {
        if (::UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles),
                                        nullptr, nullptr) != 0) {
            result.started = ::CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE,
                                              EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
                                              &startup.StartupInfo, &process) != 0;
        }
        ::DeleteProcThreadAttributeList(startup.lpAttributeList);
    }
    ::CloseHandle(writeEnd);
    if (nothing != INVALID_HANDLE_VALUE) {
        ::CloseHandle(nothing);
    }
    if (result.started) {
        char buffer[4096];
        DWORD read = 0;
        while (::ReadFile(readEnd, buffer, sizeof(buffer), &read, nullptr) != 0 && read > 0) {
            result.output.append(buffer, read);
        }
        ::WaitForSingleObject(process.hProcess, INFINITE);
        DWORD code = 1;
        ::GetExitCodeProcess(process.hProcess, &code);
        result.exitCode = static_cast<int>(code);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
    }
    ::CloseHandle(readEnd);
    return result;
}
#else
ProcessResult runProcess(const std::filesystem::path& executable, const std::vector<std::filesystem::path>& arguments) {
    ProcessResult result;
    int ends[2] = {-1, -1};
    if (::pipe(ends) != 0) {
        return result;
    }
    // Several children are started at the same time: none keeps the pipe of another.
    ::fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    std::vector<std::string> text{executable.string()};
    for (const std::filesystem::path& a : arguments) {
        text.push_back(a.native());
    }
    std::vector<char*> argv;
    for (std::string& t : text) {
        argv.push_back(t.data());
    }
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(&actions, ends[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(&actions, ends[1], STDERR_FILENO);
    pid_t child = -1;
    result.started = ::posix_spawn(&child, text[0].c_str(), &actions, nullptr, argv.data(), environ) == 0;
    ::posix_spawn_file_actions_destroy(&actions);
    ::close(ends[1]);
    if (result.started) {
        char buffer[4096];
        for (;;) {
            const ssize_t read = ::read(ends[0], buffer, sizeof(buffer));
            if (read > 0) {
                result.output.append(buffer, static_cast<std::size_t>(read));
            } else if (read == 0 || errno != EINTR) {
                break;
            }
        }
        int state = 0;
        pid_t done = -1;
        do {
            done = ::waitpid(child, &state, 0);
        } while (done < 0 && errno == EINTR);
        result.exitCode = done == child && WIFEXITED(state) ? WEXITSTATUS(state) : -1;
    }
    ::close(ends[0]);
    return result;
}
#endif

} // namespace cynebyr
