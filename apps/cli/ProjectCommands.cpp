// Projects, their files, checking, running and packaging.
#include "ProjectFiles.h"

#include "Engine/Assets/AssetPaths.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/Platform.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptRegistry.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>

namespace Cli {

using namespace Engine;
namespace fs = std::filesystem;

namespace {

const Parameter kProject{"project", "string",
                         "The .ungineproj file or its folder; not needed inside a project folder or when the server was "
                         "started with one"};

// Every file below Content/, sorted, with its path relative to the project.
std::vector<fs::path> ContentFiles(const Project& project)
{
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::recursive_directory_iterator it(project.ContentDirectory(), ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec))
            files.push_back(it->path());
    std::ranges::sort(files);
    return files;
}

std::string TypeOfFile(const fs::path& file)
{
    static const std::map<std::string, std::string> types{
        {".uprefab", "prefab"},       {".ugraph", "blueprint"},   {".umat", "material"},    {".uminst", "material instance"},
        {".umatfn", "material function"}, {".uparticle", "particle effect"}, {".uanim", "animation graph"},
        {".ucue", "sound cue"},       {".uterrain", "terrain"},   {".uenum", "enum"},       {".ustruct", "struct"},
        {".uinterface", "interface"}, {".glb", "model"},          {".gltf", "model"},       {".wav", "sound"},
        {".mp3", "sound"},            {".flac", "sound"},         {".ogg", "sound"},        {".png", "image"},
        {".jpg", "image"},            {".jpeg", "image"},         {".tga", "image"},        {".hdr", "image"}};
    if (StoredPathDocumentOf(file) == StoredPathDocument::Scene && file.extension() == ".json")
        return "scene";
    std::string extension = PathToUtf8(file.extension());
    std::ranges::transform(extension, extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
    const auto it = types.find(extension);
    return it == types.end() ? "other" : it->second;
}

Result ProjectTemplatesCommand(const Context&, const json&)
{
    json list = json::array();
    for (const ProjectTemplate& t : ProjectTemplates())
        list.push_back({{"id", t.id}, {"name", t.name}, {"description", t.description}});
    return {{{"templates", std::move(list)}}, {}};
}

json Describe(const Project& project)
{
    json files = json::object();
    for (const fs::path& file : ContentFiles(project))
        files[TypeOfFile(file)].push_back(project.Relative(file));
    json settings = ReadJsonFile(project.File());
    return {{"file", PathToUtf8(project.File())}, {"settings", std::move(settings)}, {"files", std::move(files)}};
}

Result CreateProject(const Context&, const json& a)
{
    const std::string                  wanted    = Argument<std::string>(a, "template", "Blank");
    const std::vector<ProjectTemplate> templates = ProjectTemplates();
    const auto it = std::ranges::find(templates, wanted, &ProjectTemplate::id);
    if (it == templates.end())
        throw CommandError("no template '" + wanted + "' (see project_templates)");
    std::string                  error;
    const std::optional<Project> project =
        Project::Create(fs::absolute(PathFromUtf8(a.at("location").get<std::string>())), a.at("name"), *it, &error);
    if (!project)
        throw CommandError(error);
    return {Describe(*project), {}};
}

Result ProjectInfo(const Context& context, const json& a) { return {Describe(OpenProject(context, a)), {}}; }

Result SetProject(const Context& context, const json& a)
{
    const Project project = OpenProject(context, a);
    json          root    = ReadJsonFile(project.File());
    root.merge_patch(a.at("settings"));
    WriteChecked(project.File(), root.dump(2) + '\n', [&](const fs::path& file) {
        std::string                  error;
        const std::optional<Project> changed = Project::Load(file, &error);
        if (!changed)
            throw CommandError(error);
        // What the engine writes for these settings shows what it understood.
        const fs::path rewritten = fs::path(file) += ".ungineproj";
        fs::copy_file(file, rewritten, fs::copy_options::overwrite_existing);
        json understood;
        try {
            std::optional<Project> copy = Project::Load(rewritten, &error);
            if (copy && copy->Save(&error))
                understood = ReadJsonFile(rewritten);
        } catch (...) {
            fs::remove(rewritten);
            throw;
        }
        fs::remove(rewritten);
        std::vector<std::string> problems;
        CompareAccepted(a.at("settings"), understood, "", problems);
        if (!problems.empty())
            throw CommandError("not changed: " + json(problems).dump());
        if (!changed->settings.startScene.empty() && !fs::exists(project.Root() / PathFromUtf8(changed->settings.startScene)))
            throw CommandError("there is no scene '" + changed->settings.startScene + "'");
    });
    return {{{"settings", std::move(root)}}, {}};
}

Result ImportFile(const Context& context, const json& a)
{
    const Project  project = OpenProject(context, a);
    const fs::path source  = PathFromUtf8(a.at("source").get<std::string>());
    if (std::error_code ec; !fs::is_regular_file(source, ec))
        throw CommandError("there is no file '" + PathToUtf8(source) + "'");
    const fs::path target = ContentPath(project, a.at("target"));
    if (fs::exists(target) && !Argument(a, "overwrite", false))
        throw CommandError("'" + project.Relative(target) + "' exists already (\"overwrite\" replaces it)");
    fs::create_directories(target.parent_path());
    fs::copy_file(source, target, fs::copy_options::overwrite_existing);
    return {{{"file", project.Relative(target)}, {"type", TypeOfFile(target)}}, {}};
}

Result ReadAsset(const Context& context, const json& a)
{
    const Project  project = OpenProject(context, a);
    const fs::path file    = ProjectPath(project, a.at("file"));
    return {{{"file", project.Relative(file)}, {"content", ReadJsonFile(file)}}, {}};
}

Result WriteAsset(const Context& context, const json& a)
{
    const Project     project = OpenProject(context, a);
    const fs::path    file    = ContentPath(project, a.at("file"));
    const std::string type    = TypeOfFile(file);
    for (const char* binary : {"terrain", "model", "sound", "image", "other"})
        if (type == binary && file.extension() != ".gltf")
            throw CommandError("write_asset writes Ungine's JSON files; use import_file for others");
    if (fs::exists(file) && !Argument(a, "overwrite", false))
        throw CommandError("'" + project.Relative(file) + "' exists already (\"overwrite\" replaces it)");
    WriteChecked(file, a.at("content").dump(2) + '\n', CheckAsset);
    return {{{"file", project.Relative(file)}, {"type", type}}, {}};
}

Result CheckProject(const Context& context, const json& a)
{
    const Project project  = OpenProject(context, a);
    json          problems = json::array();
    const auto    report   = [&](const std::string& file, const std::string& message, bool error = true) {
        problems.push_back({{"file", file}, {"severity", error ? "error" : "warning"}, {"message", message}});
    };
    if (project.settings.startScene.empty())
        report(project.Relative(project.File()), "the project has no start scene");
    else if (!fs::exists(project.StartScene()))
        report(project.Relative(project.File()), "the start scene '" + project.settings.startScene + "' does not exist");

    ScriptRegistry::Clear();
    for (const std::string& problem : ScriptRegistry::LoadDirectory(project.ContentDirectory()))
        report("Content", problem);
    for (const std::string& problem : ScriptRegistry::Validate())
        report("Content", problem);
    std::size_t checked = 0;
    for (const fs::path& file : ContentFiles(project)) {
        const std::string        name = project.Relative(file);
        const StoredPathDocument type = StoredPathDocumentOf(file);
        try {
            CheckAsset(file);
            if (type == StoredPathDocument::None || type == StoredPathDocument::Terrain)
                continue;
            ++checked;
            json document = ReadJsonFile(file);
            VisitDocumentPaths(type, document, [&](json& value, const StoredPathInfo& info) {
                if (info.kind == StoredPathKind::Uri)
                    return; // percent-encoded; the model loader reports these
                const json* path = &value;
                if (info.kind == StoredPathKind::Model) {
                    const auto it = value.find("file");
                    if (it == value.end())
                        return;
                    path = &*it;
                }
                if (!path->is_string() || path->get_ref<const std::string&>().empty())
                    return;
                const fs::path folder = info.base == StoredPathBase::Project ? project.Root() : file.parent_path();
                const fs::path used   = PathFromUtf8(ResolveStoredPath(path->get<std::string>(), folder));
                std::error_code ec;
                if (!fs::exists(used, ec))
                    report(name, "uses '" + path->get<std::string>() + "', which does not exist");
            });
            if (type == StoredPathDocument::Blueprint) {
                ScriptGraph graph = LoadScriptGraph(file);
                if (const std::string error = ResolveScriptParent(graph, file); !error.empty())
                    report(name, error);
                for (const ScriptDiagnostic& d : ValidateScriptGraph(graph))
                    report(name, (d.node ? "node " + std::to_string(d.node) + ": " : "") + d.message, d.error);
            }
        } catch (const std::exception& e) {
            report(name, e.what());
        }
    }
    const bool ok = std::ranges::none_of(problems, [](const json& p) { return p["severity"] == "error"; });
    return {{{"ok", ok}, {"documentsChecked", checked}, {"problems", std::move(problems)}}, {}};
}

// The last lines of the player's log.
std::vector<std::string> LogLines(const fs::path& file)
{
    constexpr std::size_t   kMost = 200;
    std::deque<std::string> lines;
    std::ifstream           in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
        if (lines.size() > kMost)
            lines.pop_front();
    }
    return {lines.begin(), lines.end()};
}

Result RunProject(const Context& context, const json& a)
{
    const Project      project = OpenProject(context, a);
    const std::int64_t frames  = Argument<std::int64_t>(a, "frames", 120);
    const std::int64_t limit   = Argument<std::int64_t>(a, "timeout", 120);
    if (frames < 1 || frames > 100'000 || limit < 1 || limit > 3600)
        throw CommandError("frames must be 1 to 100000, timeout 1 to 3600 seconds");
    std::vector<std::string> arguments{PathToUtf8(project.File()), "--frames", std::to_string(frames)};
    if (const std::string scene = Argument<std::string>(a, "scene", {}); !scene.empty()) {
        const fs::path file = ProjectPath(project, scene);
        if (!fs::exists(file))
            throw CommandError("there is no scene '" + scene + "'");
        arguments.insert(arguments.end(), {"--scene", project.Relative(file)});
    }
    // The player writes its log there when the folder exists.
    fs::create_directories(project.SavedDirectory());
    const fs::path  log = project.SavedDirectory() / "player.log";
    fs::path        image;
    std::error_code ec;
    if (Argument(a, "screenshot", true)) {
        image = project.SavedDirectory() / "Screenshots" / "UngineCli.png";
        fs::create_directories(image.parent_path());
        fs::remove(image, ec);
        arguments.insert(arguments.end(), {"--screenshot", PathToUtf8(image)});
    }
    fs::remove(log, ec);
    fs::path program = SiblingExecutable("UnginePlayer");
    if (!fs::exists(program))
        throw CommandError("UnginePlayer is missing next to UngineCli");
#ifndef _WIN32
    // Without a screen (servers, containers): a virtual one, when it is installed.
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) {
        const fs::path xvfb = FindProgram("xvfb-run");
        if (xvfb.empty())
            throw CommandError("no screen: run_project needs a desktop session or the program xvfb-run (package xvfb)");
        arguments.insert(arguments.begin(), {"-a", PathToUtf8(program)});
        program = xvfb;
    }
#endif
    using Clock          = std::chrono::steady_clock;
    const auto start     = Clock::now();
    bool       timedOut  = false;
    const std::optional<int> code = RunProcess(program, arguments, {}, [&] {
        return timedOut = Clock::now() - start > std::chrono::seconds(limit);
    });
    const std::vector<std::string> lines = LogLines(log);
    std::vector<std::string>       errors;
    for (const std::string& line : lines)
        if (line.starts_with("[ERROR]"))
            errors.push_back(line);
    Result result;
    result.data = {{"ok", code == 0 && errors.empty()},
                   {"exitCode", code ? json(*code) : json(nullptr)},
                   {"timedOut", timedOut},
                   {"seconds", std::chrono::duration<double>(Clock::now() - start).count()},
                   {"errors", errors},
                   {"log", lines}};
    if (!image.empty() && fs::exists(image, ec)) {
        result.data["screenshot"] = PathToUtf8(image);
        result.images.push_back(image);
    }
    return result;
}

Result OpenEditor(const Context& context, const json& a)
{
    const Project  project = OpenProject(context, a);
    const fs::path editor  = SiblingExecutable("UngineEditor");
    if (!fs::exists(editor) || !LaunchProcess(editor, {PathToUtf8(project.File())}, {}, /*hidden=*/true)) // outlives us and our output
        throw CommandError("cannot start UngineEditor");
    return {{{"started", PathToUtf8(editor)}}, {}};
}

Result Package(const Context& context, const json& a)
{
    const Project     project = OpenProject(context, a);
    const fs::path    out     = fs::absolute(PathFromUtf8(a.at("output").get<std::string>()));
    const std::string kind    = Argument<std::string>(a, "kind", "game");
    std::string       error;
    CookReport        report;
    bool              ok = false;
    fs::path          file;
    if (kind == "game")
        ok = PackageProject(project, SiblingExecutable("UnginePlayer"), out, &error, &report);
    else if (kind == "pak")
        ok = CookPak(project, out, &error, &report);
    else if (kind == "patch")
        ok = PackagePatch(project, out, &error, &report, nullptr, &file);
    else if (kind == "dlc")
        ok = PackageDlc(project, Argument<std::string>(a, "dlc", {}), out, &error, &report, nullptr, &file);
    else
        throw CommandError("kind is game, pak, patch or dlc");
    if (!ok)
        throw CommandError("packaging failed: " + error);
    json data{{"output", PathToUtf8(out)}, {"warnings", report.warnings}, {"seconds", report.seconds}};
    if (kind == "patch" || kind == "dlc")
        data["file"] = PathToUtf8(file); // empty: nothing changed since the last build
    return {std::move(data), {}};
}

} // namespace

