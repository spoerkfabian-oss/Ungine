#include "Engine/Core/Platform.h"
#include "Engine/Core/Log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <psapi.h> // after windows.h
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace Engine {

namespace fs = std::filesystem;

bool Log::OpenFile(const char* utf8Path)
{
    CloseFile();
#ifdef _WIN32
    g_File = _wfopen(PathFromUtf8(utf8Path).c_str(), L"w");
#else
    g_File = std::fopen(utf8Path, "w");
#endif
    return g_File != nullptr;
}

void Log::CloseFile()
{
    if (g_File)
        std::fclose(std::exchange(g_File, nullptr));
}

std::string PathToUtf8(const fs::path& path)
{
    const std::u8string s = path.u8string();
    return {s.begin(), s.end()};
}

fs::path PathFromUtf8(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

std::vector<std::string> CommandLineUtf8(int argc, char** argv)
{
    std::vector<std::string> args;
#ifdef _WIN32
    int       count = 0;
    wchar_t** wide  = CommandLineToArgvW(GetCommandLineW(), &count);
    if (wide) {
        for (int i = 0; i < count; ++i)
            args.push_back(PathToUtf8(fs::path(wide[i])));
        LocalFree(wide);
        return args;
    }
#endif
    for (int i = 0; i < argc; ++i)
        args.emplace_back(argv[i]);
    return args;
}

fs::path ExecutablePath()
{
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0)
            return {};
        if (n < buffer.size()) {
            buffer.resize(n);
            return fs::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
#else
    std::error_code ec;
    const fs::path  exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : exe;
#endif
}

fs::path ExecutableDirectory() { return ExecutablePath().parent_path(); }

fs::path HomeDirectory()
{
#ifdef _WIN32
    const wchar_t* home = _wgetenv(L"USERPROFILE"); // wide: non-ASCII user names
#else
    const char* home = std::getenv("HOME");
#endif
    return home && *home ? fs::path(home) : fs::path();
}

fs::path UserConfigDirectory()
{
    fs::path dir;
#ifdef _WIN32
    if (const wchar_t* appData = _wgetenv(L"APPDATA"); appData && *appData)
        dir = fs::path(appData) / "Ungine";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        dir = fs::path(xdg) / "ungine";
    else if (const char* home = std::getenv("HOME"); home && *home)
        dir = fs::path(home) / ".config" / "ungine";
#endif
    if (dir.empty())
        dir = fs::temp_directory_path() / "ungine";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

namespace {
#ifdef _WIN32
// Command line with quoted arguments (backslashes before quotes doubled, per the MSVC CRT rules).
bool CreateChild(const fs::path& executable, const std::vector<std::string>& arguments, const fs::path& workingDirectory, bool hidden,
                 PROCESS_INFORMATION& process)
{
    const auto quote = [](const std::wstring& arg) {
        std::wstring out     = L"\"";
        std::size_t  slashes = 0;
        for (wchar_t c : arg) {
            if (c == L'\\') {
                ++slashes;
                continue;
            }
            out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            out += c;
        }
        out.append(slashes * 2, L'\\');
        return out + L"\"";
    };
    std::wstring commandLine = quote(executable.wstring());
    for (const std::string& arg : arguments)
        // Only where needed: cmd.exe does not take a quoted "/c" for a switch.
        if (const std::wstring wide = PathFromUtf8(arg).wstring(); wide.empty() || wide.find_first_of(L" \t\n\v\"") != std::wstring::npos)
            commandLine += L" " + quote(wide);
        else
            commandLine += L" " + wide;
    STARTUPINFOW startup{};
    startup.cb             = sizeof(startup);
    const std::wstring dir = workingDirectory.wstring();
    if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE, hidden ? CREATE_NO_WINDOW : 0, nullptr,
                        dir.empty() ? nullptr : dir.c_str(), &startup, &process)) {
        ENGINE_ERROR("Cannot start '{}' (error {})", PathToUtf8(executable), GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    return true;
}
#else
// 0 when it could not be started. quiet: no input, output discarded, and a process group of its own (its id is the
// returned one), so that programs it starts can be stopped with it. detached: a session of its own as well.
pid_t SpawnChild(const fs::path& executable, const std::vector<std::string>& arguments, const fs::path& workingDirectory, bool quiet,
                 [[maybe_unused]] bool detached = false)
{
    std::vector<std::string> args{executable.string()};
    args.insert(args.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
    if (!workingDirectory.empty())
        posix_spawn_file_actions_addchdir_np(&actions, workingDirectory.c_str());
#endif
    if (quiet) {
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    bool ownSession = false;
#ifdef POSIX_SPAWN_SETSID
    if (detached) { // stays when the terminal or the program that started us goes away
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID);
        ownSession = true;
    }
#endif
    if (quiet && !ownSession) {
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attributes, 0);
    }
    pid_t     pid    = 0;
    const int result = posix_spawn(&pid, executable.c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0) {
        ENGINE_ERROR("Cannot start '{}' (error {})", executable.string(), result);
        return 0;
    }
    return pid;
}
#endif
} // namespace

bool LaunchProcess(const fs::path& executable, const std::vector<std::string>& arguments, const fs::path& workingDirectory, bool hidden)
{
#ifdef _WIN32
    PROCESS_INFORMATION process{};
    if (!CreateChild(executable, arguments, workingDirectory, hidden, process))
        return false;
    CloseHandle(process.hProcess);
    return true;
#else
    // Children that exited since the last launch are reaped (only ours, no zombies pile up).
    static std::vector<pid_t> children;
    std::erase_if(children, [](pid_t child) { return waitpid(child, nullptr, WNOHANG) != 0; });
    const pid_t pid = SpawnChild(executable, arguments, workingDirectory, hidden, hidden);
    if (pid == 0)
        return false;
    children.push_back(pid);
    return true; // not waited for: it may outlive us (reaped by init if we exit first)
#endif
}

std::optional<int> RunProcess(const fs::path& executable, const std::vector<std::string>& arguments, const fs::path& workingDirectory,
                              const std::function<bool()>& cancelled)
{
#ifdef _WIN32
    PROCESS_INFORMATION process{};
    if (!CreateChild(executable, arguments, workingDirectory, true, process))
        return std::nullopt;
    std::optional<int> code;
    for (;;) {
        const DWORD wait = WaitForSingleObject(process.hProcess, cancelled ? 50 : INFINITE);
        if (wait == WAIT_TIMEOUT) {
            if (!cancelled())
                continue;
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000); // its files are closed then
            break;
        }
        if (DWORD exitCode = 0; wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &exitCode))
            code = static_cast<int>(exitCode);
        break;
    }
    CloseHandle(process.hProcess);
    return code;
#else
    const pid_t pid = SpawnChild(executable, arguments, workingDirectory, true);
    if (pid == 0)
        return std::nullopt;
    int status = 0;
    for (;;) {
        const pid_t done = waitpid(pid, &status, cancelled ? WNOHANG : 0);
        if (done == pid)
            break;
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return std::nullopt;
        }
        if (cancelled()) {
            kill(-pid, SIGKILL); // with everything it started (xvfb-run: the display and the game)
            waitpid(pid, nullptr, 0);
            return std::nullopt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return WIFEXITED(status) ? std::optional<int>(WEXITSTATUS(status)) : std::nullopt;
#endif
}

ProcessUsage QueryProcessUsage()
{
    ProcessUsage usage;
#ifdef _WIN32
    FILETIME created{}, ended{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user)) {
        const auto seconds = [](const FILETIME& t) {
            return static_cast<double>((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 1e-7;
        };
        usage.cpuSeconds = seconds(kernel) + seconds(user);
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)))
        usage.memory = memory.WorkingSetSize;
#else
    rusage times{};
    if (getrusage(RUSAGE_SELF, &times) == 0) {
        const auto seconds = [](const timeval& t) { return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) * 1e-6; };
        usage.cpuSeconds   = seconds(times.ru_utime) + seconds(times.ru_stime);
    }
    std::ifstream statm("/proc/self/statm");
    if (std::uint64_t total = 0, resident = 0; statm >> total >> resident)
        usage.memory = resident * static_cast<std::uint64_t>(std::max(sysconf(_SC_PAGESIZE), 0L));
#endif
    return usage;
}

