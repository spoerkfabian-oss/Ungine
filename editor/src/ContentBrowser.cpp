#include "Editor/Editor.h"
#include "Editor/UiTheme.h"
#include "Engine/Terrain/TerrainData.h"
#include "Editor/AnimGraphEditor.h"
#include "Editor/BehaviorEditor.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Editor/ParticleEditor.h"
#include "Editor/MaterialEditor.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Particles/ParticleEffect.h"
#include "Editor/ScriptGraphEditor.h"
#include "Editor/FileDialog.h"
#include "Editor/History.h"
#include "Editor/ImGuiLayer.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/AssetPaths.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/Texture.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/Project.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Renderer/Gi.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptNodes.h"
#include "Engine/Script/ScriptRegistry.h"

#include <imgui.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <variant>
#include <system_error>

namespace Engine {

namespace fs = std::filesystem;

namespace {

constexpr const char* kContentPayload = "UNGINE_CONTENT"; // drag & drop: UTF-8 path

std::string Lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool EndsWith(const std::string& s, std::string_view suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// "Name.ext", "Name1.ext", ... not existing in `dir`.
fs::path UniquePath(const fs::path& dir, const std::string& stem, const std::string& extension)
{
    std::error_code ec;
    fs::path        path = dir / PathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(path, ec); ++i)
        path = dir / PathFromUtf8(stem + std::to_string(i) + extension);
    return path;
}

ImU32 KindColor(int kind)
{
    switch (kind) {
    case 0: return Ui::Rgb(214, 168, 86); // folder
    case 1: return Ui::Rgb(115, 217, 115); // scene
    case 2: return Ui::Rgb(102, 166, 255); // blueprint
    case 3: return Ui::Rgb(89, 191, 255); // prefab
    case 4: return Ui::Rgb(242, 140, 76); // model
    case 5: return Ui::Rgb(217, 115, 217); // texture
    case 6: return Ui::Rgb(89, 217, 217); // sound
    case 7: return Ui::Rgb(140, 217, 140); // enum / struct / interface
    case 8: return Ui::Rgb(204, 178, 128); // physics material
    case 9: return Ui::Rgb(76, 242, 178); // sound cue
    case 10: return Ui::Rgb(255, 140, 64); // particle effect
    case 11: return Ui::Rgb(242, 115, 153); // animation graph
    case 12: return Ui::Rgb(230, 105, 90); // behavior
    case 13: return Ui::Rgb(140, 191, 89); // terrain
    case 14: return Ui::Rgb(102, 217, 102); // material
    case 15: return Ui::Rgb(64, 166, 89); // material instance
    case 16: return Ui::Rgb(153, 153, 242); // material function
    default: return Ui::Rgb(166, 166, 166);
    }
}

// By ContentItem::Kind.
constexpr const char* kKindIcons[] = {Ui::Icon::Folder, Ui::Icon::Scene, Ui::Icon::Blueprint, Ui::Icon::Prefab, Ui::Icon::Model, Ui::Icon::Texture,
                                      Ui::Icon::Sound, Ui::Icon::Type, Ui::Icon::Physics, Ui::Icon::SoundCue, Ui::Icon::Particles,
                                      Ui::Icon::AnimGraph, Ui::Icon::Show, Ui::Icon::Terrain, Ui::Icon::Material, Ui::Icon::MaterialInstance,
                                      Ui::Icon::MaterialFunction, Ui::Icon::File};
constexpr const char* kKindNames[] = {"Folder", "Scene", "Blueprint", "Prefab", "Model", "Texture", "Sound", "Blueprint type", "Physics material",
                                      "Sound cue", "Particle effect", "Animation graph", "Behavior", "Terrain", "Material", "Material instance",
                                      "Material function", "File"};
static_assert(std::size(kKindIcons) == std::size(kKindNames));


// The label in at most two centered lines, cut with an ellipsis.
void DrawTileLabel(ImDrawList* draw, ImVec2 min, float width, const std::string& label, ImU32 color)
{
    const float line = ImGui::GetTextLineHeight();
    const auto  fits = [&](std::size_t first, std::size_t last) { return ImGui::CalcTextSize(label.data() + first, label.data() + last).x <= width; };
    // Whole UTF-8 characters only.
    const auto longest = [&](std::size_t first) {
        std::size_t end = first;
        for (std::size_t i = first; i < label.size();) {
            do
                ++i;
            while (i < label.size() && (static_cast<unsigned char>(label[i]) & 0xC0u) == 0x80u);
            if (!fits(first, i))
                break;
            end = i;
        }
        return std::max(end, std::min(first + 1, label.size()));
    };
    const auto text = [&](float y, const std::string& s) {
        draw->AddText(ImVec2(min.x + std::max((width - ImGui::CalcTextSize(s.c_str()).x) * 0.5f, 0.0f), y), color, s.c_str());
    };
    const std::size_t first = longest(0);
    text(min.y, label.substr(0, first));
    if (first == label.size())
        return;
    const std::size_t second = longest(first);
    std::string       rest   = label.substr(first, second - first);
    if (second < label.size()) {
        std::size_t cut = rest.size();
        while (cut > 0 && ImGui::CalcTextSize((rest.substr(0, cut) + "...").c_str()).x > width)
            do
                --cut;
            while (cut > 0 && (static_cast<unsigned char>(rest[cut]) & 0xC0u) == 0x80u);
        rest = rest.substr(0, cut) + "...";
    }
    text(min.y + line, rest);
}

bool IsTypeFile(const std::string& lowerName)
{
    return EndsWith(lowerName, ".uenum") || EndsWith(lowerName, ".ustruct") || EndsWith(lowerName, ".uinterface");
}

int UriHex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> DecodeUriPath(std::string_view uri)
{
    std::string decoded;
    decoded.reserve(uri.size());
    for (std::size_t i = 0; i < uri.size(); ++i) {
        if (uri[i] != '%') {
            decoded.push_back(uri[i]);
            continue;
        }
        if (i + 2 >= uri.size())
            return std::nullopt;
        const int hi = UriHex(uri[i + 1]), lo = UriHex(uri[i + 2]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        decoded.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
    }
    return decoded;
}

std::string EncodeUriPath(const fs::path& path)
{
    const std::u8string generic = path.generic_u8string();
    const std::string utf8(generic.begin(), generic.end());
    constexpr char digits[] = "0123456789ABCDEF";
    std::string encoded;
    for (const unsigned char c : utf8) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '.' || c == '-' || c == '_' || c == '~') {
            encoded.push_back(static_cast<char>(c));
        } else {
            encoded.push_back('%');
            encoded.push_back(digits[c >> 4]);
            encoded.push_back(digits[c & 0x0f]);
        }
    }
    return encoded;
}

std::optional<fs::path> RelocateReference(const std::string& reference, const fs::path& from,
                                          const fs::path& to, bool directory);

struct StoredReferenceFile {
    fs::path path{};
    fs::path temporary{};
    fs::path backup{};
    bool backedUp = false;
    bool installed = false;
};

std::string GenericUtf8(const fs::path& path)
{
    const std::u8string generic = path.generic_u8string();
    return {generic.begin(), generic.end()};
}

// `path` relative to `folder` when it is `folder` (".") or lies below it, compared lexically
// (both normalized); nullopt otherwise. The one containment check of content moves.
std::optional<fs::path> RelativeBelow(const fs::path& path, const fs::path& folder)
{
    fs::path relative = path.lexically_normal().lexically_relative(folder.lexically_normal());
    if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
        return std::nullopt;
    return relative;
}

// `file` is `folder` or lies below it (lexically).
bool InsideOrSame(const fs::path& file, const fs::path& folder)
{
    return RelativeBelow(file, folder).has_value();
}

// Where `file` (a path after the move from -> to) was before it.
fs::path LocationBeforeMove(const fs::path& file, const fs::path& from, const fs::path& to, bool directory)
{
    const fs::path normal = file.lexically_normal();
    if (!directory)
        return normal == to.lexically_normal() ? from.lexically_normal() : normal;
    const auto relative = RelativeBelow(normal, to);
    return relative ? (from / *relative).lexically_normal() : normal;
}

// The stored paths of one document (AssetPaths.h) after a move from -> to. ownerDirectory: the
// folder the document is in now; oldOwnerDirectory: the one it was in before (the same unless it
// moved along): its relative paths are rebased then, also those to files that stayed (D3).
// Project-relative paths (blueprint classes, asset pins) are resolved against projectRoot.
// Returns how many values changed.
std::size_t RewriteDocumentPaths(StoredPathDocument type, nlohmann::json& document, const fs::path& ownerDirectory,
                                 const fs::path& oldOwnerDirectory, const fs::path& from, const fs::path& to, bool directory,
                                 const fs::path& projectRoot)
{
    std::error_code ec;
    const fs::path  owner      = fs::absolute(ownerDirectory, ec).lexically_normal();
    const fs::path  oldOwner   = fs::absolute(oldOwnerDirectory, ec).lexically_normal();
    const fs::path  project    = fs::absolute(projectRoot, ec).lexically_normal();
    const bool      ownerMoved = owner != oldOwner;
    std::size_t     count      = 0;
    VisitDocumentPaths(type, document, [&](nlohmann::json& value, const StoredPathInfo& info) {
        nlohmann::json* stored = &value;
        if (info.kind == StoredPathKind::Model) { // a model reference: its "file"
            const auto file = value.find("file");
            if (file == value.end() || !file->is_string() || file->get_ref<const std::string&>().empty())
                return;
            stored = &*file;
        }
        const std::string source  = stored->get<std::string>();
        std::string       decoded = source;
        if (info.kind == StoredPathKind::Uri) {
            const auto uri = DecodeUriPath(source);
            if (!uri)
                return;
            decoded = *uri;
        }
        const bool     projectBased = info.base == StoredPathBase::Project;
        const bool     wasRelative  = PathFromUtf8(decoded).is_relative();
        const fs::path reference    = PathFromUtf8(ResolveStoredPath(decoded, projectBased ? project : oldOwner));
        const auto     relocated    = RelocateReference(PathToUtf8(reference), from, to, directory);
        if (!relocated && !(wasRelative && ownerMoved && !projectBased))
            return;
        const fs::path target = relocated ? *relocated : reference;
        std::string    replacement;
        if (wasRelative) {
            const fs::path relative = PathFromUtf8(StoreRelativePath(GenericUtf8(target), projectBased ? project : owner));
            if (relative.is_relative())
                replacement = info.kind == StoredPathKind::Uri ? EncodeUriPath(relative) : GenericUtf8(relative);
            else
                replacement = PathToUtf8(target); // another drive
        } else {
            replacement = PathToUtf8(target);
        }
        if (replacement == source)
            return;
        *stored = replacement;
        ++count;
    });
    return count;
}

bool RepairStoredReferences(const fs::path& contentRoot, const fs::path& from, const fs::path& to,
                            bool directory, std::size_t& repaired, std::string& error)
{
    const std::size_t repairedBefore = repaired;
    std::vector<StoredReferenceFile> changed;
    const auto removePreparedFiles = [&] {
        for (const StoredReferenceFile& plan : changed) {
            std::error_code removeError;
            fs::remove(plan.temporary, removeError);
        }
    };
    std::error_code ec;
    for (fs::recursive_directory_iterator it(contentRoot, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        const StoredPathDocument type = StoredPathDocumentOf(it->path());
        if (type == StoredPathDocument::None)
            continue;

        std::ifstream input(it->path(), std::ios::binary);
        if (!input) {
            error = "Cannot inspect references in " + PathToUtf8(it->path());
            continue;
        }
        nlohmann::json         document;
        std::vector<std::byte> terrainFile; // terrains: the whole binary file; only its JSON settings change
        if (type == StoredPathDocument::Terrain) {
            const std::string bytes(std::istreambuf_iterator<char>(input), {});
            terrainFile.resize(bytes.size());
            if (!bytes.empty())
                std::memcpy(terrainFile.data(), bytes.data(), bytes.size());
            const auto settings = TerrainFileSettings(terrainFile);
            if (settings)
                document = nlohmann::json::parse(*settings, nullptr, false);
            if (!settings || document.is_discarded()) {
                error = "Skipped invalid terrain file while repairing references: " + PathToUtf8(it->path());
                continue;
            }
        } else {
            try {
                input >> document;
            } catch (const std::exception&) {
                error = "Skipped invalid JSON file while repairing references: " + PathToUtf8(it->path());
                continue;
            }
        }
        // Files that moved along (the file itself, or one below a moved folder) rebase their own
        // relative paths from where they were.
        const fs::path    oldOwner    = LocationBeforeMove(it->path(), from, to, directory).parent_path();
        const std::size_t fileChanges = RewriteDocumentPaths(type, document, it->path().parent_path(), oldOwner, from, to, directory,
                                                             contentRoot.parent_path()); // class paths in blueprints are relative to the project
        if (fileChanges == 0)
            continue;

        StoredReferenceFile plan{.path = it->path()};
        plan.temporary = plan.path;
        plan.temporary += ".reference.tmp";
        plan.backup = plan.path;
        plan.backup += ".reference.bak";
        const bool tempExists = fs::exists(plan.temporary, ec);
        const bool backupExists = !ec && fs::exists(plan.backup, ec);
        if (ec || tempExists || backupExists) {
            error = "A reference-repair temporary file already exists beside " + PathToUtf8(plan.path);
            removePreparedFiles();
            return false;
        }
        std::ofstream output(plan.temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "Cannot prepare reference update for " + PathToUtf8(plan.path);
            removePreparedFiles();
            return false;
        }
        if (type == StoredPathDocument::Terrain) {
            const auto bytes = ReplaceTerrainFileSettings(terrainFile, document.dump()); // compact, like SaveTerrain
            if (bytes)
                output.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
            else
                output.setstate(std::ios::failbit);
        } else {
            output << document.dump(2) << '\n';
        }
        output.close();
        if (!output) {
            error = "Cannot write reference update for " + PathToUtf8(plan.path);
            std::error_code removeError;
            fs::remove(plan.temporary, removeError);
            removePreparedFiles();
            return false;
        }
        repaired += fileChanges;
        changed.push_back(std::move(plan));
    }
    if (ec) {
        error = "Cannot scan Content for reference updates: " + ec.message();
        removePreparedFiles();
        return false;
    }

    bool failed = false;
    for (StoredReferenceFile& plan : changed) {
        fs::rename(plan.path, plan.backup, ec);
        if (!ec)
            plan.backedUp = true;
        if (!ec) {
            fs::rename(plan.temporary, plan.path, ec);
            if (!ec)
                plan.installed = true;
        }
        if (ec) {
            error = "Cannot commit reference update for " + PathToUtf8(plan.path) + ": " + ec.message();
            failed = true;
            break;
        }
    }

    if (failed) {
        for (auto it = changed.rbegin(); it != changed.rend(); ++it) {
            std::error_code rollbackError;
            if (it->installed)
                fs::remove(it->path, rollbackError);
            rollbackError.clear();
            if (it->backedUp)
                fs::rename(it->backup, it->path, rollbackError);
            rollbackError.clear();
            fs::remove(it->temporary, rollbackError);
        }
        repaired = repairedBefore;
        return false;
    }
    for (StoredReferenceFile& plan : changed)
        fs::remove(plan.backup, ec);
    return true;
}

std::optional<fs::path> RelocateReference(const std::string& reference, const fs::path& from,
                                          const fs::path& to, bool directory)
{
    if (reference.empty())
        return std::nullopt;
    std::error_code ec;
    // Compared like the AssetManager stores paths (weakly_canonical): a project opened through a
    // short 8.3 name (Windows temp folders) or a symlink still matches the loaded models' files.
    const auto canonical = [&ec](const fs::path& p) {
        const fs::path absolutePath = fs::absolute(p, ec);
        if (ec)
            return fs::path{};
        const fs::path resolved = fs::weakly_canonical(absolutePath, ec);
        return (ec ? absolutePath : resolved).lexically_normal();
    };
    fs::path path = canonical(PathFromUtf8(reference));
    if (path.empty())
        return std::nullopt;
    const fs::path absolute = canonical(from);
    if (absolute.empty())
        return std::nullopt;
#ifdef _WIN32
    const bool samePath = Lower(PathToUtf8(path)) == Lower(PathToUtf8(absolute));
#else
    const bool samePath = path == absolute;
#endif
    if (samePath) {
        const fs::path relocated = fs::absolute(to, ec).lexically_normal();
        return ec ? std::nullopt : std::optional<fs::path>(relocated);
    }
    if (!directory)
        return std::nullopt;
    const auto relative = RelativeBelow(path, absolute);
    if (!relative)
        return std::nullopt;
    return (to / *relative).lexically_normal();
}

struct TrashMove {
    fs::path from, to; // content file, its place in Saved/Trash
};

} // namespace

// Rename; only when source and target are on different volumes copy + remove. Any other rename
// error leaves both untouched. A remove that fails half way puts the removed part back from the
// complete copy (then drops the copy); ec reports the failure either way.
bool MoveContentPath(const fs::path& from, const fs::path& to, std::error_code& ec)
{
    // Never onto an existing item: a rename could replace it, and the copy fallback below would
    // merge into it and then remove it on failure.
    if (fs::exists(to, ec) || ec) {
        if (!ec)
            ec = std::make_error_code(std::errc::file_exists);
        return false;
    }
    fs::create_directories(to.parent_path(), ec);
    if (ec)
        return false;
    fs::rename(from, to, ec);
    if (!ec)
        return true;
    if (ec != std::errc::cross_device_link)
        return false;
    ec.clear();
    fs::copy(from, to, fs::copy_options::recursive, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove_all(to, ignored);
        return false;
    }
    fs::remove_all(from, ec);
    if (!ec)
        return true;
    const std::error_code removeError = ec;
    std::error_code       restoreError;
    fs::copy(to, from, fs::copy_options::recursive | fs::copy_options::skip_existing, restoreError);
    if (!restoreError)
        fs::remove_all(to, restoreError);
    if (restoreError)
        ENGINE_ERROR("Moving '{}' failed half way ({}); the complete copy is kept at '{}'", PathToUtf8(from), removeError.message(),
                     PathToUtf8(to));
    ec = removeError;
    return false;
}


fs::path Editor::ContentRoot() const
{
    std::error_code ec;
    if (m_Ctx.project) {
        const fs::path content = m_Ctx.project->ContentDirectory();
        if (fs::is_directory(content, ec))
            return content;
    }
    return fs::current_path(ec);
}

bool Editor::SaveAll()
{
    PROFILE_ZONE("Save all");
    bool ok = true;
    if (!m_ScenePath.empty() && m_PlayState == PlayState::Edit)
        ok = SaveScene(m_ScenePath) && ok;
    ok = m_Graphs->SaveAll() && ok;
    ok = SaveTerrains() && ok;
    if (m_ParticleEditor->Dirty())
        ok = m_ParticleEditor->Save() && ok;
    if (m_AnimGraphEditor->Dirty())
        ok = m_AnimGraphEditor->Save() && ok;
    if (m_BehaviorEditor->Dirty())
        ok = m_BehaviorEditor->Save() && ok;
    if (m_MaterialEditor->Dirty())
        ok = m_MaterialEditor->Save() && ok;
    if (m_BlueprintType.Dirty())
        ok = SaveBlueprintType() && ok;
    if (m_PhysicsMaterial.Dirty())
        ok = SavePhysicsMaterialWindow() && ok;
    if (m_SoundCue.Dirty())
        ok = SaveSoundCueWindow() && ok;
    if (m_Ctx.project && m_ProjectDirty) {
        std::string error;
        if (m_Ctx.project->Save(&error))
            m_ProjectDirty = false;
        else
            ok = false;
    }
    if (ok)
        m_Status = "Saved all";
    return ok;
}

std::vector<fs::path> Editor::UnsavedFiles() const
{
    std::vector<fs::path> files;
    if (HasUnsavedChanges())
        files.push_back(m_ScenePath);
    for (std::size_t i = 0; i < m_Graphs->Count(); ++i)
        if (m_Graphs->DocumentDirty(i))
            files.push_back(m_Graphs->DocumentPath(i));
    const auto window = [&](const auto& w) {
        if (w.Dirty())
            files.push_back(w.File());
    };
    window(*m_ParticleEditor);
    window(*m_AnimGraphEditor);
    window(*m_BehaviorEditor);
    window(*m_MaterialEditor);
    window(m_BlueprintType);
    window(m_PhysicsMaterial);
    window(m_SoundCue);
    if (m_Ctx.project && m_ProjectDirty)
        files.push_back(m_Ctx.project->File());
    // Also when the scene counts as saved, but writing the terrain failed.
    m_Ctx.scene.GetRegistry().ViewOf<Terrain>().Each([&](Entity, const Terrain& t) {
        if (TerrainStore::Instance().Dirty(t.data))
            files.push_back(PathFromUtf8(t.data));
    });
    return files;
}

bool Editor::AnythingUnsaved() const { return !UnsavedFiles().empty(); }

bool Editor::ConfirmQuit()
{
    if (m_QuitConfirmed || !AnythingUnsaved()) {
        if (m_Backup)
            m_Backup->Clear(); // the user decided: nothing to restore at the next start
        return true;
    }
    m_AskQuit = true;
    return false;
}

bool Editor::BuildAndRun()
{
    PROFILE_ZONE("Build & Run");
    if (!m_Ctx.project)
        return false;
    if (m_PlayState != PlayState::Edit)
        Stop();
    SaveAll();
    Project& project = *m_Ctx.project;
    if (project.settings.startScene.empty() && !m_ScenePath.empty()) { // first run: the open scene starts
        project.settings.startScene = project.Relative(m_ScenePath);
        (void)project.Save();
    }
    if (project.settings.startScene.empty()) {
        m_Status = "Save the scene first (it becomes the start scene)";
        return false;
    }
    const fs::path player = SiblingExecutable("UnginePlayer");
    std::error_code ec;
    if (!fs::exists(player, ec)) {
        m_Status = "UnginePlayer not found next to the editor";
        ENGINE_ERROR("Build & Run: '{}' not found", PathToUtf8(player));
        return false;
    }
    const bool started = LaunchProcess(player, {PathToUtf8(project.File())}, project.Root());
    m_Status           = started ? "Running " + project.settings.name : "Could not start the player (see log)";
    return started;
}

bool Editor::PackageProject(const fs::path& outputDirectory)
{
    if (!StartPackaging(outputDirectory))
        return false;
    while (!m_PackageDone.load(std::memory_order_acquire))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    UpdatePackaging();
    return m_PackageOk;
}

bool Editor::StartPackaging(const fs::path& outputDirectory, bool patch, const std::string& dlc)
{
    if (!m_Ctx.project)
        return false;
    if (m_PackageWorker.joinable()) {
        m_Status = "Packaging is already running";
        return false;
    }
    SaveAll(); // the worker reads the files, not the editor's state
    m_PackageOutput = outputDirectory;
    m_PackageIsPatch = patch;
    m_PackagingReport = std::make_unique<CookReport>();
    m_PackageError.clear();
    m_PackageOk = false;
    m_PackageDone.store(false, std::memory_order_relaxed);
    m_PackageCancel.store(false, std::memory_order_relaxed);
    m_PackageProgress.store(0.0f, std::memory_order_relaxed);
    {
        std::scoped_lock lock(m_PackageStepMutex);
        m_PackageStep = "Starting";
    }
    m_Status = "Packaging " + m_Ctx.project->settings.name + "...";
    m_PackageWorker = std::jthread([this, project = *m_Ctx.project, player = SiblingExecutable("UnginePlayer"),
                                    outputDirectory, patch, dlc, report = m_PackagingReport.get()] {
        NameProfiledThread("Package");
        PackageOptions callbacks;
        callbacks.progress = [this](float value, const std::string& step) {
            m_PackageProgress.store(value, std::memory_order_relaxed);
            std::scoped_lock lock(m_PackageStepMutex);
            m_PackageStep = step;
        };
        callbacks.cancelled = [this] { return m_PackageCancel.load(std::memory_order_relaxed); };
        std::string error;
        bool        ok = false;
        try {
            if (patch) {
                std::filesystem::path file;
                ok = Engine::PackagePatch(project, outputDirectory, &error, report, &callbacks, &file);
                if (ok && file.empty())
                    report->warnings.insert(report->warnings.begin(), "No changes since the last build: no patch was written");
            } else if (!dlc.empty())
                ok = Engine::PackageDlc(project, dlc, outputDirectory, &error, report, &callbacks);
            else
                ok = Engine::PackageProject(project, player, outputDirectory, &error, report, &callbacks);
        } catch (const std::exception& e) {
            error = e.what();
        }
        m_PackageOk    = ok;
        m_PackageError = std::move(error);
        m_PackageDone.store(true, std::memory_order_release);
    });
    return true;
}

void Editor::UpdatePackaging()
{
    if (!m_PackageWorker.joinable() || !m_PackageDone.load(std::memory_order_acquire))
        return;
    m_PackageWorker.join();
    m_PackageReport     = std::move(m_PackagingReport);
    m_ShowPackageReport = true;
    if (!m_PackageOk) {
        ENGINE_ERROR("Package: {}", m_PackageError);
        if (std::ranges::find(m_PackageReport->errors, m_PackageError) == m_PackageReport->errors.end())
            m_PackageReport->errors.push_back(m_PackageError);
        m_Status = m_PackageCancel.load(std::memory_order_relaxed) ? "Packaging cancelled" : "Packaging failed (see Package report)";
        return;
    }
    m_Status = (m_PackageIsPatch ? "Patched " : "Packaged into ") + PathToUtf8(m_PackageOutput);
}

void Editor::DrawPackagingProgress()
{
    if (!m_PackageWorker.joinable())
        return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(Ui::WindowSize(420.0f, 0.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Packaging", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        std::string step;
        {
            std::scoped_lock lock(m_PackageStepMutex);
            step = m_PackageStep;
        }
        ImGui::Text("Packaging %s into %s", m_Ctx.project ? m_Ctx.project->settings.name.c_str() : "",
                    PathToUtf8(m_PackageOutput).c_str());
        ImGui::ProgressBar(PackagingProgress(), ImVec2(-1.0f, 0.0f));
        ImGui::TextUnformatted(step.c_str());
        const bool cancelling = m_PackageCancel.load(std::memory_order_relaxed);
        ImGui::BeginDisabled(cancelling);
        if (ImGui::Button(cancelling ? "Cancelling..." : "Cancel"))
            CancelPackaging();
        ImGui::EndDisabled();
    }
    ImGui::End();
}

void Editor::DrawPackageReport()
{
    if (!m_PackageReport) {
        m_ShowPackageReport = false;
        return;
    }
    Ui::PlaceWindow(Ui::WindowSize(560.0f, 420.0f));
    if (!ImGui::Begin("Package report", &m_ShowPackageReport)) {
        ImGui::End();
        return;
    }
    const CookReport& r = *m_PackageReport;
    if (r.Ok())
        ImGui::TextColored(Ui::Readable(ImVec4(0.4f, 0.9f, 0.4f, 1.0f)), "Packaged into %s", PathToUtf8(m_PackageOutput).c_str());
    else
        ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.4f, 0.3f, 1.0f)), "Packaging failed");
    ImGui::Text("%u raw files (%.2f MB), %u replaced by cooked models", r.rawFiles, r.rawBytes / 1048576.0, r.replacedFiles);
    ImGui::Text("%u models, %u textures cooked (%.2f MB); pak %.2f MB in %.1f s", r.cookedModels, r.cookedTextures,
                r.cookedBytes / 1048576.0, r.pakBytes / 1048576.0, r.seconds);
    if (r.Ok() && ImGui::Button("Show folder"))
        OpenInFileBrowser(m_PackageOutput);
    const auto list = [](const char* title, const std::vector<std::string>& lines, const ImVec4& color) {
        if (lines.empty() || !Ui::Header(std::format("{} ({})", title, lines.size()).c_str(), ImGuiTreeNodeFlags_DefaultOpen))
            return;
        for (const std::string& line : lines)
            ImGui::TextColored(Ui::Readable(color), "%s", line.c_str());
    };
    list("Errors", r.errors, ImVec4(1.0f, 0.4f, 0.3f, 1.0f));
    list("Warnings", r.warnings, ImVec4(1.0f, 0.8f, 0.3f, 1.0f));
    if (!r.entries.empty() && Ui::Header(std::format("Pak entries ({})", r.entries.size()).c_str()) &&
        ImGui::BeginTable("##pak", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, ImVec2(0.0f, 240.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Entry");
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, Ui::Px(60.0f));
        ImGui::TableSetupColumn("KB", ImGuiTableColumnFlags_WidthFixed, Ui::Px(70.0f));
        ImGui::TableHeadersRow();
        for (const CookReport::Entry& e : r.entries) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.path.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.kind.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.1f", e.bytes / 1024.0);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

namespace {

fs::path NormalFile(const fs::path& file)
{
    std::error_code ec;
    return fs::absolute(file, ec).lexically_normal();
}

// Whether a small asset window may load `file`: it holds one document at a time and keeps the edits
// (false: already open with unsaved changes, or another file has them; `status` says so).
template <class Document>
bool CanOpenIn(const Document& document, const fs::path& file, std::string& status)
{
    if (!document.Dirty())
        return true;
    if (document.File() != NormalFile(file))
        status = "Save or revert " + PathToUtf8(document.File().filename()) + " first";
    return false;
}

// End of a small asset window: undo / redo buttons, the undo step of finished edits and the
// shortcuts of the focused window. Returns whether it has the keyboard focus.
template <class Document, class Save>
bool FinishAssetWindow(Document& document, const Save& save)
{
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ImGui::IsAnyItemActive())
        return focused;
    document.Commit();
    const ImGuiIO& io = ImGui::GetIO();
    if (focused && !io.WantTextInput) {
        if (Keys::Pressed(Keys::Command::Undo))
            (void)document.Undo();
        if (Keys::Pressed(Keys::Command::Redo))
            (void)document.Redo();
        if (Keys::Pressed(Keys::Command::Save) && document.Dirty())
            (void)save();
    }
    return focused;
}

template <class Document>
void UndoRedoButtons(Document& document)
{
    ImGui::BeginDisabled(!document.CanUndo());
    if (ImGui::Button("Undo"))
        (void)document.Undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!document.CanRedo());
    if (ImGui::Button("Redo"))
        (void)document.Redo();
    ImGui::EndDisabled();
}

} // namespace