void AddProjectCommands(std::vector<Command>& commands)
{
    commands.push_back({"project_templates", "Lists the templates for new projects.", {}, true, ProjectTemplatesCommand});
    commands.push_back({"create_project",
                        "Creates a project from a template in a new folder. Returns the same as project_info.",
                        {{"location", "string", "Folder that gets the project folder", true},
                         {"name", "string", "Name of the project and its folder: letters, digits, '_', '-', ' '", true},
                         {"template", "string", "Id from project_templates (default Blank)"}},
                        false,
                        CreateProject});
    commands.push_back({"project_info", "Shows a project's settings and all files of its content by type.", {kProject}, true, ProjectInfo});
    commands.push_back({"set_project",
                        "Changes project settings: start scene, window, input actions and axes, audio, navigation. The "
                        "settings look as in project_info.",
                        {{"settings", "object", "Only what changes (a JSON merge patch; lists are replaced as a whole)", true}, kProject},
                        false,
                        SetProject});
    commands.push_back({"import_file",
                        "Copies a model (.glb, .gltf), image, sound or other file into the project.",
                        {{"source", "string", "The file to copy", true},
                         {"target", "string", "Where to, e.g. Content/Models/Tree.glb", true},
                         {"overwrite", "boolean", "Replace an existing file"},
                         kProject},
                        false,
                        ImportFile});
    commands.push_back({"read_asset",
                        "Reads one of Ungine's JSON files as it is stored: material, particle effect, sound cue, animation "
                        "graph, enum, struct, interface, prefab, scene or Blueprint. Scenes and Blueprints are easier with "
                        "their own commands.",
                        {{"file", "string", "e.g. Content/Materials/Metal.umat", true}, kProject},
                        true,
                        ReadAsset});
    commands.push_back({"write_asset",
                        "Writes one of Ungine's JSON files; the engine must be able to read it, or nothing is written. Paths "
                        "inside are relative to the file's own folder. Read a similar file first to see the format.",
                        {{"file", "string", "e.g. Content/Materials/Metal.umat; the ending decides the type", true},
                         {"content", "object", "The whole content", true},
                         {"overwrite", "boolean", "Replace an existing file"},
                         kProject},
                        false,
                        WriteAsset});
    commands.push_back({"check_project",
                        "Looks for problems without starting the game: files that cannot be read, references to missing files, "
                        "errors in Blueprints.",
                        {kProject},
                        true,
                        CheckProject});
    commands.push_back({"run_project",
                        "Runs the game for some frames, then closes it, and returns the log and a screenshot of the last "
                        "frame. Needs a graphics driver with Vulkan 1.3; a software driver is slow.",
                        {{"frames", "integer", "How many (default 120, about 2 seconds)"},
                         {"scene", "string", "Start with this scene instead of the start scene"},
                         {"screenshot", "boolean", "Default true"},
                         {"timeout", "integer", "Seconds after which the game is stopped (default 120)"},
                         kProject},
                        false,
                        RunProject});
    commands.push_back({"open_editor", "Opens the project in the editor window for the user.", {kProject}, false, OpenEditor});
    commands.push_back({"package_project",
                        "Makes a standalone game folder, or only the content, a patch or a DLC. Can take minutes.",
                        {{"output", "string", "Folder for the result, outside the project", true},
                         {"kind", "string", "game (default), pak, patch (against the game already in output) or dlc"},
                         {"dlc", "string", "Name of the folder below Content/DLC/ (kind dlc)"},
                         kProject},
                        false,
                        Package});
}

} // namespace Cli
