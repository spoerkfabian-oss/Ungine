#include "Engine/Core/SelfUpdate.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Core/Sha256.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <exception>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

// Set by CMake for this file only (a new number does not rebuild anything else).
#ifndef ENGINE_BUILD_NUMBER
#define ENGINE_BUILD_NUMBER 0
#endif
#ifndef ENGINE_VERSION_STRING
#define ENGINE_VERSION_STRING "0.0.0"
#endif
#ifndef ENGINE_UPDATE_REPOSITORY
#define ENGINE_UPDATE_REPOSITORY "spoerkfabian-oss/Ungine"
#endif

namespace Engine {

namespace fs = std::filesystem;

namespace {
#ifdef _WIN32
constexpr const char* kExeSuffix = ".exe";
#else
constexpr const char* kExeSuffix = "";
#endif

bool EndsWith(std::string_view text, std::string_view suffix)
{
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::string_view Trimmed(std::string_view text)
{
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos)
        return {};
    return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

std::string ReadSmallFile(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// PowerShell takes the typographic quotes U+2018..U+201B for ' as well.
std::string PowerShellQuoted(std::string_view text)
{
    std::string out = "'";
    for (std::size_t i = 0; i < text.size();) {
        const bool typographic = text.size() - i >= 3 && text[i] == '\xE2' && text[i + 1] == '\x80' &&
                                 static_cast<unsigned char>(text[i + 2]) >= 0x98 && static_cast<unsigned char>(text[i + 2]) <= 0x9B;
        const std::string_view c = text.substr(i, typographic ? 3 : 1);
        out += c;
        if (typographic || c == "'")
            out += c;
        i += c.size();
    }
    return out + "'";
}
std::string PowerShellPath(const fs::path& path) { return PowerShellQuoted(PathToUtf8(path)); }

std::string ShellQuoted(std::string_view text)
{
    std::string out = "'";
    for (const char c : text)
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}
std::string ShellPath(const fs::path& path) { return ShellQuoted(PathToUtf8(path)); }

// One argument of a Windows command line (CRT rules): Start-Process joins its list without quoting.
std::string WindowsArgument(std::string_view arg)
{
    std::string out     = "\"";
    std::size_t slashes = 0;
    for (const char c : arg) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + "\"";
}

std::string WindowsUpdateScript(const UpdateScript& s)
{
    const std::string root = PowerShellPath(s.root);
    std::string       out  = "\xEF\xBB\xBF"; // BOM: PowerShell 5 reads a file without it as ANSI
    out += "$ErrorActionPreference = 'Stop'\r\n"
           "$root = " + root + "\r\n"
           "$exe = " + PowerShellPath(s.executable) + "\r\n"
           "$package = " + PowerShellPath(s.package) + "\r\n"
           "$problem = ''\r\n"
           "Wait-Process -Id " + std::to_string(s.processId) + " -Timeout 120 -ErrorAction SilentlyContinue\r\n"
           // A second editor or a running game keeps files of the installation open.
           "$prefix = $root.TrimEnd('\\') + '\\'\r\n"
           "function Get-Running { Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and "
           "$_.Path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) } }\r\n"
           "for ($i = 0; $i -lt 60 -and (Get-Running); $i++) { Start-Sleep -Milliseconds 500 }\r\n"
           "try {\r\n"
           "  if (Get-Running) { throw 'Another Ungine window is still open. Close it and update again.' }\r\n";
    if (s.kind == InstallKind::Setup) {
        // NSIS: silent, /D last and unquoted. Declining the elevation throws.
        out += "  $setup = Start-Process -FilePath $package -ArgumentList '/S', ('/D=' + $root.TrimEnd('\\')) -Verb RunAs -Wait -PassThru\r\n"
               "  if ($setup.ExitCode -ne 0) { throw \"The installer stopped with code $($setup.ExitCode).\" }\r\n"
               "  if (-not (Test-Path -LiteralPath $exe)) { throw 'The installer did not finish.' }\r\n";
    } else {
        out += "  & robocopy $package $root /E /R:10 /W:1 /NFL /NDL /NJH /NJS | Out-Null\r\n"
               "  if ($LASTEXITCODE -ge 8) { throw 'Not all files could be replaced (are they in use?).' }\r\n";
    }
    out += "} catch { $problem = $_.Exception.Message }\r\n"
           "$ErrorActionPreference = 'Continue'\r\n"
           "if ($problem) { [IO.File]::WriteAllText(" + PowerShellPath(s.failedMarker) + ", $problem) }\r\n";
    std::string arguments;
    for (const std::string& a : s.arguments)
        arguments += (arguments.empty() ? "" : " ") + WindowsArgument(a);
    const std::string start = "Start-Process -FilePath $exe" + (arguments.empty() ? std::string() : " -ArgumentList " + PowerShellQuoted(arguments));
    out += "if (Test-Path -LiteralPath $exe) { " + start + " }\r\n";
    if (s.kind == InstallKind::Setup) // the old version is gone and the new one is not there: the installer with its windows
        out += "else { Start-Process -FilePath $package }\r\n";
    return out;
}

std::string LinuxUpdateScript(const UpdateScript& s)
{
    std::string out = "#!/bin/sh\n"
                      "trap '' HUP\n" // the terminal the program was started from may close
                      "i=0\n"
                      "while kill -0 " + std::to_string(s.processId) + " 2>/dev/null && [ $i -lt 600 ]; do sleep 0.2; i=$((i+1)); done\n";
    if (s.kind == InstallKind::LinuxPackage) {
        // pkexec shows the desktop's password window (126: closed without one). Waits for a system update
        // that holds the package lock; a build may have a lower version than a named release.
        out += "problem=$(pkexec apt-get -o DPkg::Lock::Timeout=300 install -y --allow-downgrades --no-install-recommends " +
               ShellPath(s.package) + " 2>&1)\n"
               "case $? in\n"
               "  0) problem= ;;\n"
               "  126) problem='The installation was not allowed: no password was entered.' ;;\n"
               "  *) problem=$(printf '%s\\n' \"$problem\" | tail -n 1)\n"
               "     problem=${problem:-The package manager failed.} ;;\n"
               "esac\n"
               "if [ -n \"$problem\" ]; then printf '%s\\n' \"$problem\" > " + ShellPath(s.failedMarker) + "; fi\n";
    } else {
        // --remove-destination: programs that still run keep their old file.
        out += "if ! problem=$(cp -a --remove-destination " + ShellQuoted(PathToUtf8(s.package) + "/.") + " " +
               ShellQuoted(PathToUtf8(s.root) + "/") + " 2>&1); then\n"
               "  printf '%s\\n' \"$problem\" | tail -n 1 > " + ShellPath(s.failedMarker) + "\n"
               "fi\n";
    }
    out += "trap - HUP\n"
           "exec " + ShellPath(s.executable);
    for (const std::string& a : s.arguments)
        out += " " + ShellQuoted(a);
    return out + " >/dev/null 2>&1 </dev/null\n";
}

// Where the system's own curl and tar live.
fs::path SystemTool(const char* name)
{
#ifdef _WIN32
    return SystemDirectory() / (std::string(name) + ".exe");
#else
    return FindProgram(name);
#endif
}

bool IsInstallation(const fs::path& root)
{
    std::error_code ec;
    return fs::is_regular_file(root / "bin" / (std::string("UngineEditor") + kExeSuffix), ec) &&
           fs::is_regular_file(root / "bin" / "shaders" / "mesh.vert.spv", ec) && fs::is_directory(root / "bin" / "templates", ec);
}

bool CanWrite(const fs::path& directory)
{
    const fs::path  probe = directory / ".ungine-update-probe";
    std::error_code ec;
    const bool      ok = static_cast<bool>(std::ofstream(probe));
    fs::remove(probe, ec);
    return ok;
}
} // namespace

std::string_view EngineVersion() { return ENGINE_VERSION_STRING; }
std::uint64_t    EngineBuildNumber() { return ENGINE_BUILD_NUMBER; }

const UpdateAsset* UpdateRelease::FindBySuffix(std::string_view suffix) const
{
    if (suffix.empty())
        return nullptr;
    const auto it = std::ranges::find_if(assets, [&](const UpdateAsset& a) { return EndsWith(a.name, suffix); });
    return it == assets.end() ? nullptr : &*it;
}

std::optional<UpdateRelease> ParseUpdateRelease(std::string_view json, std::string_view downloadPrefix)
{
    const auto text = [](const nlohmann::json& object, const char* key) {
        const auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object())
        return std::nullopt;
    UpdateRelease              release;
    const std::string          tag    = text(j, "tag_name");
    constexpr std::string_view kTag   = "build-";
    const char* const          end    = tag.data() + tag.size();
    if (!tag.starts_with(kTag))
        return std::nullopt;
    const auto [last, status] = std::from_chars(tag.data() + kTag.size(), end, release.build);
    if (status != std::errc() || last != end || release.build == 0)
        return std::nullopt;
    release.title = text(j, "name");
    if (release.title.empty())
        release.title = "Ungine build " + std::to_string(release.build);
    const std::string body = text(j, "body");
    release.notes          = Trimmed(std::string_view(body).substr(0, body.find("## Downloads")));
    if (const auto assets = j.find("assets"); assets != j.end() && assets->is_array())
        for (const nlohmann::json& a : *assets) {
            if (!a.is_object())
                continue;
            UpdateAsset                asset{.name = text(a, "name"), .url = text(a, "browser_download_url"), .sha256 = {}};
            const std::string          digest = text(a, "digest");
            constexpr std::string_view kAlgorithm = "sha256:";
            if (asset.name.empty() || asset.name.find_first_of("/\\:") != std::string::npos || !asset.url.starts_with(downloadPrefix) ||
                !digest.starts_with(kAlgorithm) || digest.size() != kAlgorithm.size() + 64)
                continue;
            asset.sha256 = digest.substr(kAlgorithm.size());
            std::ranges::transform(asset.sha256, asset.sha256.begin(), [](char c) { return c >= 'A' && c <= 'F' ? static_cast<char>(c - 'A' + 'a') : c; });
            if (const auto size = a.find("size"); size != a.end() && size->is_number_unsigned())
                asset.size = size->get<std::uint64_t>();
            release.assets.push_back(std::move(asset));
        }
    return release;
}

InstallKind DetectInstall(const fs::path& root)
{
    if (!IsInstallation(root))
        return InstallKind::Unmanaged;
#ifdef _WIN32
    std::error_code ec;
    if (fs::exists(root / "Uninstall.exe", ec))
        return InstallKind::Setup; // asks for the administrator itself
    return CanWrite(root) ? InstallKind::Portable : InstallKind::Unmanaged;
#else
    if (Trimmed(ReadSmallFile(root / "package")) == "deb")
        return InstallKind::LinuxPackage;
    return CanWrite(root) && CanWrite(root / "bin") ? InstallKind::LinuxArchive : InstallKind::Unmanaged;
#endif
}

std::string_view PackageSuffix(InstallKind kind)
{
    switch (kind) {
    case InstallKind::Setup: return "-windows-x64.exe";
    case InstallKind::Portable: return "-windows-x64.zip";
    case InstallKind::LinuxArchive: return "-linux-x64.tar.gz";
    case InstallKind::LinuxPackage: return "-linux-amd64.deb";
    case InstallKind::Unmanaged: break;
    }
    return {};
}

std::string MakeUpdateScript(const UpdateScript& script)
{
    return script.kind == InstallKind::LinuxArchive || script.kind == InstallKind::LinuxPackage ? LinuxUpdateScript(script) : WindowsUpdateScript(script);
}

bool FetchWithCurl(const std::string& url, const fs::path& file, const std::function<bool()>& cancelled, std::string& error)
{
    const fs::path  curl = SystemTool("curl");
    std::error_code ec;
    if (curl.empty() || !fs::exists(curl, ec)) {
        error = "The program curl was not found on this computer.";
        return false;
    }
    // Relative names: the tools of Windows take their arguments in the ANSI code page, so a user folder
    // with other characters must not appear in them.
    // Gives up on a connection that stalls for 30 s; a slow download may take as long as it needs.
    const std::optional<int> code = RunProcess(
        curl,
        {"--fail", "--silent", "--location", "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "20", "--speed-limit", "1",
         "--speed-time", "30", "--retry", "2", "--user-agent", "Ungine", "--header", "X-GitHub-Api-Version: 2022-11-28", "--output",
         PathToUtf8(file.filename()), "--url", url},
        file.parent_path(), cancelled);
    if (!code) {
        error = cancelled && cancelled() ? "Cancelled." : "The program curl could not be started.";
        return false;
    }
    switch (*code) {
    case 0: return true;
    case 5:
    case 6:
    case 7: error = "No connection to GitHub. Check the internet connection."; break;
    case 22: error = "GitHub refused the request (nothing published yet, or too many requests; try again later)."; break;
    case 23: error = "The download could not be saved (is the disk full?)."; break;
    case 28: error = "The connection to GitHub timed out."; break;
    default: error = "The download failed (curl error " + std::to_string(*code) + ")."; break;
    }
    return false;
}

SelfUpdater::SelfUpdater(Desc desc) : m_Desc(std::move(desc))
{
    if (m_Desc.executable.empty())
        m_Desc.executable = ExecutablePath();
    if (m_Desc.root.empty())
        m_Desc.root = m_Desc.executable.parent_path().parent_path();
    if (m_Desc.workDirectory.empty())
        m_Desc.workDirectory = UserConfigDirectory() / "update";
    if (m_Desc.api.empty())
        m_Desc.api = "https://api.github.com/repos/" ENGINE_UPDATE_REPOSITORY "/releases/latest";
    if (m_Desc.downloadPrefix.empty())
        m_Desc.downloadPrefix = "https://github.com/" ENGINE_UPDATE_REPOSITORY "/releases/download/";
    if (!m_Desc.fetch)
        m_Desc.fetch = FetchWithCurl;
    m_Kind = m_Desc.build > 0 ? DetectInstall(m_Desc.root) : InstallKind::Unmanaged;

    const nlohmann::json settings = nlohmann::json::parse(ReadSmallFile(m_Desc.workDirectory / "settings.json"), nullptr, false);
    if (settings.is_object())
        if (const auto it = settings.find("checkAtStart"); it != settings.end() && it->is_boolean())
            m_CheckAtStart = it->get<bool>();
}

SelfUpdater::~SelfUpdater() { StopWorker(); }

void SelfUpdater::StopWorker()
{
    m_Cancel = true;
    if (m_Worker.joinable())
        m_Worker.join();
    m_Cancel = false;
    m_Result.reset();
}

void SelfUpdater::Start(State state, std::function<Result()> work)
{
    StopWorker();
    m_State = state;
    m_Message.clear();
    m_Worker = std::thread([this, work = std::move(work)] {
        NameProfiledThread("Updates");
        Result result;
        try {
            result = work();
        } catch (const std::exception& e) {
            result = {.state = State::Failed, .message = e.what()};
        }
        const std::scoped_lock lock(m_Mutex);
        m_Result = std::move(result);
    });
}

void SelfUpdater::Check(bool manual)
{
    m_Visible = m_Visible || manual;
    if (m_State == State::Checking || m_State == State::Downloading || m_State == State::Ready)
        return;
    std::error_code ec;
    if (fs::exists(FailedMarker(), ec)) {
        const std::string reason(Trimmed(ReadSmallFile(FailedMarker())));
        fs::remove(FailedMarker(), ec);
        if (!manual) {
            m_Visible = true;
            m_State   = State::Failed;
            m_Message = "The last update was not installed." + (reason.empty() ? std::string() : "\n" + reason);
            return;
        }
    }
    if (m_Kind == InstallKind::Unmanaged) {
        if (manual) {
            m_State   = State::Unsupported;
            m_Message = m_Desc.build == 0 ? "This copy was built from source, so it does not update itself."
                                          : "This copy cannot update itself: its folder is not writable. Unpack Ungine into a folder of your own.";
        }
        return;
    }
    if (!manual) { // what earlier updates left behind; a day old, another editor may be downloading
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24);
        for (fs::directory_iterator it(m_Desc.workDirectory, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code ignored;
            if (it->is_directory(ignored) && PathToUtf8(it->path().filename()).starts_with("build-") && it->last_write_time(ignored) < old)
                fs::remove_all(it->path(), ignored);
        }
    }
    Start(State::Checking, [this, manual] { return CheckNow(manual); });
}

SelfUpdater::Result SelfUpdater::CheckNow(bool manual)
{
    PROFILE_ZONE("Check for updates");
    const auto failed = [&](std::string message) {
        if (!manual)
            ENGINE_INFO("Update check: {}", message);
        return Result{.state = manual ? State::Failed : State::Idle, .message = std::move(message)};
    };
    std::error_code ec;
    fs::create_directories(m_Desc.workDirectory, ec);
#ifndef _WIN32
    fs::permissions(m_Desc.workDirectory, fs::perms::owner_all, ec); // the script and the package: only for this user
#endif
    const fs::path file = m_Desc.workDirectory / "latest.json";
    std::string    error;
    if (!m_Desc.fetch(m_Desc.api, file, [this] { return m_Cancel.load(); }, error))
        return failed("Could not check for updates.\n" + error);
    std::optional<UpdateRelease> release = ParseUpdateRelease(ReadSmallFile(file), m_Desc.downloadPrefix);
    fs::remove(file, ec);
    if (!release)
        return failed("The newest release on GitHub is not an automatic build.");
    if (release->build <= m_Desc.build)
        return {.state = manual ? State::UpToDate : State::Idle};
    if (!release->FindBySuffix(PackageSuffix(m_Kind)))
        return failed("Build " + std::to_string(release->build) + " is out, but it has no package for this system.");
    return {.state = State::Available, .release = std::move(*release)};
}

void SelfUpdater::Download()
{
    if (m_State != State::Available)
        return;
    const UpdateAsset* asset = m_Release.FindBySuffix(PackageSuffix(m_Kind));
    if (!asset)
        return;
    m_Partial = m_Desc.workDirectory / ("build-" + std::to_string(m_Release.build)) / PathFromUtf8(asset->name + ".part");
    Start(State::Downloading, [this, release = m_Release] { return DownloadNow(release); });
}

SelfUpdater::Result SelfUpdater::DownloadNow(const UpdateRelease& release)
{
    PROFILE_ZONE("Download update");
    const auto failed = [](std::string message) { return Result{.state = State::Failed, .message = "The update failed.\n" + std::move(message)}; };
    const UpdateAsset& asset     = *release.FindBySuffix(PackageSuffix(m_Kind));
    const fs::path     directory = m_Desc.workDirectory / ("build-" + std::to_string(release.build));
    const fs::path     partial   = directory / PathFromUtf8(asset.name + ".part");
    const auto         cancelled = [this] { return m_Cancel.load(); };
    std::error_code    ec;
    fs::remove_all(directory, ec);
    fs::create_directories(directory, ec);
    if (ec)
        return failed("Cannot create " + PathToUtf8(directory) + ": " + ec.message());
    std::string error;
    if (!m_Desc.fetch(asset.url, partial, cancelled, error))
        return failed(std::move(error));
    if (Sha256HexOfFile(partial) != asset.sha256) {
        fs::remove(partial, ec);
        return failed("The download is damaged (its checksum does not match). Please try again.");
    }
    const fs::path package = directory / PathFromUtf8(asset.name);
    fs::rename(partial, package, ec);
    if (ec)
        return failed("Cannot save " + PathToUtf8(package) + ": " + ec.message());
    if (m_Kind == InstallKind::Setup || m_Kind == InstallKind::LinuxPackage)
        return {.state = State::Ready, .release = release, .package = package};

    const fs::path files = directory / "files";
    fs::create_directories(files, ec);
    const std::optional<int> code =
        RunProcess(SystemTool("tar"), {"-xf", asset.name, "-C", "files", "--strip-components=1"}, directory, cancelled);
    if (code != 0 || !IsInstallation(files))
        return failed("The package could not be unpacked.");
    fs::remove(package, ec);
    return {.state = State::Ready, .release = release, .package = files};
}

void SelfUpdater::Poll()
{
    std::optional<Result> result;
    {
        const std::scoped_lock lock(m_Mutex);
        result = std::exchange(m_Result, std::nullopt);
    }
    if (!result)
        return;
    m_Worker.join();
    m_State   = result->state;
    m_Visible = m_State != State::Idle;
    m_Message = std::move(result->message);
    if (m_State == State::Available || m_State == State::Ready)
        m_Release = std::move(result->release);
    if (m_State == State::Ready)
        m_Package = std::move(result->package);
}

void SelfUpdater::Cancel()
{
    if (m_State != State::Checking && m_State != State::Downloading)
        return;
    const bool downloading = m_State == State::Downloading;
    StopWorker();
    m_State   = downloading ? State::Available : State::Idle;
    m_Visible = downloading;
}

void SelfUpdater::Dismiss()
{
    m_Visible = false;
    if (m_State == State::UpToDate || m_State == State::Available || m_State == State::Failed || m_State == State::Unsupported)
        m_State = State::Idle;
}

float SelfUpdater::Progress() const
{
    if (m_State == State::Ready)
        return 1.0f;
    const UpdateAsset* asset = m_Release.FindBySuffix(PackageSuffix(m_Kind));
    if (m_State != State::Downloading || !asset || asset->size == 0)
        return 0.0f;
    std::error_code     ec;
    const std::uint64_t size = fs::file_size(m_Partial, ec);
    if (ec) // renamed: unpacking
        return fs::exists(m_Partial.parent_path() / "files", ec) ? 1.0f : 0.0f;
    return std::min(1.0f, static_cast<float>(static_cast<double>(size) / static_cast<double>(asset->size)));
}

bool SelfUpdater::LaunchInstall(const std::vector<std::string>& arguments)
{
    m_InstallRequested = false;
    if (m_State != State::Ready)
        return false;
    const std::string script = MakeUpdateScript({.kind         = m_Kind,
                                                 .package      = m_Package,
                                                 .root         = m_Desc.root,
                                                 .executable   = m_Desc.executable,
                                                 .arguments    = arguments,
                                                 .failedMarker = FailedMarker(),
                                                 .processId    = CurrentProcessId()});
#ifdef _WIN32
    const fs::path file = m_Desc.workDirectory / "apply-update.ps1";
#else
    const fs::path file = m_Desc.workDirectory / "apply-update.sh";
#endif
    std::string    error;
    if (!WriteFileAtomic(file, script, &error)) {
        ENGINE_ERROR("Cannot write '{}': {}", PathToUtf8(file), error);
        return false;
    }
    ENGINE_INFO("Installing build {} into '{}'", m_Release.build, PathToUtf8(m_Desc.root));
#ifdef _WIN32
    return LaunchProcess(SystemDirectory() / "WindowsPowerShell" / "v1.0" / "powershell.exe",
                         {"-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden", "-File", PathToUtf8(file)}, m_Desc.workDirectory,
                         /*hidden=*/true);
#else
    return LaunchProcess("/bin/sh", {PathToUtf8(file)}, m_Desc.workDirectory);
#endif
}

void SelfUpdater::SetCheckAtStart(bool check)
{
    if (std::exchange(m_CheckAtStart, check) == check)
        return;
    std::error_code ec;
    fs::create_directories(m_Desc.workDirectory, ec);
    (void)WriteFileAtomic(m_Desc.workDirectory / "settings.json", nlohmann::json{{"checkAtStart", check}}.dump(2));
}

} // namespace Engine