void Editor::OpenAsset(const fs::path& file)
{
    const std::string name = Lower(PathToUtf8(file.filename()));
    if (EndsWith(name, ".scene.json") || (EndsWith(name, ".json") && file.parent_path().filename() == "Scenes")) {
        RequestSceneChange([this, file] { OpenScene(file); });
    } else if (EndsWith(name, ".ugraph")) {
        if (m_Graphs->Open(file)) {
            m_ShowBlueprint = true;
            m_Graphs->Focus();
        } else {
            m_Status = "Cannot open blueprint (see log)";
        }
    } else if (IsTypeFile(name)) {
        OpenTypeFile(file);
    } else if (EndsWith(name, std::string(kPhysicsMaterialExtension))) {
        std::string error;
        if (!CanOpenIn(m_PhysicsMaterial, file, m_Status)) {
            m_ShowPhysicsMaterial = true;
        } else if (const auto material = LoadPhysicsMaterial(file, &error)) {
            m_PhysicsMaterial.Open(NormalFile(file), *material);
            m_ShowPhysicsMaterial = true;
        } else {
            m_Status = error;
        }
    } else if (IsParticleEffectFile(file)) {
        std::error_code ec;
        const fs::path  absolute = fs::absolute(file, ec).lexically_normal();
        if (m_ParticleEditor->Dirty() && m_ParticleEditor->File() != absolute) // one effect at a time: keep the edits
            m_Status = "Save or revert " + PathToUtf8(m_ParticleEditor->File().filename()) + " first";
        else if (!m_ParticleEditor->IsOpen() || m_ParticleEditor->File() != absolute)
            m_ParticleEditor->Open(absolute);
        ImGui::SetWindowFocus("###particleeditor");
    } else if (IsMaterialFile(file) || IsMaterialInstanceFile(file) || IsMaterialFunctionFile(file)) {
        std::error_code ec;
        const fs::path  absolute = fs::absolute(file, ec).lexically_normal();
        if (m_MaterialEditor->Dirty() && m_MaterialEditor->File() != absolute) // one material at a time: keep the edits
            m_Status = "Save or revert " + PathToUtf8(m_MaterialEditor->File().filename()) + " first";
        else if (!m_MaterialEditor->IsOpen() || m_MaterialEditor->File() != absolute)
            m_MaterialEditor->Open(absolute);
        ImGui::SetWindowFocus("###materialeditor");
    } else if (IsAnimGraphFile(file)) {
        std::error_code ec;
        const fs::path  absolute = fs::absolute(file, ec).lexically_normal();
        if (m_AnimGraphEditor->Dirty() && m_AnimGraphEditor->File() != absolute) // one graph at a time: keep the edits
            m_Status = "Save or revert " + PathToUtf8(m_AnimGraphEditor->File().filename()) + " first";
        else if (!m_AnimGraphEditor->IsOpen() || m_AnimGraphEditor->File() != absolute)
            m_AnimGraphEditor->Open(absolute);
        ImGui::SetWindowFocus("###animgrapheditor");
    } else if (IsBehaviorTreeFile(file)) {
        const fs::path absolute = NormalFile(file);
        std::string    error;
        if (m_BehaviorEditor->Dirty() && m_BehaviorEditor->File() != absolute) // one at a time: keep the edits
            m_Status = "Save or revert " + PathToUtf8(m_BehaviorEditor->File().filename()) + " first";
        else if ((!m_BehaviorEditor->IsOpen() || m_BehaviorEditor->File() != absolute) && !m_BehaviorEditor->Open(absolute, &error))
            m_Status = error;
        ImGui::SetWindowFocus("###behavioreditor");
    } else if (IsSoundCueFile(file)) {
        std::string error;
        if (!CanOpenIn(m_SoundCue, file, m_Status)) {
            m_ShowSoundCue = true;
        } else if (const auto cue = LoadSoundCue(file, &error)) {
            m_SoundCue.Open(NormalFile(file), *cue);
            m_ShowSoundCue = true;
        } else {
            m_Status = error;
        }
    } else if (EndsWith(name, kTerrainExtension)) { // double-click: placed centered under the camera
        if (m_PlayState == PlayState::Edit) {
            const glm::vec3 at = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
            (void)PlaceTerrain(file, glm::vec3(at.x, 0.0f, at.z));
        } else {
            m_Status = "Stop playing to place terrains";
        }
    } else if (EndsWith(name, ".uprefab")) { // double-click: an instance in front of the camera
        if (m_PlayState == PlayState::Edit)
            PlacePrefab(file, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
        else
            m_Status = "Stop playing to place prefabs";
    } else if (EndsWith(name, ".glb") || EndsWith(name, ".gltf")) {
        const ModelHandle handle = m_Ctx.assets.LoadModel(file);
        m_Ctx.modelRefs.push_back(handle);
        m_PendingInstances.emplace_back(handle, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
        m_Status = "Loading " + PathToUtf8(file.filename());
    } else if (IsSoundFile(file) && m_Ctx.audio) { // double-click: listen
        if (m_Ctx.audio->Previewing()) {
            m_Ctx.audio->StopPreview();
        } else {
            m_Ctx.audio->Preview(file);
            m_Status = "Preview " + PathToUtf8(file.filename());
        }
    }
}

void Editor::UpdatePendingInstances()
{
    std::erase_if(m_PendingInstances, [&](const std::pair<ModelHandle, glm::vec3>& pending) {
        const auto [handle, position] = pending;
        switch (m_Ctx.assets.State(handle)) {
        case AssetState::Ready: {
            const Model* model = m_Ctx.assets.Get(handle);
            if (!model)
                return true;
            const Entity root                = InstantiateModel(m_Ctx.scene, handle, *model);
            m_Ctx.scene.EditTransform(root).position = position;
            const Entity roots[] = {root};
            PushCreated("Instantiate " + model->name, roots);
            Select(root);
            m_Status = "Placed " + model->name;
            return true;
        }
        case AssetState::Failed:
        case AssetState::Invalid: m_Status = "Model failed to load (see log)"; return true;
        default: return false;
        }
    });
}

void Editor::RefreshContent()
{
    std::error_code ec;
    const fs::path  root = ContentRoot();
    if (m_ContentDir.empty() || !fs::is_directory(m_ContentDir, ec) ||
        fs::relative(m_ContentDir, root, ec).native().starts_with(fs::path("..").native()))
        m_ContentDir = root;
    m_ContentItems.clear();
    for (fs::directory_iterator it(m_ContentDir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        const fs::path&   path  = it->path();
        const std::string label = PathToUtf8(path.filename());
        const std::string lower = Lower(label);
        if (label.starts_with('.') || EndsWith(lower, ".tmp") || EndsWith(lower, ".unav") || EndsWith(lower, ".ugi")) // .unav, .ugi: a scene's baked navmesh and light
            continue;
        ContentItem item{path, label, ContentItem::Kind::Other};
        std::error_code typeError;
        if (it->is_directory(typeError))
            item.kind = ContentItem::Kind::Folder;
        else if (EndsWith(lower, ".scene.json") || (EndsWith(lower, ".json") && m_ContentDir.filename() == "Scenes"))
            item.kind = ContentItem::Kind::Scene;
        else if (EndsWith(lower, ".ugraph"))
            item.kind = ContentItem::Kind::Blueprint;
        else if (EndsWith(lower, ".uprefab"))
            item.kind = ContentItem::Kind::Prefab;
        else if (EndsWith(lower, ".glb") || EndsWith(lower, ".gltf"))
            item.kind = ContentItem::Kind::Model;
        else if (EndsWith(lower, ".png") || EndsWith(lower, ".jpg") || EndsWith(lower, ".jpeg") || EndsWith(lower, ".ktx2"))
            item.kind = ContentItem::Kind::Texture;
        else if (IsSoundFile(path))
            item.kind = ContentItem::Kind::Sound;
        else if (IsTypeFile(lower))
            item.kind = ContentItem::Kind::Type;
        else if (EndsWith(lower, std::string(kPhysicsMaterialExtension)))
            item.kind = ContentItem::Kind::PhysicsMaterial;
        else if (IsSoundCueFile(path))
            item.kind = ContentItem::Kind::SoundCue;
        else if (IsParticleEffectFile(path))
            item.kind = ContentItem::Kind::ParticleEffect;
        else if (IsAnimGraphFile(path))
            item.kind = ContentItem::Kind::AnimGraph;
        else if (IsBehaviorTreeFile(path))
            item.kind = ContentItem::Kind::Behavior;
        else if (EndsWith(lower, kTerrainExtension))
            item.kind = ContentItem::Kind::Terrain;
        else if (IsMaterialFile(path))
            item.kind = ContentItem::Kind::Material;
        else if (IsMaterialInstanceFile(path))
            item.kind = ContentItem::Kind::MaterialInstance;
        else if (IsMaterialFunctionFile(path))
            item.kind = ContentItem::Kind::MaterialFunction;
        m_ContentItems.push_back(std::move(item));
    }
    std::ranges::sort(m_ContentItems, [](const ContentItem& a, const ContentItem& b) {
        return a.kind != b.kind ? a.kind < b.kind : Lower(a.label) < Lower(b.label);
    });
    m_ContentScanTime = ImGui::GetTime();
}

void Editor::ReleaseContentPreview()
{
    if (m_ContentPreviewTexture && m_ImGui) {
        m_ImGui->RemoveTexture(m_ContentPreviewTexture);
        m_ContentPreviewTexture = 0;
    }
    if (m_ContentPreviewHandle) {
        m_Ctx.assets.Release(m_ContentPreviewHandle);
        m_ContentPreviewHandle = {};
    }
    if (m_ContentPreviewModel) {
        m_Ctx.assets.Release(m_ContentPreviewModel);
        m_ContentPreviewModel = {};
    }
    if (m_ContentPreviewSound) {
        m_Ctx.assets.Release(m_ContentPreviewSound);
        m_ContentPreviewSound = {};
    }
    m_ContentPreviewWaveform.clear();
    m_ContentPreviewWaveformReady = false;
    m_ContentPreviewRevision = 0;
}

void Editor::SelectContentFile(const fs::path& file)
{
    if (m_ContentSelected == file)
        return;
    ReleaseContentPreview();
    m_ContentSelected = file;
    const std::string lower = Lower(PathToUtf8(file.filename()));
    if (EndsWith(lower, ".png") || EndsWith(lower, ".jpg") || EndsWith(lower, ".jpeg") ||
        EndsWith(lower, ".ktx2"))
        m_ContentPreviewHandle = m_Ctx.assets.LoadTexture(file, m_TextureImportKind);
    else if (EndsWith(lower, ".glb") || EndsWith(lower, ".gltf"))
        m_ContentPreviewModel = m_Ctx.assets.LoadModel(file);
    else if (IsSoundFile(file))
        m_ContentPreviewSound = m_Ctx.assets.LoadSound(file);
}

void Editor::ImportContentFile(const fs::path& source)
{
    if (m_ImportWorker.joinable()) {
        if (!m_ImportDone.load(std::memory_order_acquire)) {
            m_Status = "An import is already in progress";
            return;
        }
        m_ImportWorker.join();
    }
    std::error_code ec;
    if (m_ImportTargetDir.empty() || !fs::is_directory(m_ImportTargetDir, ec)) {
        m_Status = "Import target folder no longer exists";
        return;
    }
    const fs::path targetRoot = fs::weakly_canonical(ContentRoot(), ec);
    if (ec) {
        m_Status = "Cannot resolve the project's Content folder: " + ec.message();
        return;
    }
    const fs::path targetDir = fs::weakly_canonical(m_ImportTargetDir, ec);
    if (ec) {
        m_Status = "Cannot resolve the import target folder: " + ec.message();
        return;
    }
    if (!InsideOrSame(targetDir, targetRoot)) {
        m_Status = "Import target must be inside the project's Content folder";
        return;
    }
    if (!fs::is_regular_file(source, ec)) {
        m_Status = "Import source is not a regular file";
        return;
    }
    const std::string extension = Lower(PathToUtf8(source.extension()));
    const bool gltfBundle = extension == ".gltf";
    fs::path target = m_ImportTargetDir / source.filename();
    if (!gltfBundle && fs::exists(target, ec) && fs::equivalent(source, target, ec)) {
        m_Status = "File is already in this Content folder";
        return;
    }
    ec.clear();
    fs::path bundleRoot;
    if (gltfBundle) {
        bundleRoot = m_ImportTargetDir / source.stem();
        for (std::uint32_t suffix = 1; fs::exists(bundleRoot, ec); ++suffix) {
            bundleRoot = m_ImportTargetDir / PathFromUtf8(PathToUtf8(source.stem()) + std::to_string(suffix));
            if (ec || suffix == std::numeric_limits<std::uint32_t>::max()) {
                m_Status = "Cannot choose a unique import folder";
                return;
            }
        }
        target = bundleRoot / source.filename();
    } else {
        for (std::uint32_t suffix = 1; fs::exists(target, ec); ++suffix) {
            target = m_ImportTargetDir / PathFromUtf8(PathToUtf8(source.stem()) + std::to_string(suffix) +
                                                      PathToUtf8(source.extension()));
            if (ec || suffix == std::numeric_limits<std::uint32_t>::max()) {
                m_Status = "Cannot choose a unique import filename";
                return;
            }
        }
    }

    struct CopyItem { fs::path source; fs::path target; std::uintmax_t size = 0; };
    std::vector<CopyItem> copies{{source, target}};
    if (gltfBundle) {
        nlohmann::json gltf;
        std::ifstream input(source, std::ios::binary);
        if (!input) {
            m_Status = "Cannot open glTF import manifest";
            return;
        }
        try {
            input >> gltf;
        } catch (const std::exception& exception) {
            m_Status = "Cannot read glTF import manifest: " + std::string(exception.what());
            return;
        }
        std::unordered_map<std::string, fs::path> dependencies;
        for (const char* section : {"buffers", "images"}) {
            if (!gltf.contains(section) || !gltf[section].is_array())
                continue;
            for (const nlohmann::json& entry : gltf[section]) {
                if (!entry.is_object() || !entry.contains("uri") || !entry["uri"].is_string())
                    continue;
                const std::string uri = entry["uri"].get<std::string>();
                if (uri.starts_with("data:"))
                    continue;
                const auto decoded = DecodeUriPath(uri);
                if (!decoded || decoded->empty() || decoded->find(':') != std::string::npos ||
                    decoded->find('\\') != std::string::npos) {
                    m_Status = "Unsupported or invalid external glTF URI: " + uri;
                    return;
                }
                const fs::path relativePath = PathFromUtf8(*decoded).lexically_normal();
                if (relativePath.is_absolute() || *relativePath.begin() == "..") {
                    m_Status = "glTF dependency escapes its source folder: " + uri;
                    return;
                }
                const fs::path dependency = (source.parent_path() / relativePath).lexically_normal();
                if (!fs::is_regular_file(dependency, ec) || ec) {
                    m_Status = "glTF dependency is missing: " + PathToUtf8(dependency);
                    return;
                }
                dependencies.emplace(uri, relativePath);
            }
        }
        std::unordered_map<std::string, fs::path> uniqueSources;
        for (const auto& [uri, relativePath] : dependencies) {
            const fs::path dependency = (source.parent_path() / relativePath).lexically_normal();
            uniqueSources.emplace(PathToUtf8(dependency), relativePath);
        }
        for (const auto& [sourcePath, relativePath] : uniqueSources)
            copies.push_back({PathFromUtf8(sourcePath), bundleRoot / relativePath});
    }

    std::uint64_t total = 0;
    for (CopyItem& copy : copies) {
        copy.size = fs::file_size(copy.source, ec);
        if (ec || copy.size > std::numeric_limits<std::uint64_t>::max() - total) {
            m_Status = ec ? "Cannot read import source size: " + ec.message() : "Import bundle is too large";
            return;
        }
        total += copy.size;
        fs::path temporary = copy.target;
        temporary += ".importing.tmp";
        if (fs::exists(temporary, ec) || ec) {
            m_Status = "An import temporary file already exists: " + PathToUtf8(temporary.filename());
            return;
        }
    }
    if (!gltfBundle && copies.size() != 1) {
        m_Status = "Invalid import bundle";
        return;
    }

    m_ImportBytes.store(0, std::memory_order_relaxed);
    m_ImportTotal.store(total, std::memory_order_relaxed);
    m_ImportDone.store(false, std::memory_order_release);
    {
        std::scoped_lock lock(m_ImportMutex);
        m_ImportResult.clear();
        m_ImportSuccess = false;
    }
    m_ImportFile = target;
    m_Status = "Importing " + PathToUtf8(source.filename());
    m_ImportWorker = std::jthread([this, copies = std::move(copies), bundleRoot, gltfBundle, target, total](std::stop_token stop) {
        NameProfiledThread("Import");
        PROFILE_ZONE("Import files");
        std::string result;
        bool success = false;
        std::vector<fs::path> temporaries;
        if (gltfBundle) {
            std::error_code createError;
            fs::create_directory(bundleRoot, createError);
            if (createError)
                result = "Cannot create glTF import folder: " + createError.message();
        }
        for (const CopyItem& copy : copies) {
            if (!result.empty() || stop.stop_requested())
                break;
            std::error_code createError;
            fs::create_directories(copy.target.parent_path(), createError);
            if (createError) {
                result = "Cannot create import target folder: " + createError.message();
                break;
            }
            fs::path temporary = copy.target;
            temporary += ".importing.tmp";
            temporaries.push_back(temporary);
            std::ifstream input(copy.source, std::ios::binary);
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!input || !output) {
                result = "Cannot open import source or temporary file: " + PathToUtf8(copy.source.filename());
                break;
            }
            std::vector<char> buffer(1024 * 1024); // heap: a worker thread has 1 MB of stack on Windows
            while (!stop.stop_requested()) {
                input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                const std::streamsize count = input.gcount();
                if (count > 0) {
                    output.write(buffer.data(), count);
                    if (!output) {
                        result = "Import failed while writing " + PathToUtf8(copy.target.filename());
                        break;
                    }
                    m_ImportBytes.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
                }
                if (input.eof())
                    break;
                if (!input) {
                    result = "Import failed while reading " + PathToUtf8(copy.source.filename());
                    break;
                }
            }
            output.flush();
            if (result.empty() && stop.stop_requested())
                result = "Import cancelled";
            else if (result.empty() && !output)
                result = "Import failed while finalizing " + PathToUtf8(copy.target.filename());
            output.close();
            input.close();
            if (!result.empty())
                break;
        }
        if (result.empty() && stop.stop_requested())
            result = "Import cancelled";
        else if (result.empty() && m_ImportBytes.load(std::memory_order_relaxed) != total)
            result = "Import source changed while files were being copied";
        if (result.empty()) {
            std::error_code commitError;
            for (std::size_t i = 0; i < copies.size(); ++i) {
                fs::path temporary = copies[i].target;
                temporary += ".importing.tmp";
                if (fs::exists(copies[i].target, commitError) || commitError) {
                    result = "Import destination appeared during copy: " + PathToUtf8(copies[i].target.filename());
                    break;
                }
                fs::rename(temporary, copies[i].target, commitError);
                if (commitError) {
                    result = "Could not finalize import: " + commitError.message();
                    break;
                }
            }
            success = result.empty();
            if (success)
                result = "Imported " + PathToUtf8(target.filename());
        }
        if (!success) {
            for (const fs::path& temporary : temporaries) {
                std::error_code removeError;
                fs::remove(temporary, removeError);
            }
            if (gltfBundle) {
                std::error_code removeError;
                fs::remove_all(bundleRoot, removeError);
            }
        }
        {
            std::scoped_lock lock(m_ImportMutex);
            m_ImportResult = std::move(result);
            m_ImportSuccess = success;
        }
        m_ImportDone.store(true, std::memory_order_release);
    });
}

bool Editor::ImportContent(const fs::path& source, const fs::path& directory)
{
    if (m_ImportWorker.joinable() && !m_ImportDone.load(std::memory_order_acquire)) {
        m_Status = "An import is already in progress";
        return false;
    }
    m_ImportTargetDir = directory;
    ImportContentFile(source);
    return m_ImportWorker.joinable();
}

void Editor::UpdateContentImport()
{
    if (!m_ImportWorker.joinable() || !m_ImportDone.load(std::memory_order_acquire))
        return;
    m_ImportWorker.join();
    {
        std::scoped_lock lock(m_ImportMutex);
        m_Status = m_ImportResult;
        if (m_ImportSuccess && m_ImportTargetDir == m_ContentDir)
            RefreshContent();
    }
}

std::string ContentNameProblem(std::string_view name)
{
    // A plain name: separators, "." / ".." and drive / stream colons would move the item elsewhere.
    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != std::string_view::npos ||
        std::ranges::any_of(name, [](unsigned char c) { return c < 0x20; }))
        return "is not a valid name (no separators, '.' or '..')";
    if (name.find_first_of("<>\"|?*") != std::string_view::npos)
        return "contains a character Windows cannot store (< > \" | ? *)";
    if (name.back() == '.' || name.back() == ' ')
        return "ends with a dot or a space (Windows drops them)";
    // Device names are reserved with any extension ("con.txt") and trailing spaces before it.
    std::string_view base = name.substr(0, name.find('.'));
    while (!base.empty() && base.back() == ' ')
        base.remove_suffix(1);
    const std::string upper = [&] {
        std::string s(base);
        std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return s;
    }();
    const bool device = upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
                        (upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) && upper[3] >= '1' &&
                         upper[3] <= '9');
    if (device)
        return "is a reserved device name on Windows";
    return {};
}

