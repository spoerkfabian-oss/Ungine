#include "Test.h"

#include "Engine/Core/Platform.h"
#include "Engine/Assets/Model.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileReloadCache.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Core/Project.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptGraph.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <thread>
#include <iterator>
#include <sstream>
#include <string>

#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#endif
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace Engine;
namespace fs = std::filesystem;

namespace {
fs::path TempDir(const char* name)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

std::string ReadText(const fs::path& file)
{
    std::ifstream      in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

#ifdef __linux__
// While it lives, writes past `bytes` fail with EFBIG (like a full disk or a quota): the stream
// buffer of a small file is only written, and fails, when the stream is closed.
class FileSizeLimit {
public:
    explicit FileSizeLimit(rlim_t bytes)
    {
        getrlimit(RLIMIT_FSIZE, &m_Old);
        m_Handler    = std::signal(SIGXFSZ, SIG_IGN);
        rlimit limit = m_Old;
        limit.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~FileSizeLimit()
    {
        setrlimit(RLIMIT_FSIZE, &m_Old);
        std::signal(SIGXFSZ, m_Handler);
    }
    FileSizeLimit(const FileSizeLimit&)            = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;

private:
    rlimit m_Old{};
    void (*m_Handler)(int) = SIG_DFL;
};
#endif

#ifndef _WIN32
// XDG_CONFIG_HOME (UserConfigDirectory) pointed somewhere else while it lives.
class ConfigHome {
public:
    explicit ConfigHome(const fs::path& dir)
    {
        if (const char* old = std::getenv("XDG_CONFIG_HOME"))
            m_Old = old;
        setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
    }
    ~ConfigHome()
    {
        if (m_Old)
            setenv("XDG_CONFIG_HOME", m_Old->c_str(), 1);
        else
            unsetenv("XDG_CONFIG_HOME");
    }
    ConfigHome(const ConfigHome&)            = delete;
    ConfigHome& operator=(const ConfigHome&) = delete;

private:
    std::optional<std::string> m_Old;
};
#endif
} // namespace

TEST_CASE(Project_TemplatesCreateLoadSave)
{
    const std::vector<ProjectTemplate> templates = ProjectTemplates();
    CHECK(templates.size() >= 3);
    const auto basic = std::ranges::find_if(templates, [](const ProjectTemplate& t) { return t.id == "Basic"; });
    CHECK(basic != templates.end());
    if (basic == templates.end())
        return;
    CHECK(!basic->startScene.empty() && !basic->description.empty());

    const fs::path location = TempDir("create");
    CHECK(!IsValidProjectName("") && !IsValidProjectName("a/b") && !IsValidProjectName(" x") && IsValidProjectName("My Game_2"));
    std::string error;
    CHECK(!Project::Create(location, "bad/name", *basic, &error) && !error.empty());

    const std::optional<Project> project = Project::Create(location, "My Game", *basic, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    CHECK(project->File() == location / "My Game" / "My Game.ungineproj");
    CHECK(fs::exists(project->StartScene()) && fs::is_directory(project->SavedDirectory()));
    CHECK(fs::exists(project->ContentDirectory() / "Scripts" / "Rotator.ugraph"));
    CHECK(!fs::exists(project->Root() / "template.json"));
    CHECK(project->Relative(project->StartScene()) == "Content/Scenes/Main.scene.json");
    CHECK(!Project::Create(location, "My Game", *basic, &error)); // exists, not empty

    // The template's scene references the script relative to itself; the graph is valid.
    std::ifstream              sceneFile(project->StartScene());
    const nlohmann::json       scene = nlohmann::json::parse(sceneFile);
    bool                       scripted = false;
    for (const auto& e : scene.at("entities"))
        if (e.contains("script")) {
            const fs::path graph = (project->StartScene().parent_path() / e["script"]["graph"].get<std::string>()).lexically_normal();
            CHECK(fs::exists(graph));
            const auto diagnostics = ValidateScriptGraph(LoadScriptGraph(graph));
            CHECK(std::ranges::none_of(diagnostics, [](const ScriptDiagnostic& d) { return d.error; }));
            scripted = true;
        }
    CHECK(scripted);

    // Settings round trip.
    Project edited = *project;
    edited.settings.windowWidth = 1280;
    edited.settings.fullscreen  = true;
    edited.settings.startScene  = "Content/Scenes/Other.scene.json";
    CHECK(edited.Save(&error));
    const std::optional<Project> loaded = Project::Load(project->File(), &error);
    CHECK(loaded && loaded->settings.windowWidth == 1280 && loaded->settings.fullscreen && loaded->settings.name == "My Game");
    CHECK(loaded && loaded->settings.startScene == "Content/Scenes/Other.scene.json");
    CHECK(!Project::Load(location / "missing.ungineproj", &error) && !error.empty());
}

TEST_CASE(Project_RecentListAndPackaging)
{
    const fs::path dir  = TempDir("recent");
    const fs::path list = dir / "recent.json";
    ProjectTemplate empty; // no files: just the project file
    const auto a = Project::Create(dir, "Alpha", empty);
    const auto b = Project::Create(dir, "Beta", empty);
    CHECK(a && b);
    if (!a || !b)
        return;
    AddRecentProject(*a, list);
    AddRecentProject(*b, list);
    AddRecentProject(*a, list); // moves to the front, no duplicate
    auto recent = LoadRecentProjects(list);
    CHECK(recent.size() == 2 && recent[0].name == "Alpha");
    std::error_code ec;
    fs::remove_all(b->Root(), ec); // gone: dropped when loading
    recent = LoadRecentProjects(list);
    CHECK(recent.size() == 1 && recent[0].file == a->File());
    RemoveRecentProject(a->File(), list);
    CHECK(LoadRecentProjects(list).empty());

    // Packaging: renamed player, shaders, project file, cooked Content.upak + build report.
    fs::create_directories(a->ContentDirectory() / "Scenes", ec);
    std::ofstream(a->ContentDirectory() / "Scenes" / "Main.scene.json") << "{\"version\":1,\"entities\":[]}";
    const fs::path fakePlayer = dir / "UnginePlayer.bin";
    std::ofstream(fakePlayer) << "player";
    const fs::path out = dir / "Package";
    std::string    error;
    CHECK(!PackageProject(*a, dir / "missing", out, &error) && !error.empty());
    // Never into the project itself (its Content/ would be replaced) or below Content/.
    error.clear();
    CHECK(!PackageProject(*a, fakePlayer, a->Root(), &error) && !error.empty());
    CHECK(!PackageProject(*a, fakePlayer, a->ContentDirectory() / "Build", &error));
    CHECK(fs::exists(a->ContentDirectory() / "Scenes" / "Main.scene.json") && !fs::exists(a->ContentDirectory() / "Build"));
    CHECK(PackageProject(*a, fakePlayer, out, &error));
    CHECK(fs::exists(out / "Alpha.bin") && fs::exists(out / "Alpha.ungineproj"));
    CHECK(fs::exists(out / "Content.upak") && fs::exists(out / "BuildReport.txt") && fs::exists(out / "shaders" / "mesh.vert.spv"));
    CHECK(!fs::exists(out / "Content"));
    if (const auto pak = PakFile::Open(out / "Content.upak"))
        CHECK(pak->Find("Content/Scenes/Main.scene.json") != nullptr);
    CHECK(PackageProject(*a, fakePlayer, out, &error)); // again: replaces
    fs::remove_all(dir, ec);
}

TEST_CASE(Platform_PathsAndProcess)
{
    CHECK(fs::exists(ExecutablePath()) && fs::is_directory(ExecutableDirectory()));
    CHECK(fs::exists(ShaderDirectory() / "mesh.vert.spv"));
    CHECK(fs::is_directory(TemplateDirectory()));
    CHECK(!UserConfigDirectory().empty());
    const std::string utf8 = "Proj\xC3\xA9ts/\xE6\xB8\xB8\xE6\x88\x8F";
    CHECK(PathToUtf8(PathFromUtf8(utf8)) == utf8);
    const char* argv[] = {"prog", "arg one"};
    const auto  args   = CommandLineUtf8(2, const_cast<char**>(argv));
    CHECK(args.size() >= 1);
#ifndef _WIN32
    CHECK(args.size() == 2 && args[1] == "arg one");
    const fs::path marker = TempDir("launch") / "started";
    CHECK(LaunchProcess("/bin/sh", {"-c", "touch \"$0\"", marker.string()}));
    for (int i = 0; i < 100 && !fs::exists(marker); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(fs::exists(marker));
    CHECK(!LaunchProcess("/nonexistent/program", {}));
#endif
}

// --- Core file helpers (phase 42) -------------------------------------------------------------------

#ifdef __linux__
// A write that fails only when the stream is closed (the last buffered chunk, e.g. a full disk) must
// leave the old file as it was and report the failure, in the helper and in the writers using it.
TEST_CASE(FileSystem_AtomicWritesKeepTheOldFileWhenTheDiskIsFull)
{
    const fs::path dir  = TempDir("atomic_write");
    const fs::path file = dir / "data.txt";
    std::string    error;
    CHECK(WriteFileAtomic(file, std::string_view("old content"), &error) && ReadText(file) == "old content");

    std::ofstream(dir / "Full Disk.ungineproj") << "{\"version\":1,\"name\":\"Full Disk\"}";
    std::optional<Project> loaded = Project::Load(dir / "Full Disk.ungineproj", &error);
    CHECK(loaded.has_value());
    CHECK(SavePhysicsMaterial(dir / "a.uphysmat", {.surface = "Old"}));
    SoundCue cue;
    cue.variants.push_back({.sound = PathToUtf8(dir / "a.wav")});
    CHECK(SaveSoundCue(dir / "a.ucue", cue));
    Scene scene;
    scene.CreateEntity("An entity with a name long enough to need more than the limit");
    SaveSceneFile(dir / "a.scene.json", scene, nullptr);
    const std::string projectText = ReadText(dir / "Full Disk.ungineproj"), material = ReadText(dir / "a.uphysmat"),
                      cueText = ReadText(dir / "a.ucue"), sceneText = ReadText(dir / "a.scene.json");

    bool sceneThrew = false;
    {
        FileSizeLimit limit(64); // all of these fit into the stream buffer
        CHECK(!WriteFileAtomic(file, std::string(2000, 'x'), &error) && !error.empty());
        CHECK(loaded && !loaded->Save(&error));
        CHECK(!SavePhysicsMaterial(dir / "a.uphysmat", {.surface = std::string(200, 'N')}, &error));
        cue.variants.push_back({.sound = PathToUtf8(dir / "b.wav")});
        CHECK(!SaveSoundCue(dir / "a.ucue", cue, &error));
        try {
            scene.CreateEntity("Another entity");
            SaveSceneFile(dir / "a.scene.json", scene, nullptr);
        } catch (const std::runtime_error&) {
            sceneThrew = true;
        }
    }
    CHECK(sceneThrew);
    CHECK(ReadText(file) == "old content" && !fs::exists(dir / "data.txt.tmp"));
    CHECK(ReadText(dir / "Full Disk.ungineproj") == projectText && ReadText(dir / "a.uphysmat") == material);
    CHECK(ReadText(dir / "a.ucue") == cueText && ReadText(dir / "a.scene.json") == sceneText);
    for (const fs::directory_entry& e : fs::directory_iterator(dir))
        CHECK(e.path().extension() != ".tmp");
    // A failing writer callback leaves nothing behind either.
    CHECK(!WriteFileAtomic(file, [](std::ostream&) { throw std::runtime_error("encoder failed"); }, &error));
    CHECK(error.find("encoder failed") != std::string::npos && ReadText(file) == "old content");
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif

TEST_CASE(FileSystem_StoredPathsRelativeAcrossFolders)
{
    const fs::path  root  = (fs::temp_directory_path() / "ungine_tests" / "stored").lexically_normal();
    const fs::path  owner = root / "Content" / "Effects";
    const std::string texture = PathToUtf8(root / "Content" / "Textures" / "a b.png");
    CHECK(StoreRelativePath(texture, owner) == "../Textures/a b.png");
    CHECK(StoreRelativePath(texture, owner / ".." / "Effects") == "../Textures/a b.png"); // owner normalized
    CHECK(StoreRelativePath(PathToUtf8(owner / "sub" / ".." / "x.png"), owner) == "x.png");
    CHECK(StoreRelativePath(PathToUtf8(owner / "Deep" / "x.png"), owner) == "Deep/x.png"); // '/' on every system
    const std::string unicode = PathToUtf8(root / PathFromUtf8("T\xC3\xABxtures") / PathFromUtf8("\xE6\xB8\xB8.png"));
    CHECK(StoreRelativePath(unicode, owner) == "../../T\xC3\xABxtures/\xE6\xB8\xB8.png");
    CHECK(StoreRelativePath("Relative/x.png", owner) == "Relative/x.png"); // stored as it is
    CHECK(StoreRelativePath("", owner).empty());
    CHECK(StoreRelativePath(texture, {}) == texture); // no owner folder (unsaved asset)
#ifdef _WIN32
    CHECK(StoreRelativePath("D:/Other/x.png", "C:/Project/Content") == "D:/Other/x.png"); // another drive
#endif

    CHECK(ResolveStoredPath("../Textures/a b.png", owner) == texture);
    CHECK(ResolveStoredPath(texture, owner) == texture);
    CHECK(ResolveStoredPath("", owner).empty());
    CHECK(ResolveStoredPath("a/../b.png", {}) == "b.png");
    for (const std::string& file : {texture, unicode, PathToUtf8(owner / "x.png")})
        CHECK(ResolveStoredPath(StoreRelativePath(file, owner), owner) == file);
}

TEST_CASE(FileReloadCache_DebouncesChangesOnItsClock)
{
    const fs::path dir  = TempDir("reload_cache");
    const fs::path file = dir / "a.txt";
    CHECK(WriteFileAtomic(file, std::string_view("1")));
    double          now = 0.0;
    FileReloadCache cache(1.0, [&] { return now; });
    const std::string path = PathToUtf8(file);
    cache.MarkLoaded(path);
    CHECK(cache.Watching(path) && !cache.Changed(path));
    CHECK(cache.Poll().empty()); // the first poll runs at once: unchanged
    const auto touch = [&](const char* text, int seconds) {
        CHECK(WriteFileAtomic(file, std::string_view(text)));
        std::error_code ec;
        fs::last_write_time(file, fs::last_write_time(file, ec) + std::chrono::seconds(seconds), ec);
    };
    touch("2", 2);
    CHECK(cache.Changed(path)); // at once, for "the user just saved it"
    now = 0.5;
    CHECK(cache.Poll().empty()); // between polls
    now = 1.0;
    CHECK(cache.Poll().empty()); // sees the change, not yet stable
    touch("3", 3);               // still being written
    now = 2.0;
    CHECK(cache.Poll().empty());
    now = 3.0;
    CHECK(cache.Poll() == std::vector<std::string>{path}); // stable for one poll
    cache.MarkLoaded(path);
    now = 4.0;
    CHECK(cache.Poll().empty() && !cache.Changed(path));
    fs::remove(file); // a removed file is a change too (it may come back)
    now = 5.0;
    CHECK(cache.Poll().empty());
    now = 6.0;
    CHECK(cache.Poll() == std::vector<std::string>{path});
    cache.Forget(path);
    CHECK(!cache.Watching(path) && !cache.Changed(path));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Math_FiniteAndFnv1a)
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    CHECK(Finite(2.0f, 1.0f) == 2.0f && Finite(nan, 1.0f) == 1.0f && Finite(-inf, 3.0f) == 3.0f);
    CHECK(IsFinite(glm::vec3(1.0f)) && !IsFinite(glm::vec3(1.0f, nan, 0.0f)) && !IsFinite(glm::vec4(inf)));
    CHECK(IsFinite(glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) && !IsFinite(glm::quat(nan, 0.0f, 0.0f, 0.0f)));
    // FNV-1a 64 reference values; cooked texture hashes use the same function (old caches stay valid).
    const auto bytes = [](std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); };
    CHECK(Fnv1a64(bytes("")) == 0xcbf29ce484222325ull);
    CHECK(Fnv1a64(bytes("a")) == 0xaf63dc4c8601ec8cull);
    CHECK(Fnv1a64(bytes("foobar")) == 0x85944171f73967e8ull);
    CHECK(Fnv1a64(bytes("bar"), Fnv1a64(bytes("foo"))) == 0x85944171f73967e8ull); // chained
    CHECK(TextureContentHash(bytes("foobar")) == 0x85944171f73967e8ull);
}

// --- Project names and packaging guards (phase 42) ------------------------------------------------

// The name becomes a path component (the packaged executable, the player's save folder): a name that
// is a path falls back to the file name.
TEST_CASE(Project_LoadRejectsNamesThatArePaths)
{
    const fs::path dir   = TempDir("project_names");
    const auto     write = [&](const fs::path& file, const std::string& name) {
        std::ofstream(file) << nlohmann::json{{"version", 1}, {"name", name}}.dump();
    };
    write(dir / "Escape.ungineproj", "../../x");
    std::optional<Project> project = Project::Load(dir / "Escape.ungineproj");
    CHECK(project && project->settings.name == "Escape");
    write(dir / "Absolute.ungineproj", PathToUtf8(dir / "elsewhere"));
    CHECK(Project::Load(dir / "Absolute.ungineproj")->settings.name == "Absolute");
    write(dir / "Fine.ungineproj", "My Game");
    CHECK(Project::Load(dir / "Fine.ungineproj")->settings.name == "My Game");
    std::string error;
    write(dir / "not.valid.ungineproj", "../x"); // and the file name is no project name either
    CHECK(!Project::Load(dir / "not.valid.ungineproj", &error) && error.find("invalid project name") != std::string::npos);

    // Packaged under its fallback name, inside the output folder.
    if (project) {
        const fs::path fakePlayer = dir / "UnginePlayer.bin";
        std::ofstream(fakePlayer) << "player";
        std::error_code ec;
        fs::create_directories(project->ContentDirectory(), ec);
        CHECK(PackageProject(*project, fakePlayer, dir / "Out" / "Game", &error));
        CHECK(fs::exists(dir / "Out" / "Game" / "Escape.bin") && !fs::exists(dir / "x.bin"));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Package_OutputFolderGuards)
{
    const fs::path  dir = TempDir("package_guards");
    ProjectTemplate empty;
    const auto      project = Project::Create(dir / "Projects", "Guarded", empty);
    CHECK(project.has_value());
    if (!project)
        return;
    std::error_code ec;
    fs::create_directories(project->ContentDirectory() / "Scenes", ec);
    std::ofstream(project->ContentDirectory() / "Scenes" / "Main.scene.json") << "{\"version\":1,\"entities\":[]}";
    const fs::path fakePlayer = dir / "UnginePlayer.bin";
    std::ofstream(fakePlayer) << "player";
    std::string error;

    // Folders that contain the project: refused before anything is written.
    CHECK(!PackageProject(*project, fakePlayer, dir, &error) && error.find("contains the project") != std::string::npos);
    CHECK(!PackageProject(*project, fakePlayer, dir / "Projects", &error));
    CHECK(!CookPak(*project, dir / "Projects", &error));
    CHECK(!fs::exists(dir / "shaders") && !fs::exists(dir / "Projects" / "shaders") && !fs::exists(dir / "Projects" / "Content.upak"));
    CHECK(fs::exists(project->ContentDirectory() / "Scenes" / "Main.scene.json"));

    // A foreign folder with a Content/ of its own (no earlier package): refused and left alone.
    const fs::path foreign = dir / "Foreign";
    fs::create_directories(foreign / "Content", ec);
    std::ofstream(foreign / "Content" / "keep.txt") << "mine";
    CHECK(!PackageProject(*project, fakePlayer, foreign, &error) && error.find("no earlier package") != std::string::npos);
    CHECK(fs::exists(foreign / "Content" / "keep.txt") && !fs::exists(foreign / "Content.upak"));

    // An earlier package: its loose Content/ and its patches are replaced.
    const fs::path out = dir / "Game";
    CHECK(PackageProject(*project, fakePlayer, out, &error));
    fs::create_directories(out / "Content", ec);
    std::ofstream(out / "Content" / "old.txt") << "old";
    std::ofstream(out / "Patch_1.upak") << "stale";
    CHECK(PackageProject(*project, fakePlayer, out, &error));
    CHECK(!fs::exists(out / "Content") && !fs::exists(out / "Patch_1.upak") && fs::exists(out / "Content.upak"));
#ifndef _WIN32
    // A stale patch that cannot be removed fails the build: it would be mounted over the new pak.
    if (geteuid() != 0) { // root ignores the folder's permissions
        std::ofstream(out / "Patch_1.upak") << "stale";
        fs::permissions(out, fs::perms::owner_read | fs::perms::owner_exec, ec);
        CHECK(!CookPak(*project, out, &error) && error.find("Patch_1.upak") != std::string::npos);
        fs::permissions(out, fs::perms::owner_all, ec);
    }
#endif
    fs::remove_all(dir, ec);
}

#ifndef _WIN32
// The signing key is private from its creation (0600 in a 0700 folder) and the project only gets
// the public key of a seed that was written completely.
TEST_CASE(Package_SigningKeyIsPrivateAndChecked)
{
    const fs::path dir = TempDir("signing_key");
    ConfigHome     home(dir / "config");
    Project        project;
    std::string    error;
    CHECK(CreatePakSigningKey(project, &error));
    const std::optional<PakPublicKey> key = ParsePakKeyHex(project.settings.pakPublicKey);
    CHECK(key.has_value());
    const fs::path keys = dir / "config" / "ungine" / "keys";
    if (key) {
        const fs::path file = PakKeyFile(*key);
        CHECK(file.parent_path() == keys);
        struct stat info {};
        CHECK(stat(file.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600);
        CHECK(stat(keys.c_str(), &info) == 0 && (info.st_mode & 0777) == 0700);
        CHECK(LoadPakSigningKey(project.settings).has_value());
    }
    const auto keyFiles = [&] {
        std::error_code ec;
        return std::distance(fs::directory_iterator(keys, ec), fs::directory_iterator());
    };
#ifdef __linux__
    Project full; // the seed cannot be written completely (full disk)
    {
        FileSizeLimit limit(16);
        CHECK(!CreatePakSigningKey(full, &error) && !error.empty());
    }
    CHECK(full.settings.pakPublicKey.empty() && keyFiles() == 1);
#endif
    {
        std::ofstream(dir / "blocked") << "a file where the config folder would be";
        ConfigHome blockedHome(dir / "blocked");
        Project    blocked;
        CHECK(!CreatePakSigningKey(blocked, &error) && blocked.settings.pakPublicKey.empty());
    }
    CHECK(keyFiles() == 1);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif
