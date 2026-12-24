#include "Automation/FileHost.h"
#include "Automation/Remote.h"

#include "Engine/Core/Platform.h"

#include <algorithm>
#include <format>
#include <system_error>
#include <thread>
#include <utility>

namespace Engine::Automation {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

constexpr const char* kSwitchHint = "switch it on in the editor under Edit > Remote control";

bool SameFile(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    return a == b || (fs::equivalent(a, b, ec) && !ec);
}

// The .ungineproj in a folder; empty when there is none.
fs::path ProjectIn(const fs::path& folder)
{
    std::error_code       ec;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == Project::kExtension && it->is_regular_file(ec))
            files.push_back(it->path());
    std::ranges::sort(files);
    return files.empty() ? fs::path() : files.front();
}

} // namespace

Router::Router(Options options) : m_Options(std::move(options))
{
    std::error_code ec;
    if (m_Options.sessions.empty())
        m_Options.sessions = SessionDirectory();
    if (m_Options.workingDirectory.empty())
        m_Options.workingDirectory = fs::current_path(ec);
    if (!m_Options.project.empty())
        m_Options.project = FindProject(PathToUtf8(m_Options.project));
}

fs::path Router::FindProject(const std::string& path) const
{
    const fs::path  given = PathFromUtf8(path);
    const fs::path  file  = (given.is_absolute() ? given : m_Options.workingDirectory / given).lexically_normal();
    std::error_code ec;
    if (fs::is_directory(file, ec)) {
        if (const fs::path project = ProjectIn(file); !project.empty())
            return project;
        throw Failure("there is no .ungineproj file in '" + PathToUtf8(file) + "'");
    }
    if (!fs::is_regular_file(file, ec) || file.extension() != Project::kExtension)
        throw Failure("'" + PathToUtf8(file) + "' is not a project folder or .ungineproj file");
    return file;
}

Router::Target Router::Find(const std::string& wanted) const
{
    const std::vector<EditorSession> sessions = EditorSessions(m_Options.sessions);
    fs::path                         project  = !wanted.empty() ? FindProject(wanted) : m_Options.project;
    for (fs::path folder = m_Options.workingDirectory; project.empty(); folder = folder.parent_path()) {
        project = ProjectIn(folder);
        if (folder == folder.parent_path())
            break;
    }
    if (!project.empty()) {
        Target target{.project = project, .editor = {}};
        for (const EditorSession& s : sessions) // one that can be controlled first
            if (SameFile(s.project, project) && (!target.editor || target.editor->port == 0))
                target.editor = s;
        return target;
    }
    std::vector<EditorSession> usable = sessions;
    if (std::ranges::any_of(usable, [](const EditorSession& s) { return s.port != 0; }))
        std::erase_if(usable, [](const EditorSession& s) { return s.port == 0; });
    if (usable.size() == 1)
        return {.project = usable.front().project, .editor = usable.front()};
    if (usable.empty())
        throw Failure("no project: name one with 'project' (project_list shows the recent ones, project_create makes a new one)");
    std::string names;
    for (const EditorSession& s : usable)
        names += "\n- " + PathToUtf8(s.project);
    throw Failure("several projects are open in editors; name one with 'project':" + names);
}

Json Router::Run(const std::string& name, Json arguments)
{
    const Command* command = FindCommand(name);
    if (!command)
        throw Failure("there is no command '" + name + "'");
    CheckArguments(*command, arguments);
    if (command->needs == Needs::Nothing)
        return RunLocal(command->name, arguments);

    const std::string wanted = arguments.value("project", std::string());
    arguments.erase("project");
    if (command->needs == Needs::Scene && !m_Options.scene.empty() && !arguments.contains("scene"))
        arguments["scene"] = PathToUtf8(m_Options.scene);
    const Target target = Find(wanted);
    if (target.editor && target.editor->port != 0) {
        const bool slow = command->name == "package" || command->name == "asset_import" || command->name == "test_game";
        return CallEditor(*target.editor, command->name, arguments, slow ? 7200s : 180s);
    }
    if (target.editor && (!command->readOnly || command->needs == Needs::Editor))
        throw Failure(std::format("'{}' is open in the editor and its remote control is off: {}. (No editor is running? Delete '{}'.)",
                                  PathToUtf8(target.project.filename()), kSwitchHint, PathToUtf8(target.editor->file)));
    if (command->needs == Needs::Editor)
        throw Failure("'" + command->name + "' needs the open editor (editor_open starts it)");

    std::string            error;
    std::optional<Project> project = Project::Load(target.project, &error);
    if (!project)
        throw Failure(error);
    FileHost host(std::move(*project), SameFile(m_LastProject, target.project) ? m_LastScene : fs::path());
    Reply    reply = Automation::Run(host, command->name, std::move(arguments));
    while (reply.poll && !reply.poll(reply.result))
        std::this_thread::sleep_for(10ms);
    if (command->name == "scene_open" || command->name == "scene_new") {
        m_LastProject = target.project;
        m_LastScene   = host.ScenePath();
    }
    return std::move(reply.result);
}