bool Editor::RenameContent(const fs::path& item, const std::string& newName)
{
    if (const std::string problem = ContentNameProblem(newName); !problem.empty()) {
        m_Status = "'" + newName + "' " + problem;
        return false;
    }
    return RelocateContentAsset(item, item.parent_path() / PathFromUtf8(newName));
}

bool Editor::RelocateContentAsset(const fs::path& source, const fs::path& target)
{
    bool sceneChanged = false;
    if (!PerformRelocation(source, target, sceneChanged))
        return false;
    const std::string status = m_Status;
    const fs::path    from = source.lexically_normal(), to = target.lexically_normal();
    const bool        rename = from.parent_path() == to.parent_path();
    EditCommand       command;
    command.label       = (rename ? "Rename " : "Move ") + PathToUtf8(from.filename());
    command.sceneChange = sceneChanged;
    command.undo        = [this, from, to] {
        bool changed = false;
        if (PerformRelocation(to, from, changed))
            return true;
        m_Status = "Cannot move " + PathToUtf8(to.filename()) + " back: " + m_Status;
        return false;
    };
    command.redo = [this, from, to] {
        bool changed = false;
        if (PerformRelocation(from, to, changed))
            return true;
        m_Status = "Cannot move " + PathToUtf8(from.filename()) + " again: " + m_Status;
        return false;
    };
    PushCommand(std::move(command));
    m_Status = status;
    return true;
}

