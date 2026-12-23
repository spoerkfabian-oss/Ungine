#pragma once
// Shared by the commands: finding the project, paths inside it, reading and writing its JSON files.
#include "Commands.h"

#include "Engine/Core/Project.h"

#include <optional>

namespace Cli {

// The "project" argument (file or folder), the context's project, or the one in the working
// directory or a folder above it.
[[nodiscard]] Engine::Project OpenProject(const Context& context, const json& arguments);

// A file of the project from a path relative to its root ("Content/Scenes/Main.scene.json") or an
// absolute one. Throws when it lies outside the project (symlinks resolved).
[[nodiscard]] std::filesystem::path ProjectPath(const Engine::Project& project, const std::string& path);
// The same for files a command writes: below Content/ only.
[[nodiscard]] std::filesystem::path ContentPath(const Engine::Project& project, const std::string& path);

[[nodiscard]] json ReadJsonFile(const std::filesystem::path& file);
// Runs `check` on a temporary file with the new content in the same folder (relative paths in it
// work), then replaces `file`. When `check` throws, `file` keeps its content.
void WriteChecked(const std::filesystem::path& file, const std::string& text,
                  const std::function<void(const std::filesystem::path&)>& check);
// Loads `file` with the engine's reader of its type; throws with the reason. Unknown types: no check.
void CheckAsset(const std::filesystem::path& file);

// Paths in documents are stored relative to the document's folder; commands show and take them
// relative to the project ("Content/...").
[[nodiscard]] std::string ToProjectPath(const Engine::Project& project, const std::string& stored,
                                        const std::filesystem::path& document);
[[nodiscard]] std::string ToStoredPath(const Engine::Project& project, const std::string& path,
                                       const std::filesystem::path& document);

// Where `given` holds a value that `accepted` (what the engine made of it) does not: "a.b: 5 (the
// engine uses 1)". Numbers compare with a small tolerance; nulls (removals) are skipped.
void CompareAccepted(const json& given, const json& accepted, const std::string& path, std::vector<std::string>& problems);

template <class T>
T Argument(const json& arguments, const char* name, T fallback)
{
    const auto it = arguments.find(name);
    return it == arguments.end() || it->is_null() ? fallback : it->get<T>();
}

} // namespace Cli
