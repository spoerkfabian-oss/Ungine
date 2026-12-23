#include "ProjectFiles.h"

#include "Engine/Animation/AnimGraph.h"
#include "Engine/Assets/AssetPaths.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Particles/ParticleEffect.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptRegistry.h"

#include <algorithm>
#include <optional>
#include <cmath>
#include <fstream>
#include <iterator>

namespace Cli {

using namespace Engine;
namespace fs = std::filesystem;

namespace {

fs::path ProjectFileIn(const fs::path& directory)
{
    std::error_code       ec;
    std::vector<fs::path> found;
    for (const fs::directory_entry& e : fs::directory_iterator(directory, ec))
        if (e.path().extension() == Project::kExtension)
            found.push_back(e.path());
    if (found.size() > 1)
        throw CommandError("several projects in '" + PathToUtf8(directory) + "': name the .ungineproj file");
    return found.empty() ? fs::path() : found.front();
}

// Symlinks resolved as far as the path exists.
fs::path Resolved(const fs::path& path)
{
    std::error_code ec;
    const fs::path  absolute = fs::absolute(path, ec);
    fs::path        resolved = fs::weakly_canonical(absolute, ec);
    return (ec ? absolute : resolved).lexically_normal();
}

bool IsInside(const fs::path& path, const fs::path& directory)
{
    const fs::path relative = path.lexically_relative(directory);
    return !relative.empty() && *relative.begin() != "..";
}

std::string Generic(const fs::path& path) // '/' separated
{
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

} // namespace

Project OpenProject(const Context& context, const json& arguments)
{
    fs::path file = PathFromUtf8(Argument<std::string>(arguments, "project", {}));
    if (file.empty())
        file = context.project;
    std::error_code ec;
    if (file.empty()) {
        for (fs::path directory = fs::current_path(ec); file.empty(); directory = directory.parent_path()) {
            file = ProjectFileIn(directory);
            if (directory == directory.parent_path())
                break;
        }
        if (file.empty())
            throw CommandError("no project: name its .ungineproj file with \"project\"");
    } else if (fs::is_directory(file, ec)) {
        const fs::path directory = file;
        file                     = ProjectFileIn(directory);
        if (file.empty())
            throw CommandError("no .ungineproj file in '" + PathToUtf8(directory) + "'");
    }
    std::string            error;
    std::optional<Project> project = Project::Load(file, &error);
    if (!project)
        throw CommandError("cannot open the project: " + error);
    return std::move(*project);
}

fs::path ProjectPath(const Project& project, const std::string& path)
{
    if (path.empty())
        throw CommandError("an empty path");
    const fs::path given = PathFromUtf8(path);
    const fs::path root  = Resolved(project.Root());
    const fs::path full  = Resolved(given.is_absolute() ? given : root / given);
    if (!IsInside(full, root))
        throw CommandError("'" + path + "' is outside the project");
    return full;
}

fs::path ContentPath(const Project& project, const std::string& path)
{
    const fs::path full = ProjectPath(project, path);
    if (const fs::path content = Resolved(project.ContentDirectory()); full == content || !IsInside(full, content))
        throw CommandError("'" + path + "' is not below Content/");
    return full;
}

json ReadJsonFile(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        throw CommandError("cannot read '" + PathToUtf8(file) + "'");
    json value = json::parse(in, nullptr, false);
    if (value.is_discarded())
        throw CommandError("'" + PathToUtf8(file) + "' is not valid JSON");
    return value;
}

void WriteChecked(const fs::path& file, const std::string& text, const std::function<void(const fs::path&)>& check)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::string error;
    if (check) {
        const fs::path temporary = file.parent_path() / PathFromUtf8(".check-" + PathToUtf8(file.filename()));
        struct Remove {
            const fs::path& path;
            ~Remove()
            {
                std::error_code ignored;
                fs::remove(path, ignored);
            }
        } remove{temporary};
        if (!WriteFileAtomic(temporary, text, &error))
            throw std::runtime_error(error);
        check(temporary);
    }
    // A prefab that contains itself, also through others, only shows under its real name: take it back then.
    const bool               again  = check && file.extension() == ".uprefab";
    std::optional<std::string> before;
    if (again && fs::exists(file)) {
        std::ifstream in(file, std::ios::binary);
        before.emplace(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (in.bad())
            throw std::runtime_error("cannot read '" + PathToUtf8(file) + "'");
    }
    if (!WriteFileAtomic(file, text, &error))
        throw std::runtime_error(error);
    if (!again)
        return;
    try {
        check(file);
    } catch (...) {
        if (!before)
            fs::remove(file, ec);
        else if (!WriteFileAtomic(file, *before, &error))
            throw std::runtime_error("'" + PathToUtf8(file) + "' could not be restored: " + error);
        throw;
    }
}

void CheckAsset(const fs::path& file)
{
    std::string error;
    const auto  need = [&](bool ok) {
        if (!ok)
            throw CommandError(error.empty() ? "the engine cannot read it" : error);
    };
    const fs::path extension = file.extension();
    switch (StoredPathDocumentOf(file)) {
    case StoredPathDocument::Scene: {
        Scene scene;
        if (extension == ".uprefab") { // stricter: a scene keeps instances whose prefab is broken
            std::vector<ModelHandle> models;
            (void)InstantiatePrefab(scene, nullptr, file, NullEntity, Transform{}, models);
            return;
        }
        (void)LoadSceneFile(file, scene, nullptr);
        return;
    }
    case StoredPathDocument::Blueprint: (void)LoadScriptGraph(file); return;
    case StoredPathDocument::SoundCue: need(LoadSoundCue(file, &error).has_value()); return;
    case StoredPathDocument::ParticleEffect: need(LoadParticleEffect(file, &error).has_value()); return;
    case StoredPathDocument::AnimGraph: need(LoadAnimGraph(file, &error).has_value()); return;
    case StoredPathDocument::Material: need(LoadMaterialGraph(file, &error).has_value()); return;
    case StoredPathDocument::MaterialInstance: need(LoadMaterialInstance(file, &error).has_value()); return;
    default: break;
    }
    if (extension == ".uenum")
        (void)ScriptRegistry::LoadEnumFile(file);
    else if (extension == ".ustruct")
        (void)ScriptRegistry::LoadStructFile(file);
    else if (extension == ".uinterface")
        (void)ScriptRegistry::LoadInterfaceFile(file);
}

std::string ToProjectPath(const Project& project, const std::string& stored, const fs::path& document)
{
    const fs::path full = PathFromUtf8(ResolveStoredPath(stored, document.parent_path()));
    const fs::path root = Resolved(project.Root());
    return IsInside(full, root) ? Generic(full.lexically_relative(root)) : stored;
}

std::string ToStoredPath(const Project& project, const std::string& path, const fs::path& document)
{
    const fs::path file = ProjectPath(project, path);
    std::error_code ec;
    if (!fs::exists(file, ec))
        throw CommandError("there is no file '" + path + "' (paths are relative to the project folder)");
    return StoreRelativePath(PathToUtf8(file), document.parent_path());
}

void CompareAccepted(const json& given, const json& accepted, const std::string& path, std::vector<std::string>& problems)
{
    if (given.is_null())
        return;
    if (given.is_object() && accepted.is_object()) {
        for (const auto& [key, value] : given.items()) {
            if (value.is_null())
                continue;
            const std::string inner = path.empty() ? key : path + "." + key;
            if (const auto it = accepted.find(key); it != accepted.end())
                CompareAccepted(value, *it, inner, problems);
            else
                problems.push_back(inner + ": the engine does not know it");
        }
        return;
    }
    if (given.is_array() && accepted.is_array() && given.size() == accepted.size()) {
        for (std::size_t i = 0; i < given.size(); ++i)
            CompareAccepted(given[i], accepted[i], path + "[" + std::to_string(i) + "]", problems);
        return;
    }
    const bool same = given.is_number() && accepted.is_number()
                          ? std::abs(given.get<double>() - accepted.get<double>()) <=
                                1e-4 * std::max(1.0, std::abs(given.get<double>()))
                          : given == accepted;
    if (!same)
        problems.push_back(path + ": " + given.dump() + " (the engine would use " + accepted.dump() + ")");
}

} // namespace Cli
