// test_game: the game in a process of its own.
#include "CommandImpl.h"

#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace Engine::Automation {

namespace fs = std::filesystem;

namespace {

Json ReadLog(const fs::path& file, Json& errors, std::size_t& errorCount)
{
    constexpr std::size_t   kMaxLines = 200, kMaxErrors = 50;
    std::deque<std::string> lines;
    std::ifstream           in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.starts_with("[ERROR]") && errorCount++ < kMaxErrors)
            errors.push_back(line);
        lines.push_back(std::move(line));
        if (lines.size() > kMaxLines)
            lines.pop_front();
    }
    return lines;
}

struct GameProcess {
    using Clock = std::chrono::steady_clock;
    Clock::time_point  start = Clock::now();
    std::optional<int> code; // of the ended process
    bool               timedOut = false;
    std::atomic<bool>  ended{false};
    std::jthread       worker; // last: stopped (and the game with it) before the rest goes
};

} // namespace

Reply TestGame(Host& host, const Json& args)
{
    const Project&           project = host.GetProject();
    const bool               unsaved = host.Status().value("unsavedChanges", false);
    std::vector<std::string> arguments{PathToUtf8(project.File()), "--frames", std::to_string(args.value("frames", 120))};
    std::error_code          ec;
    if (const std::string scene = args.value("start", std::string()); !scene.empty()) {
        const fs::path file = ProjectPath(project, scene);
        if (AssetKind(file) != "scene" || !fs::is_regular_file(file, ec))
            throw Failure("there is no scene '" + scene + "'");
        arguments.insert(arguments.end(), {"--scene", project.Relative(file)});
    } else if (project.settings.startScene.empty()) {
        throw Failure("the project has no start scene: name one with 'start', or set startScene with project_set");
    }
    const fs::path log = project.SavedDirectory() / "player.log"; // where the player writes when the folder exists
    const fs::path image = project.SavedDirectory() / "RemoteControl" / "game.png";
    fs::create_directories(image.parent_path(), ec);
    fs::remove(log, ec);
    fs::remove(image, ec);
    arguments.insert(arguments.end(), {"--screenshot", PathToUtf8(image)});
    fs::path program = SiblingExecutable("UnginePlayer");
    if (!fs::exists(program, ec))
        throw Failure("'" + PathToUtf8(program) + "' does not exist");
#ifndef _WIN32
    // Without a screen (servers, containers): a virtual one, when it is installed.
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) {
        const fs::path display = FindProgram("xvfb-run");
        if (display.empty())
            throw Failure("there is no screen: test_game needs a desktop session or the program xvfb-run (package xvfb)");
        arguments.insert(arguments.begin(), {"-a", PathToUtf8(program)});
        program = display;
    }
#endif
    auto run    = std::make_shared<GameProcess>();
    run->worker = std::jthread([r = run.get(), program, arguments, folder = project.Root(), limit = std::chrono::seconds(args.value("timeout", 120))](const std::stop_token& stop) {
        r->code = RunProcess(program, arguments, folder, [&] {
            r->timedOut = GameProcess::Clock::now() - r->start > limit;
            return r->timedOut || stop.stop_requested();
        });
        r->ended.store(true, std::memory_order_release);
    });
    return {{}, [run, log, image, unsaved](Json& result) {
                if (!run->ended.load(std::memory_order_acquire))
                    return false;
                std::size_t errorCount = 0;
                Json        errors = Json::array(), lines = ReadLog(log, errors, errorCount);
                result = {{"ok", run->code == 0 && errors.empty()},
                          {"errorCount", errorCount},
                          {"exitCode", run->code ? Json(*run->code) : Json(nullptr)},
                          {"seconds", std::chrono::duration_cast<std::chrono::milliseconds>(GameProcess::Clock::now() - run->start).count() / 1000.0},
                          {"errors", std::move(errors)},
                          {"log", std::move(lines)}};
                if (run->timedOut)
                    result["note"] = "stopped: it took longer than the timeout";
                else if (unsaved)
                    result["note"] = "the editor has unsaved changes that were not in it (scene_save)";
                if (std::error_code e; fs::is_regular_file(image, e))
                    result["image"] = PathToUtf8(image);
                return true;
            }};
}

} // namespace Engine::Automation