bool Editor::PerformRelocation(const fs::path& sourcePath, const fs::path& targetPath, bool& sceneChanged)
{
    sceneChanged = false;
    // Play-mode scene edits are dropped by Stop: the restored scene would keep the old paths.
    if (m_PlayState != PlayState::Edit) {
        m_Status = "Stop playing to move or rename content";
        return false;
    }
    std::error_code ec;
    const fs::path  root   = fs::absolute(ContentRoot(), ec).lexically_normal();
    const fs::path  source = fs::absolute(sourcePath, ec).lexically_normal();
    const fs::path  target = fs::absolute(targetPath, ec).lexically_normal();
    if (!InsideOrSame(source, root) || source == root || !InsideOrSame(target, root) || target == root) {
        m_Status = "Only content below " + PathToUtf8(root.filename()) + " can be moved, and only inside it";
        return false;
    }
    if (InsideOrSame(target, source)) {
        m_Status = "A folder cannot be moved into itself";
        return false;
    }
    if (!fs::exists(source, ec) || ec) {
        m_Status = ec ? "Cannot inspect relocation paths: " + ec.message() : "The item to move is missing";
        return false;
    }
    // Case-only rename (Name.png -> name.png) on a case-insensitive file system: the target "exists"
    // as the source itself.
    const bool caseOnly = source.parent_path() == target.parent_path() && source.filename() != target.filename() &&
                          Lower(PathToUtf8(source.filename())) == Lower(PathToUtf8(target.filename()));
    std::error_code sameError;
    const bool      targetExists = fs::exists(target, ec);
    if (ec || (targetExists && !(caseOnly && fs::equivalent(source, target, sameError)))) {
        m_Status = ec ? "Cannot inspect relocation paths: " + ec.message() : "'" + PathToUtf8(target.filename()) + "' already exists";
        return false;
    }
    const bool wasDirectory = fs::is_directory(source, ec);
    if (ec) {
        m_Status = "Cannot inspect source: " + ec.message();
        return false;
    }
    if (targetExists) { // through a temporary name, so the file system sees two different names
        const fs::path temporary = UniquePath(source.parent_path(), PathToUtf8(source.filename()) + ".renaming", "");
        fs::rename(source, temporary, ec);
        if (!ec) {
            fs::rename(temporary, target, ec);
            if (ec) {
                std::error_code back;
                fs::rename(temporary, source, back);
            }
        }
    } else {
        (void)MoveContentPath(source, target, ec); // also across volumes (a mounted folder in Content)
    }
    if (ec) {
        m_Status = "Relocation failed: " + ec.message();
        return false;
    }

    std::size_t storedReferences = 0;
    std::string referenceError;
    const bool repairedStored = RepairStoredReferences(root, source, target, wasDirectory,
                                                        storedReferences, referenceError);
    if (!repairedStored) {
        std::error_code rollbackError;
        if (targetExists) // case-only rename: both names are the same file
            fs::rename(target, source, rollbackError);
        else
            (void)MoveContentPath(target, source, rollbackError);
        m_Status = rollbackError ? "Relocation completed but reference repair and rollback failed: " + referenceError
                                 : "Relocation cancelled because references could not be repaired: " + referenceError;
        return false;
    }
    // A scene's baked navmesh and light go along (best effort: the navmesh is rebuilt from the scene otherwise).
    if (!wasDirectory && EndsWith(Lower(PathToUtf8(source.filename())), ".json")) {
        std::error_code navError;
        if (const fs::path baked = NavMeshFileFor(source); fs::exists(baked, navError))
            fs::rename(baked, NavMeshFileFor(target), navError);
        if (const fs::path baked = GiFileFor(source); fs::exists(baked, navError)) {
            fs::rename(baked, GiFileFor(target), navError);
            if (!navError && m_BakedGiFile == baked)
                m_BakedGiFile = GiFileFor(target);
        }
    }
    m_Status = (source.parent_path() == target.parent_path() ? "Renamed " + PathToUtf8(source.filename()) + " to "
                                                              : "Moved " + PathToUtf8(source.filename()) + " to ") +
               PathToUtf8(source.parent_path() == target.parent_path() ? target.filename() : target.parent_path().filename());
    if (storedReferences > 0)
        m_Status += std::format("; repaired {} stored reference(s)", storedReferences);
    if (!referenceError.empty())
        m_Status += "; reference scan note: " + referenceError;

    if (m_Ctx.project) {
        const fs::path start = m_Ctx.project->StartScene();
        if (const auto relocated = RelocateReference(PathToUtf8(start), source, target, wasDirectory)) {
            m_Ctx.project->settings.startScene = m_Ctx.project->Relative(*relocated);
            m_ProjectDirty = !m_Ctx.project->Save();
        }
        if (!m_Ctx.project->settings.loadingScreen.empty())
            if (const auto relocated = RelocateReference(
                    PathToUtf8(m_Ctx.project->Root() / PathFromUtf8(m_Ctx.project->settings.loadingScreen)), source, target,
                    wasDirectory)) {
                m_Ctx.project->settings.loadingScreen = m_Ctx.project->Relative(*relocated);
                m_ProjectDirty = !m_Ctx.project->Save();
            }
    }
    const fs::path oldScene = m_ScenePath;
    if (const auto relocated = RelocateReference(PathToUtf8(m_ScenePath), source, target, wasDirectory))
        m_ScenePath = *relocated;
    if (!m_SavedText.empty()) { // as its file: not a change since saving
        nlohmann::json saved = nlohmann::json::parse(m_SavedText, nullptr, false);
        if (!saved.is_discarded() && RewriteDocumentPaths(StoredPathDocument::Scene, saved, m_ScenePath.parent_path(), oldScene.parent_path(),
                                                          source, target, wasDirectory, root.parent_path()) > 0)
            m_SavedText = saved.dump(2);
        m_ChangesRevision = ~std::uint64_t{0};
    }
    RelocateOpenDocuments(source, target, wasDirectory);

    // Entities of the open scene: every stored path (AssetPaths.h) of their components; models are
    // loaded from the new file (the renderer picks them up through MarkChanged).
    std::unordered_map<ModelHandle, ModelHandle> relocatedModels;
    const auto relocateModel = [&](ModelHandle oldHandle) -> std::optional<ModelHandle> {
        if (const auto it = relocatedModels.find(oldHandle); it != relocatedModels.end())
            return it->second;
        const ModelSource modelSource = m_Ctx.assets.Source(oldHandle);
        if (modelSource.file.empty())
            return std::nullopt;
        const auto path = RelocateReference(PathToUtf8(modelSource.file), source, target, wasDirectory);
        if (!path)
            return std::nullopt;
        // modelRefs holds one reference per entry; a handle in m_RelocationKeepAlive has one extra
        // entry there that only keeps it alive for scene undo snapshots naming it (at most one per
        // handle: moving back and forth must not add one per undo / redo).
        const bool        keptAlive = std::ranges::find(m_RelocationKeepAlive, oldHandle) != m_RelocationKeepAlive.end();
        const std::size_t entries   = static_cast<std::size_t>(std::ranges::count(m_Ctx.modelRefs, oldHandle));
        const std::size_t ownedRefs = keptAlive && entries > 0 ? entries - 1 : entries;
        const ModelHandle newHandle = m_Ctx.assets.LoadModel(*path);
        for (std::size_t i = 1; i < std::max<std::size_t>(ownedRefs, 1); ++i)
            (void)m_Ctx.assets.LoadModel(*path);
        if (ownedRefs == 0) {
            m_Ctx.modelRefs.push_back(newHandle);
        } else {
            std::size_t moved = 0;
            for (ModelHandle& handle : m_Ctx.modelRefs)
                if (handle == oldHandle && moved < ownedRefs) {
                    handle = newHandle;
                    ++moved;
                }
            for (std::size_t i = keptAlive ? 0 : 1; i < ownedRefs; ++i)
                m_Ctx.assets.Release(oldHandle);
            if (!keptAlive) { // keep the old source alive for scene undo
                m_Ctx.modelRefs.push_back(oldHandle);
                m_RelocationKeepAlive.push_back(oldHandle);
            }
        }
        relocatedModels.emplace(oldHandle, newHandle);
        return newHandle;
    };
    std::vector<Entity> entities;
    m_Ctx.scene.GetRegistry().ViewOf<Hierarchy>().Each([&](Entity entity, Hierarchy&) {
        if (!IsStreamed(entity)) // sub-level previews: their files are rewritten instead
            entities.push_back(entity);
    });
    for (const Entity entity : entities) {
        const std::string before  = SnapshotEntityState(m_Ctx.scene, entity);
        nlohmann::json    state   = nlohmann::json::parse(before);
        bool              changed = false;
        VisitEntityPaths(state, [&](nlohmann::json& value, const StoredPathInfo& info) {
            if (info.kind == StoredPathKind::Model) { // memory snapshots: {"handle": [index, generation]}
                const auto handle = value.find("handle");
                if (handle == value.end() || !handle->is_array() || handle->size() != 2)
                    return;
                const ModelHandle model{(*handle)[0].get<std::uint32_t>(), (*handle)[1].get<std::uint32_t>()};
                if (const auto moved = relocateModel(model)) {
                    *handle = {moved->index, moved->generation};
                    changed = true;
                }
            } else if (const auto moved = RelocateReference(value.get<std::string>(), source, target, wasDirectory)) {
                value   = PathToUtf8(*moved);
                changed = true;
            }
        });
        if (!changed)
            continue;
        ApplyEntityState(m_Ctx.scene, entity, state.dump());
        m_Ctx.scene.MarkChanged(entity); // renderer proxies / GPU instances pick up the new model
        sceneChanged = true;
    }
    if (const auto relocated = RelocateReference(PathToUtf8(m_ContentSelected), source, target, wasDirectory))
        SelectContentFile(*relocated);
    if (const auto relocated = RelocateReference(PathToUtf8(m_ContentDir), source, target, wasDirectory); relocated && wasDirectory)
        m_ContentDir = *relocated;
    RefreshContent();
    return true;
}

void Editor::RelocateOpenDocuments(const fs::path& from, const fs::path& to, bool directory)
{
    const fs::path projectRoot = ContentRoot().parent_path();
    const auto     rewriteFor  = [&](StoredPathDocument type) -> DocumentRewrite {
        return [type, from, to, directory, projectRoot](const std::string& text, const fs::path& oldFolder,
                                                       const fs::path& newFolder) -> std::optional<std::string> {
            nlohmann::json document = nlohmann::json::parse(text, nullptr, false);
            if (document.is_discarded())
                return std::nullopt;
            // A document that moved is read again from its new folder even when no stored value
            // changes (it moved together with its files): its in-memory paths are resolved against
            // the folder it was read from, and Save would write them from there.
            std::error_code ec;
            const bool      moved   = fs::absolute(oldFolder, ec).lexically_normal() != fs::absolute(newFolder, ec).lexically_normal();
            const auto      changed = RewriteDocumentPaths(type, document, newFolder, oldFolder, from, to, directory, projectRoot);
            if (changed == 0 && !moved)
                return std::nullopt;
            return document.dump(2);
        };
    };
    const auto newFile = [&](const fs::path& file) { return RelocateReference(PathToUtf8(file), from, to, directory); };
    m_Graphs->Relocate(newFile, rewriteFor(StoredPathDocument::Blueprint));
    if (m_MaterialEditor->IsOpen())
        m_MaterialEditor->Relocate(newFile(m_MaterialEditor->File()).value_or(m_MaterialEditor->File()),
                                   rewriteFor(m_MaterialEditor->IsInstance() ? StoredPathDocument::MaterialInstance
                                                                             : StoredPathDocument::Material));
    if (m_ParticleEditor->IsOpen())
        m_ParticleEditor->Relocate(newFile(m_ParticleEditor->File()).value_or(m_ParticleEditor->File()),
                                   rewriteFor(StoredPathDocument::ParticleEffect));
    if (m_AnimGraphEditor->IsOpen())
        m_AnimGraphEditor->Relocate(newFile(m_AnimGraphEditor->File()).value_or(m_AnimGraphEditor->File()),
                                    rewriteFor(StoredPathDocument::AnimGraph));
    if (m_BehaviorEditor->IsOpen())
        m_BehaviorEditor->Relocate(newFile(m_BehaviorEditor->File()).value_or(m_BehaviorEditor->File()));

    // The small asset windows: paths are absolute in memory.
    const auto movePath = [&](std::string& path) {
        if (const auto moved = RelocateReference(path, from, to, directory))
            path = PathToUtf8(*moved);
    };
    if (m_PhysicsMaterial.IsOpen())
        m_PhysicsMaterial.Relocate(newFile(m_PhysicsMaterial.File()).value_or(m_PhysicsMaterial.File()), [](PhysicsMaterialData&) {});
    if (m_SoundCue.IsOpen())
        m_SoundCue.Relocate(newFile(m_SoundCue.File()).value_or(m_SoundCue.File()), [&](SoundCue& cue) {
            for (SoundCueVariant& variant : cue.variants)
                movePath(variant.sound);
        });
    if (m_BlueprintType.IsOpen()) {
        const fs::path file = newFile(m_BlueprintType.File()).value_or(m_BlueprintType.File());
        m_BlueprintType.Relocate(file, [&](BlueprintTypeDef& def) { std::visit([&](auto& type) { type.file = file; }, def); });
    }
    // Loaded terrains with their unsaved edits.
    if (TerrainStore::Instance().Relocate([&](const std::string& path) -> std::optional<std::string> {
            const auto moved = RelocateReference(path, from, to, directory);
            return moved ? std::optional<std::string>(PathToUtf8(*moved)) : std::nullopt;
        }))
        ResetTerrainEdit(); // the settings baseline holds the old paths
}

