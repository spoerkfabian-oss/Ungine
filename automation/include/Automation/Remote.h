#pragma once
#include "Automation/Commands.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The connection to a running editor: a TCP port on 127.0.0.1 that answers only with the editor's
// secret token. Every editor writes a file into the user's configuration folder that says which project
// it has open; port and token are in it only while remote control is switched on, and only the user can
// read it. One request per connection, one line of JSON each way:
//   {"token": "...", "command": "entity_list", "arguments": {...}}
//   {"result": ...} or {"error": "..."}
namespace Engine::Automation {

[[nodiscard]] std::filesystem::path SessionDirectory(); // UserConfigDirectory()/editors

// The user's switch (UserConfigDirectory()/remote_control.json); off unless it was switched on.
[[nodiscard]] bool RemoteControlEnabled(const std::filesystem::path& file = {});
bool               SetRemoteControlEnabled(bool enabled, const std::filesystem::path& file = {});

struct EditorSession {
    std::uint64_t         process = 0;
    std::filesystem::path project; // .ungineproj
    std::uint16_t         port = 0; // 0: remote control is off
    std::string           token;
    std::filesystem::path file; // that says all this
};
// Running editors, sorted by process id. Files of editors that are gone are removed.
[[nodiscard]] std::vector<EditorSession> EditorSessions(const std::filesystem::path& directory);

// The editor's side. Main thread: nothing runs between the calls of Poll.
class Server {
public:
    explicit Server(std::filesystem::path project, std::filesystem::path directory = SessionDirectory());
    ~Server();
    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    // Opens or closes the port. False with a message when that fails (the port stays closed then).
    bool               SetEnabled(bool enabled, std::string* error = nullptr);
    [[nodiscard]] bool Enabled() const;

    using Handler = std::function<Reply(const std::string& command, const Json& arguments)>;
    // Once per frame: takes requests, runs them and sends finished answers. A Failure (any exception) of
    // the handler or of a pending reply is the answer. Returns how many commands were started.
    std::size_t Poll(const Handler& handler);

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

// Sends one command to an editor and waits for the answer. Throws a Failure (also for the editor's).
[[nodiscard]] Json CallEditor(const EditorSession& session, const std::string& command, const Json& arguments,
                              std::chrono::milliseconds timeout);

// Runs commands for a program outside the editor: in the editor that has the project open, else on the
// project's files.
class Router {
public:
    struct Options {
        std::filesystem::path project{};   // the one to work on (file or folder); empty: found by itself
        std::filesystem::path scene{};
        std::filesystem::path sessions{};  // empty: SessionDirectory()
        std::filesystem::path workingDirectory{}; // projects are looked for from here upwards; empty: the current one
    };
    explicit Router(Options options);
    [[nodiscard]] Json Run(const std::string& command, Json arguments); // throws a Failure

private:
    [[nodiscard]] std::filesystem::path FindProject(const std::string& path) const; // the .ungineproj of a file or folder
    [[nodiscard]] Json                  RunLocal(const std::string& name, const Json& arguments);
    [[nodiscard]] Json                  OpenEditor(const std::filesystem::path& project);
    // The project to work on and the editor that has it open, if any. `wanted`: named by the command.
    struct Target {
        std::filesystem::path        project;
        std::optional<EditorSession> editor;
    };
    [[nodiscard]] Target Find(const std::string& wanted) const;

    Options               m_Options;
    std::filesystem::path m_LastProject, m_LastScene; // opened without the editor (scene_open)
};

} // namespace Engine::Automation
