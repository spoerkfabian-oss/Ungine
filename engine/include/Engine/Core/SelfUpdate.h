#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Engine {

// Self-update of an installed Ungine from the project's GitHub releases. Every push to main publishes
// a release "build-<number>" (.github/workflows/release.yml); the number is compiled in. The updater
// asks GitHub for the newest build, downloads the package that fits this installation, checks its
// SHA-256 and lets a small script replace the files once the program has exited, then starts it again.
// Copies built by hand (build number 0) never touch the network.

// Version of this copy, e.g. "0.44.0-build.120"; the build number is 0 outside the release workflow.
[[nodiscard]] std::string_view EngineVersion();
[[nodiscard]] std::uint64_t    EngineBuildNumber();

struct UpdateAsset {
    std::string   name;
    std::string   url;
    std::string   sha256; // lowercase hex
    std::uint64_t size = 0;
};

struct UpdateRelease {
    std::uint64_t            build = 0;
    std::string              title;
    std::string              notes; // what changed (the text above "## Downloads")
    std::vector<UpdateAsset> assets;

    [[nodiscard]] const UpdateAsset* FindBySuffix(std::string_view suffix) const;
};

// A GitHub release (the REST API's JSON). Assets without a SHA-256 digest or whose download address
// does not start with `downloadPrefix` are left out. nullopt: not a "build-<number>" release.
[[nodiscard]] std::optional<UpdateRelease> ParseUpdateRelease(std::string_view json, std::string_view downloadPrefix);

// How this copy was installed: that decides which package replaces it.
enum class InstallKind : std::uint8_t {
    Unmanaged,    // built from source, or a folder this user cannot write
    Setup,        // Windows installer
    Portable,     // Windows ZIP
    LinuxArchive, // Linux .tar.gz
    LinuxPackage, // Linux .deb (resources/linux/make-deb.sh), replaced by the package manager
};
// `root` is the folder that holds bin/.
[[nodiscard]] InstallKind      DetectInstall(const std::filesystem::path& root);
[[nodiscard]] std::string_view PackageSuffix(InstallKind kind); // "-windows-x64.exe", ... ; empty for Unmanaged

// What the script does after the program has exited.
struct UpdateScript {
    InstallKind              kind = InstallKind::Unmanaged;
    std::filesystem::path    package{};    // Setup, LinuxPackage: the installer / .deb; else the folder with the unpacked files
    std::filesystem::path    root{};       // the installation
    std::filesystem::path    executable{}; // started afterwards
    std::vector<std::string> arguments{};
    std::filesystem::path    failedMarker{}; // gets a message when the files could not be replaced
    std::uint64_t            processId = 0; // waited for first
};
// PowerShell (Setup, Portable; saved as UTF-8 with BOM) or sh (LinuxArchive, LinuxPackage).
[[nodiscard]] std::string MakeUpdateScript(const UpdateScript& script);

// Downloads `url` into `file`; false with a message in `error`. Runs on the updater's thread and
// returns soon after `cancelled` answers true.
using UpdateFetch = std::function<bool(const std::string& url, const std::filesystem::path& file,
                                       const std::function<bool()>& cancelled, std::string& error)>;
// Through the system's curl (part of Windows 10 1803 and later); https only.
[[nodiscard]] bool FetchWithCurl(const std::string& url, const std::filesystem::path& file,
                                 const std::function<bool()>& cancelled, std::string& error);

class SelfUpdater {
public:
    enum class State : std::uint8_t {
        Idle,
        Checking,
        UpToDate,    // after a manual check
        Available,   // Release() can be downloaded
        Downloading, // Progress()
        Ready,       // RequestInstall, then exit and LaunchInstall
        Failed,      // Message()
        Unsupported, // this copy does not update itself: Message() (after a manual check)
    };

    struct Desc {
        std::uint64_t         build = EngineBuildNumber();
        std::filesystem::path root{};       // empty: the folder above the executable's
        std::filesystem::path executable{}; // started after the update; empty: this program
        std::filesystem::path workDirectory{}; // empty: "update" in the user's settings folder
        std::string           api{};           // empty: the project's releases on GitHub
        std::string           downloadPrefix{};
        UpdateFetch           fetch{};         // empty: FetchWithCurl
    };

    SelfUpdater() : SelfUpdater(Desc{}) {}
    explicit SelfUpdater(Desc desc);
    ~SelfUpdater(); // cancels a running check or download

    SelfUpdater(const SelfUpdater&)            = delete;
    SelfUpdater& operator=(const SelfUpdater&) = delete;

    // All on the main thread. `manual`: the user asked, so every outcome is reported; the check at the
    // start only reports a new version or an update that failed last time.
    void Check(bool manual);
    void Download(); // state Available
    void Cancel();   // stops a check or download
    void Dismiss();  // the user closed the window: back to Idle; a downloaded update stays Ready
    void Poll();     // once per frame: takes the worker's result

    [[nodiscard]] State                GetState() const { return m_State; }
    [[nodiscard]] bool                 Visible() const { return m_Visible; } // something to show the user
    [[nodiscard]] const UpdateRelease& Release() const { return m_Release; }
    [[nodiscard]] const std::string&   Message() const { return m_Message; }
    [[nodiscard]] float                Progress() const; // 0..1 of the download
    [[nodiscard]] InstallKind          Kind() const { return m_Kind; }

    // The user agreed: install when the program exits. ClearInstallRequest: they stayed after all.
    void               RequestInstall() { m_InstallRequested = m_State == State::Ready; }
    void               ClearInstallRequest() { m_InstallRequested = false; }
    [[nodiscard]] bool InstallRequested() const { return m_InstallRequested; }
    // Starts the script; the caller exits right after. `arguments` go to the restarted program.
    bool LaunchInstall(const std::vector<std::string>& arguments);

    // Whether to check at the start (kept in the work folder's settings.json, on by default).
    [[nodiscard]] bool CheckAtStart() const { return m_CheckAtStart; }
    void               SetCheckAtStart(bool check);

private:
    struct Result {
        State                 state = State::Idle;
        UpdateRelease         release{};
        std::string           message{};
        std::filesystem::path package{};
    };
    void                 Start(State state, std::function<Result()> work);
    void                 StopWorker();
    [[nodiscard]] Result CheckNow(bool manual);
    [[nodiscard]] Result DownloadNow(const UpdateRelease& release);
    [[nodiscard]] std::filesystem::path FailedMarker() const { return m_Desc.workDirectory / "failed.txt"; }

    Desc                       m_Desc;
    InstallKind                m_Kind  = InstallKind::Unmanaged;
    State                      m_State = State::Idle;
    UpdateRelease              m_Release;
    std::string                m_Message;
    std::filesystem::path      m_Package; // installer, .deb or unpacked folder
    std::filesystem::path      m_Partial; // the file being downloaded
    bool                       m_Visible          = false;
    bool                       m_InstallRequested = false;
    bool                       m_CheckAtStart     = true;
    std::thread                m_Worker;
    std::atomic<bool>          m_Cancel{false};
    std::mutex                 m_Mutex; // m_Result
    std::optional<Result>      m_Result;
};

} // namespace Engine