bool Editor::CloseDocumentsOf(const fs::path& target)
{
    const auto affected = [&](const fs::path& file) { return InsideOrSame(file, target); };
    std::vector<std::string> dirty;
    for (std::size_t i = 0; i < m_Graphs->Count(); ++i)
        if (affected(m_Graphs->DocumentPath(i)) && m_Graphs->DocumentDirty(i))
            dirty.push_back(PathToUtf8(m_Graphs->DocumentPath(i).filename()));
    if (m_MaterialEditor->IsOpen() && affected(m_MaterialEditor->File()) && m_MaterialEditor->Dirty())
        dirty.push_back(PathToUtf8(m_MaterialEditor->File().filename()));
    if (m_ParticleEditor->IsOpen() && affected(m_ParticleEditor->File()) && m_ParticleEditor->Dirty())
        dirty.push_back(PathToUtf8(m_ParticleEditor->File().filename()));
    if (m_AnimGraphEditor->IsOpen() && affected(m_AnimGraphEditor->File()) && m_AnimGraphEditor->Dirty())
        dirty.push_back(PathToUtf8(m_AnimGraphEditor->File().filename()));
    if (m_BehaviorEditor->IsOpen() && affected(m_BehaviorEditor->File()) && m_BehaviorEditor->Dirty())
        dirty.push_back(PathToUtf8(m_BehaviorEditor->File().filename()));
    const auto smallDocument = [&](const auto& document) {
        if (document.Dirty() && affected(document.File()))
            dirty.push_back(PathToUtf8(document.File().filename()));
    };
    smallDocument(m_BlueprintType);
    smallDocument(m_PhysicsMaterial);
    smallDocument(m_SoundCue);
    m_Ctx.scene.GetRegistry().ViewOf<Terrain>().Each([&](Entity, Terrain& terrain) {
        if (const fs::path file = PathFromUtf8(terrain.data); TerrainStore::Instance().Dirty(terrain.data) && affected(file))
            dirty.push_back(PathToUtf8(file.filename()));
    });
    if (!dirty.empty()) {
        m_Status = "'" + dirty.front() + "' is open with unsaved changes: save or revert it first";
        return false;
    }
    for (std::size_t i = m_Graphs->Count(); i-- > 0;)
        if (affected(m_Graphs->DocumentPath(i)))
            m_Graphs->Close(i);
    if (m_MaterialEditor->IsOpen() && affected(m_MaterialEditor->File()))
        m_MaterialEditor->Close();
    if (m_ParticleEditor->IsOpen() && affected(m_ParticleEditor->File()))
        m_ParticleEditor->Close();
    if (m_AnimGraphEditor->IsOpen() && affected(m_AnimGraphEditor->File()))
        m_AnimGraphEditor->Close();
    if (m_BehaviorEditor->IsOpen() && affected(m_BehaviorEditor->File()))
        m_BehaviorEditor->Close();
    if (m_BlueprintType.IsOpen() && affected(m_BlueprintType.File()))
        m_BlueprintType.Close(); // the window stays: it lists every type
    if (m_PhysicsMaterial.IsOpen() && affected(m_PhysicsMaterial.File())) {
        m_PhysicsMaterial.Close();
        m_ShowPhysicsMaterial = false;
    }
    if (m_SoundCue.IsOpen() && affected(m_SoundCue.File())) {
        m_SoundCue.Close();
        m_ShowSoundCue = false;
    }
    return true;
}

bool Editor::DeleteContent(const fs::path& target)
{
    if (m_PlayState != PlayState::Edit) {
        m_Status = "Stop playing to delete content";
        return false;
    }
    std::error_code ec;
    const fs::path  root = ContentRoot().lexically_normal();
    if (!fs::exists(target, ec) || ec || !InsideOrSame(target, root) || target.lexically_normal() == root) {
        m_Status = "Cannot delete '" + PathToUtf8(target.filename()) + "': not content below the content root";
        return false;
    }
    const std::string name = PathToUtf8(target.filename());
    if (!CloseDocumentsOf(target)) // an open document would write the file back (or lose its edits)
        return false;

    // What goes (a scene takes its baked navmesh and light along) and, with a project, where it goes.
    std::vector<TrashMove> moves{{target.lexically_normal(), {}}};
    if (EndsWith(Lower(name), ".json"))
        for (const fs::path& baked : {NavMeshFileFor(target), GiFileFor(target)})
            if (fs::exists(baked, ec))
                moves.push_back({baked.lexically_normal(), {}});
    if (m_Ctx.project) {
        const auto     now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        const fs::path bin = m_Ctx.project->SavedDirectory() / "Trash" / std::format("{:%Y%m%d-%H%M%S}-{}", now, ++m_TrashCounter);
        for (TrashMove& m : moves)
            m.to = bin / m.from.lexically_relative(root);
    }
    std::string failure;
    for (std::size_t i = 0; i < moves.size(); ++i) {
        const bool ok = m_Ctx.project ? MoveContentPath(moves[i].from, moves[i].to, ec) : (fs::remove_all(moves[i].from, ec), !ec);
        if (!ok) {
            failure = "Delete failed: " + ec.message();
            if (i == 0) {
                m_Status = failure;
                return false;
            }
            moves.resize(i); // the navmesh stays; the scene is gone
            break;
        }
    }

    // The start scene and the open scene's file no longer exist.
    const std::string oldStart     = m_Ctx.project ? m_Ctx.project->settings.startScene : std::string{};
    const bool        clearedStart = m_Ctx.project && !oldStart.empty() && InsideOrSame(m_Ctx.project->StartScene(), target);
    const fs::path    oldScene     = m_ScenePath;
    const bool        clearedScene = !oldScene.empty() && InsideOrSame(oldScene, target);
    const auto        forget       = [this, clearedStart, clearedScene] {
        if (clearedStart) {
            m_Ctx.project->settings.startScene.clear();
            m_ProjectDirty = !m_Ctx.project->Save();
        }
        if (clearedScene)
            m_ScenePath.clear();
    };
    forget();
    m_Status = !failure.empty() ? failure : m_Ctx.project ? "Deleted " + name + std::format(" ({} restores it)", Keys::Label(Keys::Command::Undo)) : "Deleted " + name;
    RefreshContent();
    if (!m_Ctx.project)
        return true;

    EditCommand command;
    command.label       = "Delete " + name;
    command.sceneChange = false;
    command.undo        = [this, moves, name, oldStart, clearedStart, oldScene, clearedScene] {
                     std::error_code e;
                     for (auto it = moves.rbegin(); it != moves.rend(); ++it)
                         if (fs::exists(it->from, e) || !MoveContentPath(it->to, it->from, e)) {
                             m_Status = "Cannot restore " + PathToUtf8(it->from.filename()) +
                                        (e ? ": " + e.message() : std::string(": a file with that name exists"));
                             while (it != moves.rbegin()) { // all or nothing
                                 --it;
                                 (void)MoveContentPath(it->from, it->to, e);
                             }
                             RefreshContent();
                             return false;
                         }
                     if (clearedStart) {
                         m_Ctx.project->settings.startScene = oldStart;
                         m_ProjectDirty                     = !m_Ctx.project->Save();
                     }
                     if (clearedScene && m_ScenePath.empty())
                         m_ScenePath = oldScene;
                     m_Status = "Restored " + name;
                     RefreshContent();
                     return true;
                 };
    command.redo = [this, target, moves, name, forget] {
                     if (!CloseDocumentsOf(target)) { // reopened since the undo: Save would recreate the file
                         m_Status = "Cannot delete " + name + " again: " + m_Status;
                         return false;
                     }
                     std::error_code e;
                     for (auto it = moves.begin(); it != moves.end(); ++it)
                         if (fs::exists(it->to, e) || !MoveContentPath(it->from, it->to, e)) {
                             m_Status = "Cannot delete " + PathToUtf8(it->from.filename()) + " again" +
                                        (e ? ": " + e.message() : std::string());
                             while (it != moves.begin()) {
                                 --it;
                                 (void)MoveContentPath(it->to, it->from, e);
                             }
                             RefreshContent();
                             return false;
                         }
                     forget();
                     m_Status = "Deleted " + name + std::format(" ({} restores it)", Keys::Label(Keys::Command::Undo));
                     RefreshContent();
                     return true;
                 };
    PushCommand(std::move(command));
    return true;
}

void Editor::PurgeTrash()
{
    if (!m_Ctx.project)
        return;
    std::error_code ec;
    const auto      cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24 * kTrashDays);
    for (fs::directory_iterator it(m_Ctx.project->SavedDirectory() / "Trash", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (const auto time = it->last_write_time(e); !e && time < cutoff)
            fs::remove_all(it->path(), e);
    }
}