Json Router::RunLocal(const std::string& name, const Json& arguments)
{
    const std::string wanted = arguments.value("project", std::string());
    if (name == "status") {
        Json status;
        try {
            const Target target = Find(wanted);
            if (target.editor && target.editor->port != 0) {
                status = CallEditor(*target.editor, "status", Json::object(), 30s);
            } else {
                std::string            error;
                std::optional<Project> project = Project::Load(target.project, &error);
                if (!project)
                    throw Failure(error);
                status = FileHost(std::move(*project), SameFile(m_LastProject, target.project) ? m_LastScene : fs::path()).Status();
                if (target.editor)
                    status["note"] = std::string("open in the editor with remote control off, so nothing can be changed: ") + kSwitchHint;
            }
        } catch (const Failure& e) {
            status = {{"mode", "none"}, {"note", e.what()}};
        }
        status["editors"] = Json::array();
        for (const EditorSession& s : EditorSessions(m_Options.sessions))
            status["editors"].push_back({{"project", PathToUtf8(s.project)}, {"process", s.process}, {"remoteControl", s.port != 0}});
        return status;
    }
    if (name == "project_list") {
        Json recent = Json::array(), templates = Json::array();
        for (const RecentProject& p : LoadRecentProjects())
            recent.push_back({{"name", p.name}, {"file", PathToUtf8(p.file)}});
        for (const ProjectTemplate& t : ProjectTemplates())
            templates.push_back({{"id", t.id}, {"name", t.name}, {"description", t.description}});
        return {{"recent", std::move(recent)}, {"templates", std::move(templates)}};
    }
    if (name == "project_create") {
        const std::string                  id        = arguments.value("template", std::string("Basic"));
        const std::vector<ProjectTemplate> templates = ProjectTemplates();
        const auto                         found     = std::ranges::find(templates, id, &ProjectTemplate::id);
        if (found == templates.end())
            throw Failure("there is no template '" + id + "' (project_list shows them)");
        const fs::path         given = PathFromUtf8(arguments.at("folder").get<std::string>());
        std::string            error;
        std::optional<Project> project = Project::Create((given.is_absolute() ? given : m_Options.workingDirectory / given).lexically_normal(),
                                                         arguments.at("name").get<std::string>(), *found, &error);
        if (!project)
            throw Failure(error);
        AddRecentProject(*project);
        m_Options.project = project->File();
        return {{"project", PathToUtf8(project->File())}, {"startScene", project->settings.startScene}};
    }
    if (name == "project_use") {
        m_Options.project = FindProject(wanted);
        return RunLocal("status", Json::object());
    }
    if (name == "editor_open")
        return OpenEditor(Find(wanted).project);
    throw Failure("there is no command '" + name + "'");
}

Json Router::OpenEditor(const fs::path& project)
{
    m_Options.project = project;
    const auto answer = [&](const EditorSession& session) {
        Json status = session.port != 0 ? CallEditor(session, "status", Json::object(), 60s) : Json{{"project", PathToUtf8(project)}};
        if (session.port == 0)
            status["note"] = std::string("the editor is open, but its remote control is off: ") + kSwitchHint;
        return status;
    };
    if (const Target open = Find({}); open.editor)
        return answer(*open.editor);
    const fs::path  editor = SiblingExecutable("UngineEditor");
    std::error_code ec;
    if (!fs::exists(editor, ec))
        throw Failure("'" + PathToUtf8(editor) + "' does not exist");
    if (!LaunchProcess(editor, {PathToUtf8(project)}, project.parent_path(), true))
        throw Failure("the editor could not be started");
    for (int i = 0; i < 600; ++i) {
        std::this_thread::sleep_for(100ms);
        if (const Target open = Find({}); open.editor)
            return answer(*open.editor);
    }
    throw Failure("the editor was started but did not get ready within a minute (its messages: '" + PathToUtf8(UserConfigDirectory() / "editor.log") + "')");
}

} // namespace Engine::Automation