std::uint64_t CurrentProcessId()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

bool ProcessRunning(std::uint64_t id)
{
#ifdef _WIN32
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(id));
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return running;
#else
    if (id == 0 || id > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max()))
        return false;
    const pid_t pid = static_cast<pid_t>(id);
    if (waitpid(pid, nullptr, WNOHANG) == pid) // our own child has ended: it would count as running until then
        return false;
    return kill(pid, 0) == 0 || errno == EPERM;
#endif
}

fs::path FindProgram(const std::string& name)
{
#ifdef _WIN32
    const DWORD  size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring list(size, L'\0');
    list.resize(GetEnvironmentVariableW(L"PATH", list.data(), size));
    for (std::size_t begin = 0; begin <= list.size();) {
        const std::size_t end       = std::min(list.find(L';', begin), list.size());
        const fs::path    candidate = fs::path(list.substr(begin, end - begin)) / (name + ".exe");
        std::error_code   ec;
        if (candidate.is_absolute() && fs::is_regular_file(candidate, ec))
            return candidate;
        begin = end + 1;
    }
    return {};
#else
    const char*       path = std::getenv("PATH");
    const std::string list = path && *path ? path : "/usr/bin:/bin";
    for (std::size_t begin = 0; begin <= list.size();) {
        const std::size_t end       = std::min(list.find(':', begin), list.size());
        const fs::path    candidate = fs::path(list.substr(begin, end - begin)) / name;
        std::error_code   ec;
        if (candidate.is_absolute() && fs::is_regular_file(candidate, ec) && access(candidate.c_str(), X_OK) == 0)
            return candidate;
        begin = end + 1;
    }
    return {};
#endif
}