void Editor::DrawContentBrowser()
{
    if (!ImGui::Begin("Content", &m_ShowContent)) {
        ImGui::End();
        return;
    }
    if (m_ContentScanTime < 0.0 || ImGui::GetTime() - m_ContentScanTime > 1.0) // cheap: one directory
        RefreshContent();
    const fs::path  root = ContentRoot();
    std::error_code ec;

    // Toolbar: up, breadcrumb, new, filter.
    ImGui::BeginDisabled(m_ContentDir == root);
    if (Ui::IconButton(Ui::Icon::Up, "up", "Parent folder")) {
        ReleaseContentPreview();
        m_ContentSelected.clear();
        m_ContentDir = m_ContentDir.parent_path();
        RefreshContent();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Add, "Add").c_str()))
        ImGui::OpenPopup("content new");
    ImGui::SameLine();
    ImGui::BeginDisabled(m_ImportWorker.joinable() || m_DialogPurpose != DialogPurpose::None || m_FileDialog->IsOpen());
    if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Import, "Import").c_str())) {
        m_ImportTargetDir = m_ContentDir;
        m_DialogPurpose = DialogPurpose::ImportContent;
        m_FileDialog->Open("Import into Content", FileDialog::Mode::Open, fs::current_path(),
                           {".glb", ".gltf", ".png", ".jpg", ".jpeg", ".ktx2", ".wav", ".ogg", ".mp3", ".flac"});
    }
    ImGui::EndDisabled();
    if (m_ImportWorker.joinable()) {
        const std::uint64_t total = m_ImportTotal.load(std::memory_order_relaxed);
        const std::uint64_t copied = m_ImportBytes.load(std::memory_order_relaxed);
        const float progress = total == 0 ? 1.0f : std::clamp(static_cast<float>(copied) / static_cast<float>(total), 0.0f, 1.0f);
        ImGui::SameLine();
        ImGui::ProgressBar(progress, ImVec2(130.0f, 0.0f), "Importing");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Preview kind");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Ui::Px(90.0f));
    if (ImGui::BeginCombo("##imageImportKind", ToString(m_TextureImportKind))) {
        constexpr std::array kinds{TextureKind::Color, TextureKind::Linear, TextureKind::Normal};
        for (TextureKind kind : kinds) {
            if (ImGui::Selectable(ToString(kind), kind == m_TextureImportKind)) {
                m_TextureImportKind = kind;
                if (!m_ContentSelected.empty()) {
                    const fs::path selected = m_ContentSelected;
                    ReleaseContentPreview();
                    m_ContentSelected.clear();
                    SelectContentFile(selected);
                }
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginPopup("content new")) {
        if (ImGui::MenuItem("Folder")) {
            fs::create_directory(UniquePath(m_ContentDir, "NewFolder", ""), ec);
            RefreshContent();
        }
        if (ImGui::MenuItem("Blueprint")) {
            const fs::path file = UniquePath(m_ContentDir, "NewBlueprint", ".ugraph");
            if (m_Graphs->New(file)) {
                m_ShowBlueprint = true;
                m_Graphs->Focus();
            }
            RefreshContent();
        }
        // Blueprint types / libraries: shared by every blueprint of the project (name = file name).
        const auto newType = [&](const char* stem, const char* extension, const std::function<void(const fs::path&, const std::string&)>& write) {
            const fs::path file = UniquePath(m_ContentDir, stem, extension);
            try {
                write(file, PathToUtf8(file.stem()));
            } catch (const std::exception& e) {
                m_Status = std::string("Cannot create: ") + e.what();
                return;
            }
            ReloadScriptRegistry();
            RefreshContent();
            OpenAsset(file);
        };
        if (ImGui::MenuItem("Blueprint library"))
            newType("NewLibrary", ".ugraph", [](const fs::path& file, const std::string&) {
                ScriptGraph library;
                library.library = true;
                library.AddFunction("MyFunction");
                SaveScriptGraph(file, library);
            });
        if (ImGui::MenuItem("Enum"))
            newType("NewEnum", ".uenum", [](const fs::path& file, const std::string& name) {
                ScriptRegistry::SaveEnumFile(file, {name, {"First", "Second"}, file});
            });
        if (ImGui::MenuItem("Struct"))
            newType("NewStruct", ".ustruct", [](const fs::path& file, const std::string& name) {
                ScriptRegistry::SaveStructFile(file, {name, {{"Value", PinType::Float, 0.0f}}, file});
            });
        if (ImGui::MenuItem("Interface"))
            newType("NewInterface", ".uinterface", [](const fs::path& file, const std::string& name) {
                ScriptRegistry::SaveInterfaceFile(file, {name, {{"Interact", {}, {}}}, file});
            });
        if (ImGui::MenuItem("Scene")) {
            std::ofstream(UniquePath(m_ContentDir, "NewScene", ".scene.json")) << "{\n  \"version\": 1,\n  \"entities\": []\n}\n";
            RefreshContent();
        }
        if (ImGui::MenuItem("Sound cue")) {
            const fs::path file = UniquePath(m_ContentDir, "NewSoundCue", std::string(kSoundCueExtension));
            std::string    error;
            if (SaveSoundCue(file, SoundCue{}, &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::MenuItem("Particle effect")) {
            const fs::path file = UniquePath(m_ContentDir, "NewParticleEffect", std::string(kParticleEffectExtension));
            std::string    error;
            if (SaveParticleEffect(file, MakeDefaultParticleEffect(), &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::MenuItem("Material")) {
            const fs::path file = UniquePath(m_ContentDir, "NewMaterial", ".umat");
            std::string    error;
            if (SaveMaterialGraph(file, MakeDefaultMaterialGraph(), &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::MenuItem("Material function")) {
            const fs::path file = UniquePath(m_ContentDir, "NewMaterialFunction", ".umatfn");
            std::string    error;
            if (SaveMaterialGraph(file, MakeDefaultMaterialFunction(), &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::MenuItem("Material instance")) { // of the selected material, if any
            const fs::path       file = UniquePath(m_ContentDir, "NewMaterialInstance", ".uminst");
            MaterialInstanceFile instance;
            if (IsMaterialFile(m_ContentSelected) || IsMaterialInstanceFile(m_ContentSelected))
                instance.parent = PathToUtf8(m_ContentSelected.lexically_normal());
            std::string error;
            if (SaveMaterialInstance(file, instance, &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::MenuItem("Animation graph")) {
            const fs::path file = UniquePath(m_ContentDir, "NewAnimGraph", ".uanim");
            std::string    error;
            if (SaveAnimGraph(file, MakeDefaultAnimGraph(), &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        if (ImGui::BeginMenu("Behavior (AI)")) {
            for (std::size_t i = 0; i < static_cast<std::size_t>(BehaviorPreset::Count); ++i) {
                const auto preset = static_cast<BehaviorPreset>(i);
                if (!ImGui::MenuItem(ToString(preset)))
                    continue;
                const fs::path file = UniquePath(m_ContentDir, "NewBehavior", std::string(kBehaviorTreeExtension));
                std::string    error;
                if (SaveBehaviorTree(file, MakeBehaviorTree(preset), &error)) {
                    RefreshContent();
                    OpenAsset(file);
                } else {
                    m_Status = error;
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Terrain")) { // 128 m, flat, one layer + an empty grass layer
            const fs::path file = UniquePath(m_ContentDir, "NewTerrain", kTerrainExtension);
            TerrainData    data = MakeFlatTerrain(257, 128.0f, 64.0f, 0.0f);
            FoliageLayer   grass;
            grass.densityMap.assign(static_cast<std::size_t>(data.splatResolution) * data.splatResolution, 0);
            data.foliage.push_back(std::move(grass));
            std::string error;
            if (SaveTerrain(file, data, &error))
                RefreshContent();
            else
                m_Status = error;
        }
        if (ImGui::MenuItem("Physics material")) {
            const fs::path file = UniquePath(m_ContentDir, "NewPhysicsMaterial", std::string(kPhysicsMaterialExtension));
            std::string    error;
            if (SavePhysicsMaterial(file, PhysicsMaterialData{}, &error)) {
                RefreshContent();
                OpenAsset(file);
            } else {
                m_Status = error;
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (Ui::IconButton(Ui::Icon::Refresh, "refresh", "Refresh"))
        RefreshContent();
    ImGui::SameLine();
    if (Ui::IconButton(Ui::Icon::FolderOpen, "show", "Show in folder"))
        (void)OpenInFileBrowser(m_ContentDir);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Ui::Px(180.0f));
    ImGui::InputTextWithHint("##filter", UNGINE_ICON_TEXT(Ui::Icon::Search, "Search").c_str(), &m_ContentFilter);
    ImGui::SameLine();
    const fs::path relative = m_ContentDir.lexically_relative(root.parent_path());
    // Items.
    const std::string filter = Lower(m_ContentFilter);
    std::optional<fs::path> enter;
    if (relative.empty() || *relative.begin() == "..") {
        ImGui::TextDisabled("%s", PathToUtf8(m_ContentDir).c_str());
    } else { // breadcrumb: every parent is a button
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        fs::path at = root.parent_path();
        int      i  = 0;
        for (const fs::path& part : relative) {
            at /= part;
            if (i++ > 0) {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", Ui::Icon::ChevronRight);
                ImGui::SameLine(0.0f, 0.0f);
            }
            ImGui::PushID(i);
            if (ImGui::Button(PathToUtf8(part).c_str()) && at != m_ContentDir)
                enter = at;
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Ui::Surface(28));
    const bool itemsVisible = ImGui::BeginChild("items", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::PopStyleColor();
    if (itemsVisible) {
        const float kTileWidth = Ui::Px(96.0f), kTileCard = Ui::Px(74.0f), kTileHeight = Ui::Px(112.0f);
        const float width   = ImGui::GetContentRegionAvail().x;
        const float cell    = kTileWidth + 2.0f * ImGui::GetStyle().CellPadding.x;
        const int   columns = std::clamp(static_cast<int>(width / cell), 1, 64);
        if (ImGui::BeginTable("grid", columns, ImGuiTableFlags_SizingFixedSame | ImGuiTableFlags_NoHostExtendX)) {
            for (const ContentItem& item : m_ContentItems) {
                if (!filter.empty() && Lower(item.label).find(filter) == std::string::npos)
                    continue;
                ImGui::TableNextColumn();
                ImGui::PushID(item.label.c_str());
                const int  kind     = static_cast<int>(item.kind);
                const bool selected = m_ContentSelected == item.path;
                const ImVec2 tile    = ImGui::GetCursorScreenPos();
                const bool   clicked = ImGui::Selectable("##tile", selected, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(kTileWidth, kTileHeight));
                { // the card: the type's icon over a stripe in its color (folders without a card)
                    ImDrawList*  draw     = ImGui::GetWindowDrawList();
                    const bool   folder   = item.kind == ContentItem::Kind::Folder;
                    const ImU32  color    = Ui::Readable(KindColor(kind));
                    const float  iconSize = folder ? 60.0f : 38.0f; // PushFont adds the UI scale
                    const ImVec2 lo(tile.x + 5.0f, tile.y + 4.0f), hi(tile.x + kTileWidth - 5.0f, tile.y + 4.0f + kTileCard - 6.0f);
                    if (!folder) {
                        draw->AddRectFilled(lo, hi, Ui::Surface(46), 5.0f);
                        draw->AddRectFilled(ImVec2(lo.x, hi.y - 3.0f), hi, color, 5.0f, ImDrawFlags_RoundCornersBottom);
                    }
                    ImGui::PushFont(nullptr, iconSize);
                    const ImVec2 glyph = ImGui::CalcTextSize(kKindIcons[kind]);
                    draw->AddText(ImVec2((lo.x + hi.x - glyph.x) * 0.5f, (lo.y + hi.y - glyph.y) * 0.5f - Ui::Px(iconSize * 0.1f)), color, kKindIcons[kind]);
                    ImGui::PopFont();
                    DrawTileLabel(draw, ImVec2(tile.x + 3.0f, tile.y + kTileCard + 2.0f), kTileWidth - 6.0f, item.label, ImGui::GetColorU32(ImGuiCol_Text));
                }
                if (clicked) {
                    SelectContentFile(item.path);
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        if (item.kind == ContentItem::Kind::Folder)
                            enter = item.path;
                        else
                            OpenAsset(item.path);
                    }
                }
                if (ImGui::IsItemHovered()) {
                    const std::string base = item.kind == ContentItem::Kind::Prefab ? PrefabBase(item.path) : std::string();
                    if (base.empty())
                        ImGui::SetTooltip("%s\n%s", kKindNames[kind], PathToUtf8(item.path).c_str());
                    else
                        ImGui::SetTooltip("%s\nVariant of %s", PathToUtf8(item.path).c_str(), PathToUtf8(PathFromUtf8(base).filename()).c_str());
                }
                if (item.kind != ContentItem::Kind::Folder && ImGui::BeginDragDropSource()) {
                    const std::string payload = PathToUtf8(item.path);
                    ImGui::SetDragDropPayload(kContentPayload, payload.c_str(), payload.size() + 1);
                    ImGui::Text("%s  %s", kKindIcons[kind], item.label.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginPopupContextItem("item")) {
                    SelectContentFile(item.path);
                    if (item.kind != ContentItem::Kind::Other && item.kind != ContentItem::Kind::Texture &&
                        item.kind != ContentItem::Kind::Sound && ImGui::MenuItem(item.kind == ContentItem::Kind::Folder ? "Open" : "Open / place")) {
                        if (item.kind == ContentItem::Kind::Folder)
                            enter = item.path;
                        else
                            OpenAsset(item.path);
                    }
                    if (item.kind == ContentItem::Kind::Scene && m_Ctx.project &&
                        ImGui::MenuItem("Set as start scene")) {
                        m_Ctx.project->settings.startScene = m_Ctx.project->Relative(item.path);
                        m_Status = m_Ctx.project->Save() ? "Start scene: " + item.label : "Saving the project failed";
                    }
                    if (item.kind == ContentItem::Kind::Blueprint && Selected() != NullEntity &&
                        ImGui::MenuItem("Assign to selection"))
                        AssignScript(Selected(), item.path);
                    if (item.kind == ContentItem::Kind::Sound || item.kind == ContentItem::Kind::SoundCue) {
                        if (m_Ctx.audio && ImGui::MenuItem(m_Ctx.audio->Previewing() ? "Stop preview" : "Preview")) {
                            if (m_Ctx.audio->Previewing())
                                m_Ctx.audio->StopPreview();
                            else
                                m_Ctx.audio->Preview(item.path);
                        }
                        if (ImGui::MenuItem("Place audio source"))
                            CreateAudioEntity(item.path, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
                        if (Selected() != NullEntity && ImGui::MenuItem("Assign to selection"))
                            AssignSound(Selected(), item.path);
                    }
                    if (item.kind == ContentItem::Kind::AnimGraph && Selected() != NullEntity &&
                        ImGui::MenuItem("Assign to selection") && !AssignAnimGraph(Selected(), item.path))
                        m_Status = "The selection is not part of a model instance";
                    if (item.kind == ContentItem::Kind::Behavior && Selected() != NullEntity && ImGui::MenuItem("Assign to selection"))
                        AssignBehavior(Selected(), item.path);
                    if ((item.kind == ContentItem::Kind::Material || item.kind == ContentItem::Kind::MaterialInstance) &&
                        Selected() != NullEntity && ImGui::MenuItem("Assign to selection") && !AssignMaterial(Selected(), item.path))
                        m_Status = "The selection has no mesh";
                    if (item.kind == ContentItem::Kind::Material && ImGui::MenuItem("Create instance")) {
                        MaterialInstanceFile instance;
                        instance.parent     = PathToUtf8(item.path.lexically_normal());
                        const fs::path file = UniquePath(item.path.parent_path(), PathToUtf8(item.path.stem()) + "_Inst", ".uminst");
                        if (SaveMaterialInstance(file, instance)) {
                            RefreshContent();
                            OpenAsset(file);
                        }
                    }
                    if (item.kind == ContentItem::Kind::Prefab && ImGui::MenuItem("Create variant"))
                        (void)CreatePrefabVariantOf(item.path);
                    if (item.kind == ContentItem::Kind::Blueprint && ImGui::MenuItem("Create child blueprint"))
                        (void)CreateChildBlueprint(item.path);
                    if (item.kind == ContentItem::Kind::ParticleEffect) {
                        if (ImGui::MenuItem("Place particle system"))
                            CreateParticleEntity(item.path, PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f));
                        if (Selected() != NullEntity && ImGui::MenuItem("Assign to selection"))
                            AssignEffect(Selected(), item.path);
                    }
                    if (ImGui::MenuItem("Rename...")) {
                        m_RenameTarget = item.path;
                        m_RenameText   = item.label;
                    }
                    if (ImGui::MenuItem("Move to folder...")) {
                        m_MoveTarget = item.path;
                        m_DialogPurpose = DialogPurpose::MoveContent;
                        m_FileDialog->Open("Move Content item", FileDialog::Mode::Folder, ContentRoot(), {});
                    }
                    if (ImGui::MenuItem("Delete..."))
                        m_DeleteTarget = item.path;
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (m_ContentItems.empty())
            ImGui::TextDisabled("Empty folder. Use Add, or put models / textures here.");
        if (m_ContentSelected.empty() || !fs::exists(m_ContentSelected, ec)) {
            if (!m_ContentSelected.empty())
                ReleaseContentPreview();
            m_ContentSelected.clear();
        } else if (m_ContentSelected.parent_path() == m_ContentDir) {
            const std::string selectedName = Lower(PathToUtf8(m_ContentSelected.filename()));
            if (EndsWith(selectedName, ".glb") || EndsWith(selectedName, ".gltf")) {
                ImGui::SeparatorText("Model preview");
                if (const Model* model = m_Ctx.assets.Get(m_ContentPreviewModel)) {
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    const ImVec2 avail = ImGui::GetContentRegionAvail();
                    const ImVec2 size(std::min(avail.x, 320.0f), 180.0f);
                    ImDrawList* draw = ImGui::GetWindowDrawList();
                    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), Ui::Rgb(25, 29, 36, 255), 4.0f);
                    const glm::vec3 extent = glm::max(model->boundsMax - model->boundsMin, glm::vec3(0.001f));
                    constexpr float yawCos = 0.819152f, yawSin = 0.573576f;
                    const float projectedWidth = extent.x * yawCos + extent.z * yawSin;
                    const float projectedHeight = extent.y + extent.z * 0.3f;
                    const float scale = 0.72f * std::min(size.x / std::max(projectedWidth, 0.001f),
                                                        size.y / std::max(projectedHeight, 0.001f));
                    const glm::vec3 center = (model->boundsMin + model->boundsMax) * 0.5f;
                    const glm::vec2 screenCenter(origin.x + size.x * 0.5f, origin.y + size.y * 0.52f);
                    const std::size_t triangleCount = std::min(model->collisionIndices.size() / 3, std::size_t{600});
                    for (std::size_t triangle = 0; triangle < triangleCount; ++triangle) {
                        ImVec2 points[3];
                        bool valid = true;
                        for (std::size_t corner = 0; corner < 3; ++corner) {
                            const std::uint32_t index = model->collisionIndices[triangle * 3 + corner];
                            if (index >= model->collisionPositions.size()) { valid = false; break; }
                            const glm::vec3& p = model->collisionPositions[index];
                            const float projectedX = (p.x - center.x) * yawCos + (p.z - center.z) * yawSin;
                            const float projectedY = (p.y - center.y) - (p.z - center.z) * 0.3f;
                            points[corner] = ImVec2(screenCenter.x + projectedX * scale,
                                                    screenCenter.y - projectedY * scale);
                        }
                        if (valid)
                            draw->AddPolyline(points, 3, Ui::Rgb(115, 190, 245, 180), 1.0f, ImDrawFlags_Closed);
                    }
                    ImGui::Dummy(size);
                    ImGui::Text("%zu mesh(es), %zu material(s)", model->meshes.size(), model->previewMaterials.size());
                    for (std::size_t i = 0; i < model->previewMaterials.size(); ++i) {
                        const MaterialData& material = model->previewMaterials[i];
                        const glm::vec4 color = glm::clamp(material.baseColorFactor, glm::vec4(0.0f), glm::vec4(1.0f));
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::ColorButton("##materialPreview", ImVec4(color.r, color.g, color.b, color.a),
                                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(22, 22));
                        ImGui::SameLine();
                        ImGui::Text("%s  M %.2f  R %.2f", material.name.empty() ? "Material" : material.name.c_str(),
                                     material.metallic, material.roughness);
                        ImGui::PopID();
                    }
                } else if (m_Ctx.assets.State(m_ContentPreviewModel) == AssetState::Failed) {
                    ImGui::TextDisabled("Model failed to load; see the log for details.");
                } else {
                    ImGui::TextDisabled("Loading model preview...");
                }
            } else if (IsSoundFile(m_ContentSelected)) {
                ImGui::SeparatorText("Audio preview");
                if (const std::shared_ptr<const SoundData> sound = m_Ctx.assets.Get(m_ContentPreviewSound)) {
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    const ImVec2 avail = ImGui::GetContentRegionAvail();
                    const ImVec2 size(std::min(avail.x, 320.0f), 72.0f);
                    ImDrawList* draw = ImGui::GetWindowDrawList();
                    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), Ui::Rgb(25, 29, 36, 255), 4.0f);
                    const std::size_t buckets = std::max<std::size_t>(1, static_cast<std::size_t>(size.x / 3.0f));
                    if (!m_ContentPreviewWaveformReady) {
                        m_ContentPreviewWaveform.assign(buckets, 0.0f);
                        if (!sound->samples.empty() && sound->channels > 0) {
                            for (std::size_t bucket = 0; bucket < buckets; ++bucket) {
                                const std::size_t firstFrame = bucket * sound->frames / buckets;
                                const std::size_t lastFrame = std::max(firstFrame + 1, (bucket + 1) * sound->frames / buckets);
                                for (std::size_t frame = firstFrame; frame < std::min<std::uint64_t>(lastFrame, sound->frames); ++frame)
                                    for (std::uint32_t channel = 0; channel < sound->channels; ++channel) {
                                        const std::size_t sample = frame * sound->channels + channel;
                                        if (sample < sound->samples.size())
                                            m_ContentPreviewWaveform[bucket] = std::max(m_ContentPreviewWaveform[bucket],
                                                                                        std::abs(sound->samples[sample]));
                                    }
                            }
                        }
                        m_ContentPreviewWaveformReady = true;
                    }
                    if (!sound->samples.empty() && sound->channels > 0) {
                        for (std::size_t bucket = 0; bucket < buckets; ++bucket) {
                            const float halfHeight = std::clamp(m_ContentPreviewWaveform[bucket], 0.025f, 1.0f) * (size.y * 0.43f);
                            const float x = origin.x + (static_cast<float>(bucket) + 0.5f) * size.x / static_cast<float>(buckets);
                            draw->AddLine(ImVec2(x, origin.y + size.y * 0.5f - halfHeight),
                                          ImVec2(x, origin.y + size.y * 0.5f + halfHeight), Ui::Rgb(95, 205, 165, 255), 2.0f);
                        }
                    } else {
                        draw->AddText(ImVec2(origin.x + Ui::Px(10.0f), origin.y + Ui::Px(27.0f)), Ui::Rgb(175, 185, 200, 255),
                                      sound->Streamed() ? "Streamed audio" : "No waveform data");
                    }
                    ImGui::Dummy(size);
                    ImGui::Text("%.1f s  |  %u Hz  |  %u channel(s)", sound->Duration(), sound->sampleRate, sound->channels);
                    if (m_Ctx.audio && ImGui::Button(m_Ctx.audio->Previewing() ? "Stop audio preview" : "Play"))
                        OpenAsset(m_ContentSelected);
                } else if (m_Ctx.assets.State(m_ContentPreviewSound) == AssetState::Failed) {
                    ImGui::TextDisabled("Audio failed to load; see the log for details.");
                } else {
                    ImGui::TextDisabled("Loading audio preview...");
                }
            } else if (EndsWith(selectedName, ".png") || EndsWith(selectedName, ".jpg") || EndsWith(selectedName, ".jpeg") ||
                EndsWith(selectedName, ".ktx2")) {
                ImGui::SeparatorText("Preview");
                if (const Texture* texture = m_Ctx.assets.Get(m_ContentPreviewHandle)) {
                    const std::uint32_t revision = m_Ctx.assets.Revision(m_ContentPreviewHandle);
                    if (m_ContentPreviewTexture && revision != m_ContentPreviewRevision) {
                        m_ImGui->RemoveTexture(m_ContentPreviewTexture);
                        m_ContentPreviewTexture = 0;
                    }
                    if (!m_ContentPreviewTexture) {
                        m_ContentPreviewTexture = m_ImGui->AddTexture(texture->image.View(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                        m_ContentPreviewRevision = revision;
                    }
                    const float scale = std::min(1.0f, 320.0f / static_cast<float>(std::max({texture->width, texture->height, 1u})));
                    ImGui::Image(ImTextureRef(m_ContentPreviewTexture),
                                 ImVec2(static_cast<float>(texture->width) * scale,
                                        static_cast<float>(texture->height) * scale));
                } else if (m_Ctx.assets.State(m_ContentPreviewHandle) == AssetState::Failed) {
                    ImGui::TextDisabled("Image failed to load; see the log for details.");
                } else {
                    ImGui::TextDisabled("Loading image preview...");
                }
            } else {
                ImGui::SeparatorText("Selected file");
                ImGui::TextWrapped("%s", PathToUtf8(m_ContentSelected.filename()).c_str());
                std::error_code sizeError;
                const std::uintmax_t size = fs::file_size(m_ContentSelected, sizeError);
                if (!sizeError)
                    ImGui::TextDisabled("%llu bytes", static_cast<unsigned long long>(size));
                if (IsSoundFile(m_ContentSelected) && m_Ctx.audio &&
                    ImGui::Button(m_Ctx.audio->Previewing() ? "Stop audio preview" : "Preview audio"))
                    OpenAsset(m_ContentSelected);
            }
        }
    }
    ImGui::EndChild();
    if (enter) {
        ReleaseContentPreview();
        m_ContentSelected.clear();
        m_ContentDir = *enter;
        RefreshContent();
    }

    // Rename / delete.
    if (!m_RenameTarget.empty())
        ImGui::OpenPopup("Rename");
    if (ImGui::BeginPopupModal("Rename", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetNextItemWidth(Ui::Px(300.0f));
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        const bool enterPressed = ImGui::InputText("##name", &m_RenameText, ImGuiInputTextFlags_EnterReturnsTrue);
        if ((ImGui::Button("Rename") || enterPressed) && !m_RenameText.empty()) {
            (void)RenameContent(m_RenameTarget, m_RenameText); // refusals explain themselves in the status line
            m_RenameTarget.clear();
            RefreshContent();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            m_RenameTarget.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (!m_DeleteTarget.empty())
        ImGui::OpenPopup("Delete?");
    if (ImGui::BeginPopupModal("Delete?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (m_Ctx.project)
            ImGui::Text("Delete '%s'? It moves to Saved/Trash for %d days; Undo (%s) restores it.",
                        PathToUtf8(m_DeleteTarget.filename()).c_str(), kTrashDays, Keys::Label(Keys::Command::Undo));
        else
            ImGui::Text("Delete '%s'? This cannot be undone.", PathToUtf8(m_DeleteTarget.filename()).c_str());
        if (ImGui::Button("Delete")) {
            DeleteContent(m_DeleteTarget);
            m_DeleteTarget.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            m_DeleteTarget.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::End();
}

void Editor::DrawProjectSettings()
{
    if (!m_Ctx.project) {
        m_ShowProjectSettings = false;
        return;
    }
    Ui::PlaceWindow(Ui::WindowSize(460.0f, 300.0f));
    if (!ImGui::Begin("Project Settings", &m_ShowProjectSettings)) {
        ImGui::End();
        return;
    }
    Project&         project = *m_Ctx.project;
    ProjectSettings& s       = project.settings;
    ImGui::TextDisabled("%s", PathToUtf8(project.File()).c_str());
    ImGui::InputText("Name", &s.name);
    if (!IsValidProjectName(s.name))
        ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.5f, 0.3f, 1.0f)), "Letters, digits, '_', '-' and spaces only");

    // Start scene: any scene file below Content/.
    if (ImGui::BeginCombo("Start scene", s.startScene.empty() ? "(none)" : s.startScene.c_str())) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(project.ContentDirectory(), ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = Lower(PathToUtf8(it->path().filename()));
            if (!EndsWith(name, ".scene.json"))
                continue;
            const std::string relative = project.Relative(it->path());
            if (ImGui::Selectable(relative.c_str(), relative == s.startScene))
                s.startScene = relative;
        }
        ImGui::EndCombo();
    }
    // Loading screen of Open Level: a scene with UI canvases (else the built-in text + bar).
    if (ImGui::BeginCombo("Loading screen", s.loadingScreen.empty() ? "(built-in)" : s.loadingScreen.c_str())) {
        if (ImGui::Selectable("(built-in)", s.loadingScreen.empty()))
            s.loadingScreen.clear();
        std::error_code ec;
        for (fs::recursive_directory_iterator it(project.ContentDirectory(), ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = Lower(PathToUtf8(it->path().filename()));
            if (!EndsWith(name, ".scene.json"))
                continue;
            const std::string relative = project.Relative(it->path());
            if (ImGui::Selectable(relative.c_str(), relative == s.loadingScreen))
                s.loadingScreen = relative;
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Shown while Open Level loads: UI canvases of this scene; a progress bar tagged\n"
                          "\"LoadingProgress\" follows the progress");
    int saveVersion = static_cast<int>(s.saveVersion);
    if (ImGui::InputInt("Save version", &saveVersion))
        s.saveVersion = static_cast<std::uint32_t>(std::clamp(saveVersion, 1, 1 << 30));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Written into every save slot. Raise it when the saved data changes: older slots fire\n"
                          "\"On Migrate Save Game\" when they are read, newer ones are refused");
    int size[2] = {static_cast<int>(s.windowWidth), static_cast<int>(s.windowHeight)};
    if (ImGui::InputInt2("Window size", size)) {
        s.windowWidth  = static_cast<std::uint32_t>(std::clamp(size[0], 320, 16384));
        s.windowHeight = static_cast<std::uint32_t>(std::clamp(size[1], 200, 16384));
    }
    ImGui::Checkbox("Fullscreen", &s.fullscreen);
    ImGui::SameLine();
    ImGui::Checkbox("VSync", &s.vsync);
    ImGui::Checkbox("F3 in the game shows the load", &s.loadDisplay);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("A small display with frame rate, processor and graphics card. Off: the key does nothing.");
    ImGui::TextDisabled("Audio mixer: Renderer panel > Audio (stored here too).");
    // Input actions / axes for blueprints (BindableKeyNames).
    if (Ui::Header("Input")) {
        InputMap& input = s.input;
        const auto keyCombo = [&](const char* id, std::string& key) {
            bool changed = false;
            ImGui::SetNextItemWidth(Ui::Px(110.0f));
            if (ImGui::BeginCombo(id, key.c_str())) {
                for (const std::string& k : BindableKeyNames())
                    if (ImGui::Selectable(k.c_str(), k == key)) {
                        key     = k;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            return changed;
        };
        bool changed = false;
        ImGui::SeparatorText("Actions");
        std::optional<std::size_t> removeAction;
        for (std::size_t i = 0; i < input.actions.size(); ++i) {
            InputActionBinding& a = input.actions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(Ui::Px(120.0f));
            changed |= ImGui::InputText("##action", &a.name);
            std::optional<std::size_t> removeKey;
            for (std::size_t k = 0; k < a.keys.size(); ++k) {
                ImGui::PushID(static_cast<int>(k));
                ImGui::SameLine();
                changed |= keyCombo("##key", a.keys[k]);
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                    removeKey = k;
                ImGui::PopID();
            }
            if (removeKey) {
                a.keys.erase(a.keys.begin() + static_cast<std::ptrdiff_t>(*removeKey));
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("+ key")) {
                a.keys.push_back("Space");
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
                removeAction = i;
            ImGui::PopID();
        }
        if (removeAction) {
            input.actions.erase(input.actions.begin() + static_cast<std::ptrdiff_t>(*removeAction));
            changed = true;
        }
        if (ImGui::SmallButton("+ Action")) {
            input.actions.push_back({"Action" + std::to_string(input.actions.size() + 1), {"Space"}});
            changed = true;
        }
        if (const InputMap all = WithFigureActions(input); all.actions.size() > input.actions.size()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("+ Figure keys")) {
                input   = all;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Lists the keys of the ready-made figure (Player Controller), to choose others for this game.\n"
                                  "Players can always change them in the options menu. The sticks of a gamepad always walk and look.");
        }
        ImGui::SeparatorText("Axes");
        std::optional<std::size_t> removeAxis;
        for (std::size_t i = 0; i < input.axes.size(); ++i) {
            InputAxisBinding& a = input.axes[i];
            ImGui::PushID(static_cast<int>(i) + 1000);
            ImGui::SetNextItemWidth(Ui::Px(120.0f));
            changed |= ImGui::InputText("##axis", &a.name);
            ImGui::SameLine();
            if (ImGui::SmallButton("+ key")) {
                a.keys.push_back({"W", 1.0f});
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x"))
                removeAxis = i;
            std::optional<std::size_t> removeKey;
            for (std::size_t k = 0; k < a.keys.size(); ++k) {
                ImGui::PushID(static_cast<int>(k));
                ImGui::Indent();
                changed |= keyCombo("##key", a.keys[k].key);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(Ui::Px(70.0f));
                changed |= ImGui::DragFloat("Scale", &a.keys[k].scale, 0.05f, -10.0f, 10.0f, "%.2f");
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                    removeKey = k;
                ImGui::Unindent();
                ImGui::PopID();
            }
            if (removeKey) {
                a.keys.erase(a.keys.begin() + static_cast<std::ptrdiff_t>(*removeKey));
                changed = true;
            }
            ImGui::PopID();
        }
        if (removeAxis) {
            input.axes.erase(input.axes.begin() + static_cast<std::ptrdiff_t>(*removeAxis));
            changed = true;
        }
        if (ImGui::SmallButton("+ Axis")) {
            input.axes.push_back({"Axis" + std::to_string(input.axes.size() + 1), {{"W", 1.0f}, {"S", -1.0f}}});
            changed = true;
        }
        ImGui::TextDisabled("Right-click a key of an action to remove it. Used from the next Play.");
        m_ProjectDirty |= changed;
    }
    // Navigation: voxel / tile settings, agent profiles (one navmesh each), area types.
    if (Ui::Header("Navigation")) {
        NavSettings& nav     = s.navigation;
        bool         changed = false;
        ImGui::PushID("navigation");
        changed |= ImGui::DragFloat("Cell size", &nav.cellSize, 0.005f, 0.02f, 4.0f, "%.3f m");
        changed |= ImGui::DragFloat("Cell height", &nav.cellHeight, 0.005f, 0.01f, 4.0f, "%.3f m");
        int tileSize = static_cast<int>(nav.tileSize);
        if (ImGui::SliderInt("Tile size", &tileSize, 16, 255, "%d cells")) {
            nav.tileSize = static_cast<std::uint32_t>(tileSize);
            changed      = true;
        }
        changed |= ImGui::DragFloat("Edge max length", &nav.edgeMaxLength, 0.1f, 0.0f, 1000.0f, "%.1f m");
        changed |= ImGui::DragFloat("Edge max error", &nav.edgeMaxError, 0.01f, 0.1f, 10.0f, "%.2f cells");
        changed |= ImGui::DragFloat("Region min size", &nav.regionMinSize, 0.1f, 0.0f, 150.0f, "%.1f cells");
        changed |= ImGui::DragFloat("Region merge size", &nav.regionMergeSize, 0.1f, 0.0f, 150.0f, "%.1f cells");
        int limits[3] = {static_cast<int>(nav.maxTiles), static_cast<int>(nav.maxObstacles), static_cast<int>(nav.maxAgents)};
        if (ImGui::InputInt3("Max tiles / obstacles / agents", limits)) {
            nav.maxTiles     = static_cast<std::uint32_t>(std::max(limits[0], 0));
            nav.maxObstacles = static_cast<std::uint32_t>(std::max(limits[1], 0));
            nav.maxAgents    = static_cast<std::uint32_t>(std::max(limits[2], 0));
            changed          = true;
        }
        ImGui::SeparatorText("Agent profiles");
        for (std::size_t i = 0; i < nav.profiles.size(); ++i) {
            NavAgentProfile& p = nav.profiles[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(Ui::Px(110.0f));
            changed |= ImGui::InputText("##name", &p.name);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Ui::Px(200.0f));
            float shape[2] = {p.radius, p.height};
            if (ImGui::DragFloat2("radius / height", shape, 0.01f, 0.05f, 50.0f, "%.2f")) {
                p.radius = shape[0], p.height = shape[1];
                changed  = true;
            }
            ImGui::SetNextItemWidth(Ui::Px(110.0f));
            ImGui::Dummy(Ui::Px(ImVec2(110.0f, 0.0f)));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Ui::Px(200.0f));
            float climb[2] = {p.maxClimb, p.maxSlope};
            if (ImGui::DragFloat2("step / slope", climb, 0.01f, 0.0f, 89.0f, "%.2f")) {
                p.maxClimb = climb[0], p.maxSlope = climb[1];
                changed    = true;
            }
            ImGui::SameLine();
            if (nav.profiles.size() > 1 && ImGui::SmallButton("x")) {
                nav.profiles.erase(nav.profiles.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (nav.profiles.size() < kNavMaxProfiles && ImGui::SmallButton("+ Profile")) {
            nav.profiles.push_back(NavAgentProfile{.name = "Profile " + std::to_string(nav.profiles.size() + 1)});
            changed = true;
        }
        ImGui::SeparatorText("Areas");
        for (std::size_t i = 0; i < nav.areas.size(); ++i) {
            NavAreaType& a = nav.areas[i];
            ImGui::PushID(static_cast<int>(1000 + i));
            ImGui::ColorEdit3("##color", &a.color.x, ImGuiColorEditFlags_NoInputs);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Ui::Px(130.0f));
            ImGui::BeginDisabled(i == 0); // "Default" stays
            changed |= ImGui::InputText("##name", &a.name);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Ui::Px(90.0f));
            changed |= ImGui::DragFloat("cost", &a.cost, 0.05f, 1.0f, 10000.0f, "%.2f");
            if (i > 0) {
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) {
                    nav.areas.erase(nav.areas.begin() + static_cast<std::ptrdiff_t>(i));
                    changed = true;
                    ImGui::PopID();
                    break;
                }
            }
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        }
        if (nav.areas.size() < kNavMaxAreas && ImGui::SmallButton("+ Area")) {
            nav.areas.push_back(NavAreaType{.name = "Area " + std::to_string(nav.areas.size()), .cost = 2.0f});
            changed = true;
        }
        ImGui::TextDisabled("\"%s\" (Nav Area) removes the surface.", std::string(kNavAreaBlocked).c_str());
        m_ProjectDirty |= changed;
        // Costs / colors apply at once; voxel, profile and area-list changes rebuild every navmesh.
        if (m_Ctx.navigation) {
            NavSettings next = nav;
            SanitizeNavSettings(next);
            const bool rebuild = next.BuildHash() != m_Ctx.navigation->Settings().BuildHash() ||
                                 next.maxObstacles != m_Ctx.navigation->Settings().maxObstacles ||
                                 next.maxAgents != m_Ctx.navigation->Settings().maxAgents;
            if (!rebuild && !(next == m_Ctx.navigation->Settings()))
                m_Ctx.navigation->SetSettings(next);
            ImGui::BeginDisabled(!rebuild || ImGui::IsAnyItemActive());
            if (ImGui::Button("Apply (rebuilds the navmesh)"))
                m_Ctx.navigation->SetSettings(next);
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    if (Ui::Header("Pak signing")) {
        ImGui::PushID("signing");
        if (const std::optional<PakPublicKey> key = ParsePakKeyHex(s.pakPublicKey)) {
            std::error_code ec;
            const fs::path  file    = PakKeyFile(*key);
            const bool      present = fs::is_regular_file(file, ec);
            ImGui::TextWrapped("Packaged paks are signed; the player refuses others. Public key: %s", s.pakPublicKey.c_str());
            if (present)
                ImGui::TextDisabled("Private key: %s (keep a backup; copy it to build machines)", PathToUtf8(file).c_str());
            else
                ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.5f, 0.3f, 1.0f)), "The private key is not on this machine (%s): packaging fails",
                                   PathToUtf8(file).c_str());
            if (ImGui::Button("Stop signing")) {
                s.pakPublicKey.clear();
                m_ProjectDirty = true;
            }
        } else {
            ImGui::TextWrapped("Paks are not signed: players accept any Content.upak next to the game.");
            if (ImGui::Button("Create signing key")) {
                std::string error;
                if (CreatePakSigningKey(project, &error)) {
                    m_ProjectDirty = true;
                    m_Status       = "Created a pak signing key (save the project)";
                } else
                    m_Status = "Signing key: " + error;
            }
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    ImGui::BeginDisabled(!IsValidProjectName(s.name));
    if (ImGui::Button("Save")) {
        std::string error;
        const bool  saved = project.Save(&error);
        m_ProjectDirty    = m_ProjectDirty && !saved;
        m_Status          = saved ? "Project saved" : "Project save failed: " + error;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Reload from file"))
        if (const auto loaded = Project::Load(project.File())) {
            project.settings = loaded->settings;
            if (m_Ctx.audio)
                m_Ctx.audio->Apply(project.settings.audio);
            if (m_Ctx.navigation)
                m_Ctx.navigation->SetSettings(project.settings.navigation);
            m_ProjectDirty = false;
        }
    ImGui::End();
}


// --- Blueprint types (enums, structs, interfaces) ------------------------------------------------

void Editor::OpenTypeFile(const fs::path& file)
{
    m_ShowTypes = true;
    if (!CanOpenIn(m_BlueprintType, file, m_Status))
        return;
    const std::string name = Lower(PathToUtf8(file.filename()));
    try {
        BlueprintTypeDef def;
        if (EndsWith(name, ".uenum"))
            def = ScriptRegistry::LoadEnumFile(file);
        else if (EndsWith(name, ".ustruct"))
            def = ScriptRegistry::LoadStructFile(file);
        else
            def = ScriptRegistry::LoadInterfaceFile(file);
        m_BlueprintType.Open(NormalFile(file), std::move(def));
    } catch (const std::exception& e) {
        m_Status = std::string("Cannot open: ") + e.what();
    }
}

void Editor::WriteBlueprintType() const
{
    std::visit(
        [&](const auto& def) {
            using T = std::decay_t<decltype(def)>;
            if constexpr (std::is_same_v<T, ScriptEnum>)
                ScriptRegistry::SaveEnumFile(m_BlueprintType.File(), def);
            else if constexpr (std::is_same_v<T, ScriptStructDef>)
                ScriptRegistry::SaveStructFile(m_BlueprintType.File(), def);
            else
                ScriptRegistry::SaveInterfaceFile(m_BlueprintType.File(), def);
        },
        m_BlueprintType.state);
}

bool Editor::SaveBlueprintType()
{
    const fs::path file = m_BlueprintType.File();
    try {
        WriteBlueprintType();
    } catch (const std::exception& e) {
        m_Status = std::string("Save failed: ") + e.what();
        return false;
    }
    m_BlueprintType.MarkSaved();
    const std::vector<std::string> problems = ReloadScriptRegistry();
    m_Status = problems.empty() ? "Saved " + PathToUtf8(file.filename()) : "Saved (with problems, see Blueprint Types)";
    return true;
}

bool Editor::SavePhysicsMaterialWindow()
{
    std::string error;
    if (!SavePhysicsMaterial(m_PhysicsMaterial.File(), m_PhysicsMaterial.state, &error)) {
        m_Status = error;
        return false;
    }
    m_PhysicsMaterial.MarkSaved();
    m_Status = "Saved " + PathToUtf8(m_PhysicsMaterial.File().filename()); // the physics reloads it
    return true;
}

bool Editor::SaveSoundCueWindow()
{
    std::string error;
    if (!SaveSoundCue(m_SoundCue.File(), m_SoundCue.state, &error)) {
        m_Status = error;
        return false;
    }
    m_SoundCue.MarkSaved();
    m_Status = "Saved " + PathToUtf8(m_SoundCue.File().filename()); // the audio system reloads it
    return true;
}

bool Editor::DrawBlueprintTypes()
{
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    Ui::PlaceWindow(ImVec2(center.x - 700.0f, center.y - 60.0f), Ui::WindowSize(620.0f, 360.0f));
    if (!ImGui::Begin("Blueprint Types", &m_ShowTypes)) {
        ImGui::End();
        return false;
    }
    // Left: everything the registry knows (from the project's files).
    if (ImGui::BeginChild("##typelist", Ui::Px(ImVec2(200.0f, 0.0f)), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        const auto entry = [&](const char* tag, const std::string& name, const fs::path& file) {
            const bool selected = m_BlueprintType.IsOpen() && m_BlueprintType.File() == file;
            if (ImGui::Selectable(std::format("{} {}##{}", tag, name, PathToUtf8(file)).c_str(), selected) && !file.empty())
                OpenTypeFile(file);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", file.empty() ? "registered in code" : PathToUtf8(file).c_str());
        };
        ImGui::SeparatorText("Enums");
        for (const std::string& n : ScriptRegistry::EnumNames())
            entry("E", n, ScriptRegistry::FindEnum(n)->file);
        ImGui::SeparatorText("Structs");
        for (const std::string& n : ScriptRegistry::StructNames())
            entry("S", n, ScriptRegistry::FindStruct(n)->file);
        ImGui::SeparatorText("Interfaces");
        for (const std::string& n : ScriptRegistry::InterfaceNames())
            entry("I", n, ScriptRegistry::FindInterface(n)->file);
        ImGui::SeparatorText("Libraries");
        for (const std::string& n : ScriptRegistry::LibraryNames())
            if (ImGui::Selectable(("L " + n).c_str()))
                OpenAsset(ScriptRegistry::FindLibrary(n)->file);
        ImGui::Spacing();
        if (ImGui::SmallButton("Reload all"))
            ReloadScriptRegistry();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##typeedit");
    if (!m_BlueprintType.IsOpen()) {
        ImGui::TextDisabled("Pick a type, or create one in the Content browser (+ New).");
    } else {
        BlueprintTypeDef& def = m_BlueprintType.state;
        ImGui::TextDisabled("%s%s", PathToUtf8(m_BlueprintType.File()).c_str(), m_BlueprintType.Dirty() ? " *" : "");
        bool changed = false;
        // A parameter list (interface functions).
        const auto params = [&](const char* title, std::vector<ScriptParam>& list, int base) {
            ImGui::TextDisabled("%s", title);
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < list.size(); ++i) {
                ImGui::PushID(base + static_cast<int>(i));
                ImGui::SetNextItemWidth(Ui::Px(110.0f));
                changed |= ImGui::InputText("##p", &list[i].name);
                ImGui::SameLine();
                changed |= ScriptGraphEditor::EditType("##t", list[i].type, 110.0f);
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                    remove = i;
                ImGui::PopID();
            }
            if (remove) {
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(*remove));
                changed = true;
            }
            ImGui::PushID(base + 999);
            if (ImGui::SmallButton("+")) {
                list.push_back({"Value" + std::to_string(list.size() + 1), PinType::Float});
                changed = true;
            }
            ImGui::PopID();
        };
        if (auto* e = std::get_if<ScriptEnum>(&def)) {
            ImGui::Text("Enum %s", e->name.c_str());
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < e->values.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                ImGui::Text("%2zu", i);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(Ui::Px(180.0f));
                changed |= ImGui::InputText("##v", &e->values[i]);
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                    remove = i;
                ImGui::PopID();
            }
            if (remove) {
                e->values.erase(e->values.begin() + static_cast<std::ptrdiff_t>(*remove));
                changed = true;
            }
            if (ImGui::SmallButton("+ Value")) {
                e->values.push_back("Value" + std::to_string(e->values.size()));
                changed = true;
            }
            ImGui::TextDisabled("Values are stored by index: removing one shifts the later ones.");
        } else if (auto* st = std::get_if<ScriptStructDef>(&def)) {
            ImGui::Text("Struct %s", st->name.c_str());
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < st->fields.size(); ++i) {
                ScriptStructField& f = st->fields[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(Ui::Px(120.0f));
                changed |= ImGui::InputText("##f", &f.name);
                ImGui::SameLine();
                if (ScriptGraphEditor::EditType("##t", f.type, 110.0f)) {
                    f.value = DefaultValue(f.type);
                    changed = true;
                }
                ImGui::SameLine();
                if (f.type.kind != PinKind::Entity)
                    changed |= ScriptGraphEditor::EditValue("##d", f.value, f.type, 140.0f);
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                    remove = i;
                ImGui::PopID();
            }
            if (remove) {
                st->fields.erase(st->fields.begin() + static_cast<std::ptrdiff_t>(*remove));
                changed = true;
            }
            if (ImGui::SmallButton("+ Field")) {
                st->fields.push_back({"Field" + std::to_string(st->fields.size() + 1), PinType::Float, 0.0f});
                changed = true;
            }
        } else if (auto* in = std::get_if<ScriptInterface>(&def)) {
            ImGui::Text("Interface %s", in->name.c_str());
            std::optional<std::size_t> remove;
            for (std::size_t i = 0; i < in->functions.size(); ++i) {
                ScriptInterfaceFunction& f = in->functions[i];
                ImGui::PushID(static_cast<int>(i) * 10000);
                ImGui::SetNextItemWidth(Ui::Px(160.0f));
                changed |= ImGui::InputText("##fn", &f.name);
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                    remove = i;
                ImGui::Indent();
                params("Inputs", f.inputs, 1000);
                params("Outputs", f.outputs, 2000);
                ImGui::Unindent();
                ImGui::PopID();
            }
            if (remove) {
                in->functions.erase(in->functions.begin() + static_cast<std::ptrdiff_t>(*remove));
                changed = true;
            }
            if (ImGui::SmallButton("+ Function")) {
                in->functions.push_back({"Function" + std::to_string(in->functions.size() + 1), {}, {}});
                changed = true;
            }
            ImGui::TextDisabled("Blueprints implementing it need matching functions (Compile shows them).");
        }
        ImGui::Separator();
        ImGui::BeginDisabled(!m_BlueprintType.Dirty());
        if (ImGui::Button("Save"))
            (void)SaveBlueprintType();
        ImGui::SameLine();
        if (ImGui::Button("Revert"))
            m_BlueprintType.Revert();
        ImGui::EndDisabled();
        ImGui::SameLine();
        UndoRedoButtons(m_BlueprintType);
        // Problems of all definitions.
        for (const std::string& problem : ScriptRegistry::Validate())
            ImGui::TextColored(Ui::Readable(ImVec4(1.0f, 0.5f, 0.35f, 1.0f)), "%s", problem.c_str());
    }
    ImGui::EndChild();
    const bool focused = FinishAssetWindow(m_BlueprintType, [this] { return SaveBlueprintType(); });
    ImGui::End();
    return focused;
}

bool Editor::DrawPhysicsMaterial()
{
    Ui::PlaceWindow(Ui::WindowSize(360.0f, 200.0f));
    const std::string title = "Physics Material" + std::string(m_PhysicsMaterial.Dirty() ? " *" : "") + "###physicsmaterial";
    if (!ImGui::Begin(title.c_str(), &m_ShowPhysicsMaterial)) {
        ImGui::End();
        return false;
    }
    ImGui::TextDisabled("%s", PathToUtf8(m_PhysicsMaterial.File().filename()).c_str());
    PhysicsMaterialData& m = m_PhysicsMaterial.state;
    ImGui::InputText("Surface", &m.surface);
    ImGui::DragFloat("Friction", &m.friction, 0.005f, 0.0f, 10.0f, "%.3f");
    ImGui::DragFloat("Restitution", &m.restitution, 0.005f, 0.0f, 1.0f, "%.3f");
    ImGui::SliderFloat("Sound absorption", &m.absorption, 0.0f, 1.0f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Share of a sound a path through this surface loses (audio occlusion)");
    ImGui::TextDisabled("Contacts: friction sqrt(a * b), restitution max(a, b).");
    ImGui::BeginDisabled(!m_PhysicsMaterial.Dirty());
    if (ImGui::Button("Save"))
        (void)SavePhysicsMaterialWindow();
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
        m_PhysicsMaterial.Revert();
    ImGui::EndDisabled();
    ImGui::SameLine();
    UndoRedoButtons(m_PhysicsMaterial);
    const bool focused = FinishAssetWindow(m_PhysicsMaterial, [this] { return SavePhysicsMaterialWindow(); });
    ImGui::End();
    return focused;
}

bool Editor::DrawSoundCue()
{
    Ui::PlaceWindow(Ui::WindowSize(560.0f, 380.0f));
    const std::string title = "Sound Cue" + std::string(m_SoundCue.Dirty() ? " *" : "") + "###soundcue";
    if (!ImGui::Begin(title.c_str(), &m_ShowSoundCue)) {
        ImGui::End();
        return false;
    }
    ImGui::TextDisabled("%s", PathToUtf8(m_SoundCue.File().filename()).c_str());
    SoundCue& cue = m_SoundCue.state;
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("variants", 5, flags)) {
        ImGui::TableSetupColumn("Sound", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("Weight");
        ImGui::TableSetupColumn("Volume");
        ImGui::TableSetupColumn("Pitch");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, Ui::Px(24.0f));
        ImGui::TableHeadersRow();
        std::optional<std::size_t> remove;
        for (std::size_t i = 0; i < cue.variants.size(); ++i) {
            SoundCueVariant& v = cue.variants[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("...")) {
                m_SoundCueVariant = i;
                m_DialogPurpose   = DialogPurpose::AssignCueSound;
                m_FileDialog->Open("Choose sound", FileDialog::Mode::Open,
                                   v.sound.empty() ? m_SoundCue.File().parent_path() : PathFromUtf8(v.sound).parent_path(),
                                   {".wav", ".ogg", ".mp3", ".flac"});
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(v.sound.empty() ? "(none)" : PathToUtf8(PathFromUtf8(v.sound).filename()).c_str());
            if (ImGui::IsItemHovered() && !v.sound.empty())
                ImGui::SetTooltip("%s", v.sound.c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::DragFloat("##w", &v.weight, 0.01f, 0.0f, 100.0f, "%.2f");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::DragFloat("##v", &v.volume, 0.005f, 0.0f, 4.0f, "%.2f");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::DragFloat("##p", &v.pitch, 0.005f, 0.01f, 16.0f, "%.2f");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x"))
                remove = i;
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (remove) {
            cue.variants.erase(cue.variants.begin() + static_cast<std::ptrdiff_t>(*remove));
        }
    }
    if (ImGui::Button("+ Add variant")) {
        cue.variants.push_back({});
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(or drop sounds from the Content browser here)");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kContentPayload)) {
            const fs::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
            if (IsSoundFile(file)) {
                cue.variants.push_back({.sound = PathToUtf8(file.lexically_normal())});
            }
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::Separator();
    ImGui::DragFloatRange2("Random volume", &cue.volumeMin, &cue.volumeMax, 0.005f, 0.0f, 4.0f, "%.2f", "%.2f",
                                      ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloatRange2("Random pitch", &cue.pitchMin, &cue.pitchMax, 0.005f, 0.01f, 4.0f, "%.2f", "%.2f",
                                      ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("No repeat", &cue.noRepeat);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("With two or more variants, never the same one twice in a row");
    int priority = cue.priority;
    if (ImGui::SliderInt("Priority", &priority, 0, 255)) {
        cue.priority = static_cast<std::uint8_t>(priority);
    }
    int instances = static_cast<int>(cue.maxInstances);
    if (ImGui::DragInt("Max instances", &instances, 0.1f, 0, 1024, instances == 0 ? "unlimited" : "%d")) {
        cue.maxInstances = static_cast<std::uint32_t>(std::max(instances, 0));
    }
    int mode = cue.limitMode == VoiceLimitMode::Reject ? 1 : 0;
    if (ImGui::Combo("When full", &mode, "Steal the least important\0Reject the new one\0")) {
        cue.limitMode = mode == 1 ? VoiceLimitMode::Reject : VoiceLimitMode::Steal;
    }
    ImGui::Separator();
    ImGui::BeginDisabled(!m_SoundCue.Dirty());
    if (ImGui::Button("Save"))
        (void)SaveSoundCueWindow();
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
        m_SoundCue.Revert();
    ImGui::EndDisabled();
    ImGui::SameLine();
    UndoRedoButtons(m_SoundCue);
    if (m_Ctx.audio) {
        ImGui::SameLine();
        ImGui::BeginDisabled(m_SoundCue.Dirty());
        if (ImGui::Button(m_Ctx.audio->Previewing() ? "Stop" : "Play")) {
            if (m_Ctx.audio->Previewing())
                m_Ctx.audio->StopPreview();
            else
                m_Ctx.audio->Preview(m_SoundCue.File()); // a new variant each time
        }
        ImGui::EndDisabled();
        if (m_SoundCue.Dirty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Save first: the preview plays the saved cue");
    }
    const bool focused = FinishAssetWindow(m_SoundCue, [this] { return SaveSoundCueWindow(); });
    ImGui::End();
    return focused;
}

fs::path Editor::CreatePrefabVariantOf(const fs::path& base)
{
    const fs::path file =
        UniquePath(base.parent_path(), PathToUtf8(base.stem()) + "_Variant", std::string(kPrefabExtension));
    try {
        CreatePrefabVariant(file, base);
    } catch (const std::exception& e) {
        m_Status = e.what();
        ENGINE_ERROR("{}", m_Status);
        return {};
    }
    m_Status = "Variant " + PathToUtf8(file.filename());
    RefreshContent();
    return file;
}

fs::path Editor::CreateChildBlueprint(const fs::path& parent)
{
    const fs::path file = UniquePath(parent.parent_path(), PathToUtf8(parent.stem()) + "_Child", ".ugraph");
    try {
        const ScriptGraph base = LoadScriptGraph(parent);
        if (base.library)
            throw std::runtime_error("A library cannot be a parent class");
        ScriptGraph child;
        child.parent = ScriptParentPath(file, parent);
        SaveScriptGraph(file, child);
    } catch (const std::exception& e) {
        m_Status = e.what();
        ENGINE_ERROR("{}", m_Status);
        return {};
    }
    m_Status = "Child blueprint " + PathToUtf8(file.filename());
    RefreshContent();
    if (m_Graphs->Open(file)) {
        m_ShowBlueprint = true;
        m_Graphs->Focus();
    }
    return file;
}

} // namespace Engine
