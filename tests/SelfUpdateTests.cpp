// Self-update: release data, checksums, install kinds, and whole updates of a fake installation
// (check, download, unpack, the script that replaces the files and starts the program again).
#include "Test.h"

#include "Engine/Core/Platform.h"
#include "Engine/Core/SelfUpdate.h"
#include "Engine/Core/Sha256.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

// The rest of the test makes no sense without it.
#define REQUIRE(expr)                 \
    do {                              \
        const bool required = (expr); \
        CHECK(required&& #expr);      \
        if (!required)                \
            return;                   \
    } while (false)

using namespace Engine;
namespace fs = std::filesystem;

namespace {
using State = SelfUpdater::State;

constexpr const char* kPrefix = "https://github.com/spoerkfabian-oss/Ungine/releases/download/";

fs::path Fresh(const char* name)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

void Write(const fs::path& file, const std::string& text)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string ReadAll(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool WaitFor(const std::function<bool()>& done, int seconds = 40)
{
    for (int i = 0; i < seconds * 50; ++i) {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

std::string ReleaseJson(int build, const std::string& assetName, const std::string& digest, const std::string& url)
{
    return "{\"tag_name\":\"build-" + std::to_string(build) + "\",\"name\":\"Ungine build " + std::to_string(build) +
           "\",\"body\":\"Better shadows\\n\\n## Downloads\\n| x |\",\"assets\":[{\"name\":\"" + assetName + "\",\"size\":5,\"digest\":\"sha256:" + digest +
           "\",\"browser_download_url\":\"" + url + "\"}]}";
}

#ifdef _WIN32
constexpr const char* kEditor = "UngineEditor.exe";
#else
constexpr const char* kEditor = "UngineEditor";
#endif

// A folder that looks like an installation; the "program" is a stand-in.
void MakeInstallation(const fs::path& root, const std::string& program, const std::string& shader)
{
    Write(root / "bin" / kEditor, program);
    Write(root / "bin/shaders/mesh.vert.spv", shader);
    Write(root / "bin/templates/Basic/a.txt", "a");
#ifndef _WIN32
    fs::permissions(root / "bin" / kEditor, fs::perms::owner_all);
#endif
}

struct FakeGitHub {
    fs::path    package{};
    std::string json{};
    int         requests = 0;

    [[nodiscard]] UpdateFetch Fetch()
    {
        return [this](const std::string& url, const fs::path& file, const std::function<bool()>&, std::string& error) {
            ++requests;
            if (url == "api") {
                Write(file, json);
                return true;
            }
            std::error_code ec;
            fs::copy_file(package, file, fs::copy_options::overwrite_existing, ec);
            if (ec)
                error = ec.message();
            return !ec;
        };
    }
};

bool Settle(SelfUpdater& updater)
{
    return WaitFor([&] {
        updater.Poll();
        return updater.GetState() != State::Checking && updater.GetState() != State::Downloading;
    });
}
} // namespace

TEST_CASE(SelfUpdate_Sha256)
{
    const auto hash = [](const std::string& text) { return Sha256Hex(std::as_bytes(std::span(text.data(), text.size()))); };
    CHECK(hash("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hash("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hash("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(hash(std::string(1'000'000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    // Any split of the input gives the same digest (block borders at 55, 56, 63, 64 bytes).
    for (const std::size_t size : {55u, 56u, 63u, 64u, 65u, 119u, 200u}) {
        const std::string text(size, 'x');
        Sha256            parts;
        for (const char& c : text)
            parts.Update(std::as_bytes(std::span(&c, 1)));
        const auto digest = parts.Finish();
        Sha256     whole;
        whole.Update(std::as_bytes(std::span(text.data(), text.size())));
        CHECK(digest == whole.Finish());
    }
}

TEST_CASE(SelfUpdate_ParsesReleases)
{
    const std::string digest(64, 'A');
    const std::string url = std::string(kPrefix) + "build-7/Ungine-0.44.0-build.7-windows-x64.exe";
    const auto        ok  = ParseUpdateRelease(ReleaseJson(7, "Ungine-0.44.0-build.7-windows-x64.exe", digest, url), kPrefix);
    REQUIRE(ok.has_value());
    CHECK(ok->build == 7);
    CHECK(ok->title == "Ungine build 7");
    CHECK(ok->notes == "Better shadows");
    REQUIRE(ok->assets.size() == 1);
    CHECK(ok->assets[0].sha256 == std::string(64, 'a'));
    CHECK(ok->FindBySuffix("-windows-x64.exe") != nullptr);
    CHECK(ok->FindBySuffix("-windows-x64.zip") == nullptr);
    CHECK(ok->FindBySuffix("") == nullptr);
    // Another host, no checksum, a name with a path: not offered.
    CHECK(ParseUpdateRelease(ReleaseJson(7, "a.exe", digest, "https://example.com/a.exe"), kPrefix)->assets.empty());
    CHECK(ParseUpdateRelease(ReleaseJson(7, "a.exe", "abc", url), kPrefix)->assets.empty());
    CHECK(ParseUpdateRelease(ReleaseJson(7, "../a.exe", digest, url), kPrefix)->assets.empty());
    // Not an automatic build, or not a release at all.
    for (const char* json : {"", "[]", "{}", "{\"tag_name\":5}", "{\"tag_name\":\"v1.0.0\"}", "{\"tag_name\":\"build-\"}", "{\"tag_name\":\"build-7x\"}",
                             "{\"tag_name\":\"build-0\"}", "{\"tag_name\":\"build-99999999999999999999999\"}"})
        CHECK(!ParseUpdateRelease(json, kPrefix));
    CHECK(ParseUpdateRelease("{\"tag_name\":\"build-3\",\"assets\":[1,{\"name\":2}]}", kPrefix)->assets.empty());
}

TEST_CASE(SelfUpdate_ScriptsQuotePaths)
{
    UpdateScript s{.kind         = InstallKind::Setup,
                   .package      = PathFromUtf8("C:/Us'ers/O\xE2\x80\x99Neil/setup.exe"),
                   .root         = PathFromUtf8("C:/Program Files/Ungine"),
                   .executable   = PathFromUtf8("C:/Program Files/Ungine/bin/UngineEditor.exe"),
                   .arguments    = {"C:/My Games/$x/it's.ungineproj"},
                   .failedMarker = "failed.txt",
                   .processId    = 42};
    const std::string setup = MakeUpdateScript(s);
    CHECK(setup.starts_with("\xEF\xBB\xBF")); // else PowerShell 5 misreads non-ASCII paths
    CHECK(setup.find("'C:/Us''ers/O\xE2\x80\x99\xE2\x80\x99Neil/setup.exe'") != std::string::npos);
    CHECK(setup.find("Wait-Process -Id 42 ") != std::string::npos);
    CHECK(setup.find("-ArgumentList '\"C:/My Games/$x/it''s.ungineproj\"'") != std::string::npos);
    s.kind                 = InstallKind::LinuxArchive;
    s.root                 = "/home/o'neil/Ungine";
    const std::string linux = MakeUpdateScript(s);
    CHECK(linux.starts_with("#!/bin/sh\n"));
    CHECK(linux.find("'/home/o'\\''neil/Ungine/'") != std::string::npos);
}

TEST_CASE(SelfUpdate_OnlyManagedCopiesGoOnline)
{
    const fs::path dir = Fresh("update_unmanaged");
    MakeInstallation(dir / "app", "old", "old");
    FakeGitHub              github;
    const SelfUpdater::Desc byHand{.build = 0, .root = dir / "app", .workDirectory = dir / "work", .api = "api", .fetch = github.Fetch()};
    SelfUpdater             updater(byHand);
    updater.Check(false);
    CHECK(updater.GetState() == State::Idle);
    updater.Check(true);
    CHECK(updater.GetState() == State::Unsupported && updater.Visible());
    CHECK(github.requests == 0);
    CHECK(DetectInstall(dir) == InstallKind::Unmanaged);

    // The switch for the check at the start is remembered.
    CHECK(updater.CheckAtStart());
    updater.SetCheckAtStart(false);
    CHECK(!SelfUpdater(byHand).CheckAtStart());

    // An update that failed is reported once.
    Write(dir / "work/failed.txt", "The disk is full\n");
    updater.Dismiss();
    updater.Check(false);
    CHECK(updater.GetState() == State::Failed && updater.Visible());
    CHECK(updater.Message().find("The disk is full") != std::string::npos);
    CHECK(!fs::exists(dir / "work/failed.txt"));
}

#ifndef _WIN32
// A stopped program takes along what it started (xvfb-run: the display and the game), and a hidden one does
// not hold our output (an editor started by the MCP server outlives it).
TEST_CASE(Platform_StartedProgramsAreStoppedAndDetached)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_tests" / "started_programs";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    CHECK(!RunProcess("/bin/sh", {"-c", "(sleep 1; touch survived) & touch started; wait"}, dir, [&] { return fs::exists(dir / "started"); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(!fs::exists(dir / "survived"));

    REQUIRE(LaunchProcess("/bin/sh", {"-c", "out=$(readlink /proc/$$/fd/1); echo \"$out\" > part; mv part output"}, dir, /*hidden=*/true));
    for (int i = 0; i < 500 && !fs::exists(dir / "output"); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::ifstream in(dir / "output");
    std::string   output;
    std::getline(in, output);
    CHECK(output == "/dev/null");
}
#endif

TEST_CASE(SelfUpdate_RunProcess)
{
#ifdef _WIN32
    const fs::path                 shell = SystemDirectory() / "cmd.exe";
    const std::vector<std::string> exit3 = {"/c", "exit 3"}, wait = {"/c", "ping -n 30 127.0.0.1"};
#else
    const fs::path                 shell = "/bin/sh";
    const std::vector<std::string> exit3 = {"-c", "exit 3"}, wait = {"-c", "exec sleep 30"};
#endif
    CHECK(RunProcess(shell, exit3) == 3);
    CHECK(RunProcess(shell, exit3, {}, [] { return false; }) == 3);
    const auto start = std::chrono::steady_clock::now();
    CHECK(!RunProcess(shell, wait, {}, [&] { return std::chrono::steady_clock::now() - start > std::chrono::milliseconds(200); }));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    CHECK(!RunProcess(fs::temp_directory_path() / "no-such-program", {}));
}

// The archive a user would download, unpacked and copied over the installation by the real script. On
// Windows the ZIP and PowerShell, on Linux the .tar.gz and sh.
TEST_CASE(SelfUpdate_WholeUpdate)
{
    const fs::path dir  = Fresh("update_whole");
    const fs::path root = dir / PathFromUtf8("My \xC3\x9Cngine's"); // space, umlaut, quote
    const fs::path work = dir / PathFromUtf8("J\xC3\xB6rg \xD0\x96"); // characters outside the ANSI code page
    const fs::path done = dir / "restarted.txt";
#ifdef _WIN32
    // A console program that exits at once stands in for the editor.
    const fs::path    tool = SystemDirectory() / "where.exe";
    const std::string program = ReadAll(tool), newProgram = ReadAll(SystemDirectory() / "whoami.exe");
    const std::string suffix  = "-windows-x64.zip";
#else
    const std::string program = "#!/bin/sh\necho old\n", newProgram = "#!/bin/sh\nprintf '%s' \"$1\" > '" + done.string() + "'\n";
    const std::string suffix  = "-linux-x64.tar.gz";
#endif
    MakeInstallation(root, program, "old shader");
    Write(root / "bin/mine.txt", "a file of the user");
    MakeInstallation(dir / "package/Ungine-9", newProgram, "new shader");
    const fs::path package = dir / ("Ungine-9" + suffix);
#ifdef _WIN32
    REQUIRE(RunProcess(SystemDirectory() / "tar.exe", {"-a", "-cf", PathToUtf8(package), "-C", PathToUtf8(dir / "package"), "Ungine-9"}) == 0);
#else
    REQUIRE(RunProcess(FindProgram("tar"), {"-czf", PathToUtf8(package), "-C", PathToUtf8(dir / "package"), "Ungine-9"}) == 0);
#endif
    FakeGitHub github{.package = package};
    const auto json = [&](int build, const std::string& digest) {
        return ReleaseJson(build, "Ungine-9" + suffix, digest, std::string(kPrefix) + "build-9/Ungine-9" + suffix);
    };
    const std::string       digest = Sha256HexOfFile(package).value();
    const SelfUpdater::Desc desc{.build          = 8,
                                 .root           = root,
                                 .executable     = root / "bin" / kEditor,
                                 .workDirectory  = work,
                                 .api            = "api",
                                 .downloadPrefix = kPrefix,
                                 .fetch          = github.Fetch()};
    SelfUpdater updater(desc);
    CHECK(updater.Kind() == (suffix.ends_with(".zip") ? InstallKind::Portable : InstallKind::LinuxArchive));

    // Same build: nothing to do, and only a manual check says so.
    github.json = json(8, digest);
    updater.Check(false);
    REQUIRE(Settle(updater));
    CHECK(updater.GetState() == State::Idle && !updater.Visible());
    updater.Check(true);
    REQUIRE(Settle(updater));
    CHECK(updater.GetState() == State::UpToDate && updater.Visible());

    // A download that does not match its checksum is thrown away.
    github.json = json(9, std::string(64, '0'));
    updater.Check(true);
    REQUIRE(Settle(updater));
    REQUIRE(updater.GetState() == State::Available);
    updater.Download();
    REQUIRE(Settle(updater));
    CHECK(updater.GetState() == State::Failed);
    CHECK(!updater.LaunchInstall({}));

    github.json = json(9, digest);
    updater.Check(false);
    REQUIRE(Settle(updater));
    REQUIRE(updater.GetState() == State::Available && updater.Visible());
    updater.Download();
    REQUIRE(Settle(updater));
    REQUIRE(updater.GetState() == State::Ready);
    CHECK(updater.Progress() == 1.0f);
    CHECK(ReadAll(root / "bin/shaders/mesh.vert.spv") == "old shader");

    // "Later" hides it, the next manual check brings it back; staying in the editor clears the request.
    updater.Dismiss();
    CHECK(updater.GetState() == State::Ready && !updater.Visible());
    updater.Check(true);
    CHECK(updater.GetState() == State::Ready && updater.Visible());
    updater.RequestInstall();
    CHECK(updater.InstallRequested());
    updater.ClearInstallRequest();
    CHECK(!updater.InstallRequested());

    // The script waits for this process, which lives on in the test: run it with the id of one that is gone.
    const UpdateScript script{.kind         = updater.Kind(),
                              .package      = work / "build-9/files",
                              .root         = root,
                              .executable   = root / "bin" / kEditor,
                              .arguments    = {"My Game's \"file\".ungineproj"},
                              .failedMarker = work / "failed.txt",
                              .processId    = 0x3FFFFFFC};
#ifdef _WIN32
    Write(dir / "apply.ps1", MakeUpdateScript(script));
    REQUIRE(RunProcess(SystemDirectory() / "WindowsPowerShell/v1.0/powershell.exe",
                       {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", PathToUtf8(dir / "apply.ps1")}) == 0);
#else
    Write(dir / "apply.sh", MakeUpdateScript(script));
    REQUIRE(RunProcess("/bin/sh", {PathToUtf8(dir / "apply.sh")}) == 0);
    CHECK(ReadAll(done) == "My Game's \"file\".ungineproj"); // started again with the project
#endif
    CHECK(!fs::exists(work / "failed.txt"));
    CHECK(ReadAll(root / "bin/shaders/mesh.vert.spv") == "new shader");
    CHECK(ReadAll(root / "bin" / kEditor) == newProgram);
    CHECK(ReadAll(root / "bin/mine.txt") == "a file of the user");
}

#ifdef _WIN32
// The installer's branch with a batch file as the installer: elevation, /S and /D, exit codes. Only on
// CI: elsewhere Windows would ask for permission in the middle of the tests.
TEST_CASE(SelfUpdate_SetupScript)
{
    if (!std::getenv("CI"))
        return;
    const fs::path dir  = Fresh("update_setup");
    const fs::path root = dir / "Program Files" / "Ungine";
    MakeInstallation(root, ReadAll(SystemDirectory() / "where.exe"), "old");
    const auto run = [&](const std::string& batch) {
        Write(dir / "setup.cmd", batch);
        Write(dir / "apply.ps1", MakeUpdateScript({.kind         = InstallKind::Setup,
                                                   .package      = dir / "setup.cmd",
                                                   .root         = root,
                                                   .executable   = root / "bin" / kEditor,
                                                   .failedMarker = dir / "failed.txt",
                                                   .processId    = 0x3FFFFFFC}));
        return RunProcess(SystemDirectory() / "WindowsPowerShell/v1.0/powershell.exe",
                          {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", PathToUtf8(dir / "apply.ps1")}) == 0;
    };
    REQUIRE(run("@echo off\r\necho %*> \"" + PathToUtf8(dir / "args.txt") + "\"\r\nexit /b 0\r\n"));
    CHECK(!fs::exists(dir / "failed.txt"));
    const std::string args = ReadAll(dir / "args.txt");
    CHECK(args.find("/S /D=") != std::string::npos);
    CHECK(args.find("Program Files\\Ungine") != std::string::npos);
    REQUIRE(run("@exit /b 2\r\n"));
    CHECK(ReadAll(dir / "failed.txt").find("code 2") != std::string::npos);
}
#else
TEST_CASE(SelfUpdate_FailedCopyIsReported)
{
    const fs::path dir = Fresh("update_failed");
    MakeInstallation(dir / "app", "#!/bin/sh\n", "old");
    Write(dir / "apply.sh", MakeUpdateScript({.kind         = InstallKind::LinuxArchive,
                                              .package      = dir / "missing",
                                              .root         = dir / "app",
                                              .executable   = dir / "app/bin" / kEditor,
                                              .failedMarker = dir / "failed.txt",
                                              .processId    = 0x3FFFFFFC}));
    REQUIRE(RunProcess("/bin/sh", {PathToUtf8(dir / "apply.sh")}) == 0);
    CHECK(!ReadAll(dir / "failed.txt").empty());
}

// A copy from the .deb: recognised by its marker whatever its folder's permissions are, and replaced
// through pkexec and apt-get (stand-ins here) after a password.
TEST_CASE(SelfUpdate_DebianPackage)
{
    const fs::path dir  = Fresh("update_deb");
    const fs::path root = dir / "opt/ungine";
    MakeInstallation(root, "#!/bin/sh\necho \"$@\" > '" + PathToUtf8(dir / "started.txt") + "'\n", "old");
    CHECK(DetectInstall(root) == InstallKind::LinuxArchive);
    Write(root / "package", "deb\n");
    CHECK(DetectInstall(root) == InstallKind::LinuxPackage);
    CHECK(PackageSuffix(InstallKind::LinuxPackage) == "-linux-amd64.deb");

    const auto run = [&](const std::string& pkexec) {
        std::error_code ec;
        fs::remove(dir / "failed.txt", ec);
        fs::remove(dir / "started.txt", ec);
        Write(dir / "tools/pkexec", "#!/bin/sh\n" + pkexec);
        fs::permissions(dir / "tools/pkexec", fs::perms::owner_all);
        Write(dir / "apply.sh", "PATH='" + PathToUtf8(dir / "tools") + "':$PATH\n" +
                                    MakeUpdateScript({.kind         = InstallKind::LinuxPackage,
                                                      .package      = dir / "it's new.deb",
                                                      .root         = root,
                                                      .executable   = root / "bin" / kEditor,
                                                      .arguments    = {"a.ungineproj"},
                                                      .failedMarker = dir / "failed.txt",
                                                      .processId    = 0x3FFFFFFC}));
        return RunProcess("/bin/sh", {PathToUtf8(dir / "apply.sh")}) == 0 && ReadAll(dir / "started.txt") == "a.ungineproj\n";
    };
    REQUIRE(run("for last; do :; done\necho \"$1 $last\" > '" + PathToUtf8(dir / "args.txt") + "'\n"));
    CHECK(ReadAll(dir / "args.txt") == "apt-get " + PathToUtf8(dir / "it's new.deb") + "\n");
    CHECK(!fs::exists(dir / "failed.txt"));
    REQUIRE(run("echo Request dismissed\nexit 126\n")); // starts again either way
    CHECK(ReadAll(dir / "failed.txt").find("no password") != std::string::npos);
    REQUIRE(run("echo Reading lists\necho 'E: broken packages'\nexit 100\n"));
    CHECK(ReadAll(dir / "failed.txt") == "E: broken packages\n");
    REQUIRE(run("exit 1\n")); // says nothing
    CHECK(!ReadAll(dir / "failed.txt").empty());
}
#endif