#ifdef _WIN32
fs::path SystemDirectory()
{
    wchar_t    buffer[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(buffer, MAX_PATH);
    return n > 0 && n < MAX_PATH ? fs::path(buffer) : fs::path(L"C:/Windows/System32");
}
#endif

void ShowErrorMessage(const std::string& title, const std::string& text)
{
    ENGINE_ERROR("{}: {}", title, text);
#ifdef _WIN32
    MessageBoxW(nullptr, PathFromUtf8(text).c_str(), PathFromUtf8(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
    if (const char* display = std::getenv("DISPLAY"); !display || !*display)
        return; // the log went to the terminal
    if (const fs::path zenity = FindProgram("zenity"); !zenity.empty())
        (void)RunProcess(zenity, {"--error", "--no-markup", "--title=" + title, "--text=" + text});
    else if (const fs::path kdialog = FindProgram("kdialog"); !kdialog.empty())
        (void)RunProcess(kdialog, {"--title", title, "--error", text});
#endif
}

std::string UserLanguage()
{
#ifdef _WIN32
    wchar_t   name[LOCALE_NAME_MAX_LENGTH]{};
    const int length = LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0);
    std::string language = length > 2 ? std::string{static_cast<char>(name[0]), static_cast<char>(name[1])} : std::string();
#else
    std::string language;
    for (const char* variable : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) // the order of gettext
        if (const char* value = std::getenv(variable); value && *value) {
            language = std::string(value).substr(0, 2);
            break;
        }
#endif
    const bool letters = language.size() == 2 && std::ranges::all_of(language, [](char c) { return c >= 'a' && c <= 'z'; });
    return letters ? language : "en"; // also for "C"
}

bool OpenInFileBrowser(const fs::path& directory)
{
#ifdef _WIN32
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#else
    return LaunchProcess("/usr/bin/xdg-open", {directory.string()});
#endif
}

fs::path SiblingExecutable(const std::string& name)
{
#ifdef _WIN32
    return ExecutableDirectory() / (name + ".exe");
#else
    return ExecutableDirectory() / name;
#endif
}

const fs::path& ShaderDirectory()
{
    static const fs::path directory = [] {
        std::error_code ec;
        if (const char* env = std::getenv("UNGINE_SHADER_DIR"); env && *env)
            return fs::path(env);
        const fs::path installed = ExecutableDirectory() / "shaders";
        if (fs::exists(installed / "mesh.vert.spv", ec))
            return installed;
        return fs::path(ENGINE_SHADER_DIR);
    }();
    static const bool logged = [] {
        ENGINE_INFO("Shaders: {}", PathToUtf8(directory));
        return true;
    }();
    (void)logged;
    return directory;
}

fs::path TemplateDirectory()
{
    std::error_code ec;
    const fs::path  installed = ExecutableDirectory() / "templates";
    if (fs::is_directory(installed, ec))
        return installed;
    return fs::path(ENGINE_TEMPLATE_DIR);
}

} // namespace Engine
