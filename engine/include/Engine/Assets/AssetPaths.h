#pragma once
// The single list of file paths stored in asset files. Scene serialization (relative <-> absolute),
// prefab patches, scene preparation (models to load), the content cooker (missing / unpackaged
// files, texture kinds) and the editor's reference repair after a move or rename all find paths
// through these visitors, so a new path-bearing field is added here once.
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string_view>
#include <utility>

namespace Engine {

// What a stored path is relative to (absolute paths stay absolute).
enum class StoredPathBase : std::uint8_t {
    File,    // the folder of the file holding it (scene, prefab, effect, graph parent, glTF uri, ...)
    Project, // the project root (blueprint class references and asset pin defaults)
};

enum class StoredPathKind : std::uint8_t {
    File,  // a plain UTF-8 path string
    Model, // a scene model reference object ({"file"} / {"primitive"} / {"handle"}); its "file" is the path
    Uri,   // a glTF uri: percent-encoded (data: and other scheme URIs are not visited)
    ColorImage,  // image files with the texture kind the cooker uses (UI images, decal textures)
    NormalImage,
    LinearImage,
};

struct StoredPathInfo {
    StoredPathBase base = StoredPathBase::File;
    StoredPathKind kind = StoredPathKind::File;
};

// value: the JSON string holding the path (Model: the reference object). Only non-empty strings
// (and model objects) are visited; the visitor may replace the value.
using StoredPathVisitor      = std::function<void(nlohmann::json& value, const StoredPathInfo& info)>;
using ConstStoredPathVisitor = std::function<void(const nlohmann::json& value, const StoredPathInfo& info)>;

// Every path of one scene / prefab entity JSON or an override patch of one (component fields; the
// file-only "prefab" instance record is part of the document, see VisitDocumentPaths).
void VisitEntityPaths(nlohmann::json& entity, const StoredPathVisitor& visit);
void VisitEntityPaths(const nlohmann::json& entity, const ConstStoredPathVisitor& visit);

// Asset files that store paths, recognized by name.
enum class StoredPathDocument : std::uint8_t {
    None,
    Scene, // scenes (*.scene.json, legacy *.json in a "Scenes" folder) and prefabs (*.uprefab)
    Blueprint,
    Gltf,
    SoundCue,
    ParticleEffect,
    AnimGraph,
    Material,
    MaterialInstance,
    Terrain, // the JSON settings of a binary .uterrain (TerrainFileSettings)
};
[[nodiscard]] StoredPathDocument StoredPathDocumentOf(const std::filesystem::path& file);
// Every path of a whole document of that type (malformed parts are skipped).
void VisitDocumentPaths(StoredPathDocument type, nlohmann::json& document, const StoredPathVisitor& visit);

// Blueprint node input pins whose default is an asset path relative to the project root
// (Play Sound's "Sound", Spawn Prefab's "Prefab", ...): node type -> pin name.
[[nodiscard]] std::span<const std::pair<std::string_view, std::string_view>> AssetPathPins();
[[nodiscard]] bool IsAssetPathPin(std::string_view nodeType, std::string_view pin);

} // namespace Engine
