#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Engine {

// Operating system helpers (Windows / Linux).

// The running executable and its directory (installed builds find shaders / templates next to it).
[[nodiscard]] std::filesystem::path ExecutablePath();
[[nodiscard]] std::filesystem::path ExecutableDirectory();

// The user's home directory (Windows: %USERPROFILE%), empty if unknown.
[[nodiscard]] std::filesystem::path HomeDirectory();

// Per-user settings directory, created on demand: %APPDATA%/Ungine on Windows,
// $XDG_CONFIG_HOME/ungine (~/.config/ungine) elsewhere.
[[nodiscard]] std::filesystem::path UserConfigDirectory();

// Language of the user's desktop, two letters ("de"); "en" if unknown.
[[nodiscard]] std::string UserLanguage();

// Starts a program without waiting for it (arguments passed as they are, no shell).
// workingDirectory empty: inherited. hidden: no console window (Windows) / no input, output discarded
// and a session of its own (elsewhere): nothing of it reaches our terminal. Returns false if it
// could not be started.
bool LaunchProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                   const std::filesystem::path& workingDirectory = {}, bool hidden = false);

// Runs a console program without a window, its output discarded, and waits for it. nullopt when it
// could not be started, crashed, or was stopped because `cancelled` answered true (asked while waiting;
// on Linux with the programs it started itself).
[[nodiscard]] std::optional<int> RunProcess(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                                            const std::filesystem::path& workingDirectory = {},
                                            const std::function<bool()>& cancelled = {});

struct ProcessUsage {
    double        cpuSeconds = 0.0; // of all threads since the start
    std::uint64_t memory     = 0;   // bytes of RAM in use
};
[[nodiscard]] ProcessUsage QueryProcessUsage(); // of this program

[[nodiscard]] std::uint64_t CurrentProcessId();
[[nodiscard]] bool          ProcessRunning(std::uint64_t id);

// A program of the PATH, empty if there is none (Windows: `name`.exe; the system's own tools: SystemDirectory).
[[nodiscard]] std::filesystem::path FindProgram(const std::string& name);
#ifdef _WIN32
[[nodiscard]] std::filesystem::path SystemDirectory(); // C:/Windows/System32
#endif

// Tells the user why the program cannot go on: a message box (Linux: zenity or kdialog when there
// is one) that waits for OK. Also goes to the log.
void ShowErrorMessage(const std::string& title, const std::string& text);

// Shows a directory in the system file browser (Explorer / xdg-open).
bool OpenInFileBrowser(const std::filesystem::path& directory);

// A sibling executable of the running one ("UnginePlayer" -> UnginePlayer.exe on Windows).
[[nodiscard]] std::filesystem::path SiblingExecutable(const std::string& name);

// Directory with the compiled shaders: <exe dir>/shaders when installed / packaged, else the
// build tree (ENGINE_SHADER_DIR).
[[nodiscard]] const std::filesystem::path& ShaderDirectory();

// Project templates: <exe dir>/templates when installed, else the source tree.
[[nodiscard]] std::filesystem::path TemplateDirectory();

// Program arguments as UTF-8 (Windows: from the wide command line, so non-ASCII paths of a
// double-clicked file survive; elsewhere argv as it is). Element 0 is the program.
[[nodiscard]] std::vector<std::string> CommandLineUtf8(int argc, char** argv);

// UTF-8 <-> path (std::filesystem::path::string() is the ANSI code page on Windows).
[[nodiscard]] std::string           PathToUtf8(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path PathFromUtf8(const std::string& utf8);

} // namespace Engine
