#include "Engine/Assets/AssetPaths.h"

#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Particles/ParticleEffect.h"
#include "Engine/Terrain/TerrainData.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace Engine {

using json = nlohmann::json;

namespace {

constexpr StoredPathInfo kFile{StoredPathBase::File, StoredPathKind::File};
constexpr StoredPathInfo kModel{StoredPathBase::File, StoredPathKind::Model};
constexpr StoredPathInfo kColor{StoredPathBase::File, StoredPathKind::ColorImage};
constexpr StoredPathInfo kNormal{StoredPathBase::File, StoredPathKind::NormalImage};
constexpr StoredPathInfo kLinear{StoredPathBase::File, StoredPathKind::LinearImage};
constexpr StoredPathInfo kProject{StoredPathBase::Project, StoredPathKind::File};
constexpr StoredPathInfo kUri{StoredPathBase::File, StoredPathKind::Uri};

constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kAssetPins{{
    {"Audio.PlaySound", "Sound"},
    {"Audio.PlaySoundAt", "Sound"},
    {"Particles.SpawnAt", "Effect"},
    {"Decal.SpawnAt", "Texture"},
    {"Sprite.SetImage", "Image"},
    {"Material.Set", "Material"},
    {"Entity.SpawnPrefab", "Prefab"},
    {"Game.OpenLevel", "Scene"},
    {"Level.LoadStream", "Level"},
    {"Level.UnloadStream", "Level"},
    {"Level.IsLoaded", "Level"},
    {"Asset.LoadModelAsync", "File"},
}};

std::string Lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool EndsWith(std::string_view s, std::string_view suffix)
{
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

template <class Json>
Json* Member(Json& j, std::string_view key)
{
    if (!j.is_object())
        return nullptr;
    const auto it = j.find(key);
    return it == j.end() ? nullptr : &*it;
}

template <class Json>
Json* At(Json& j, std::initializer_list<std::string_view> keys)
{
    Json* p = &j;
    for (const std::string_view key : keys)
        if (!(p = Member(*p, key)))
            return nullptr;
    return p;
}

// A non-empty string: visited.
template <class Json, class Visit>
void Leaf(Json* value, const StoredPathInfo& info, Visit& visit)
{
    if (value && value->is_string() && !value->template get_ref<const std::string&>().empty())
        visit(*value, info);
}

template <class Json, class Visit>
void EntityPaths(Json& entity, Visit& visit)
{
    if (!entity.is_object())
        return;
    for (const char* component : {"mesh", "modelInstance"})
        if (Json* model = At(entity, {component, "model"}); model && model->is_object())
            visit(*model, kModel);
    Leaf(At(entity, {"script", "graph"}), kFile, visit);
    Leaf(At(entity, {"audioSource", "sound"}), kFile, visit);
    Leaf(At(entity, {"particleSystem", "effect"}), kFile, visit);
    Leaf(At(entity, {"decal", "albedo"}), kColor, visit);
    Leaf(At(entity, {"decal", "normal"}), kNormal, visit);
    Leaf(At(entity, {"decal", "mask"}), kLinear, visit);
    Leaf(At(entity, {"decal", "emissive"}), kColor, visit);
    Leaf(At(entity, {"sprite", "image"}), kColor, visit);
    Leaf(At(entity, {"tileMap", "image"}), kColor, visit);
    Leaf(At(entity, {"animationController", "graph"}), kFile, visit);
    Leaf(At(entity, {"aiController", "behavior"}), kFile, visit);
    Leaf(At(entity, {"terrain", "data"}), kFile, visit);
    Leaf(At(entity, {"uiWidget", "image"}), kColor, visit);
    Leaf(At(entity, {"levelStreamingVolume", "level"}), kFile, visit);
    Leaf(At(entity, {"collider", "material"}), kFile, visit);
    if (Json* materials = At(entity, {"collider", "meshMaterials"}); materials && materials->is_object())
        for (auto& path : *materials)
            Leaf(&path, kFile, visit);
    if (Json* materials = At(entity, {"materialOverrides", "materials"}); materials && materials->is_array())
        for (auto& path : *materials)
            Leaf(&path, kFile, visit);
    Leaf(At(entity, {"prefabInstance", "file"}), kFile, visit); // undo snapshots only (files: the prefab record)
}

template <class Json, class Visit>
void ForEach(Json* list, Visit&& each)
{
    if (list && list->is_array())
        for (auto& item : *list)
            each(item);
}

void ScenePaths(json& document, const StoredPathVisitor& visit)
{
    ForEach(Member(document, "entities"), [&](json& entity) {
        EntityPaths(entity, visit);
        json* prefab = Member(entity, "prefab");
        if (!prefab || !prefab->is_object())
            return;
        Leaf(Member(*prefab, "file"), kFile, visit);
        if (json* overrides = Member(*prefab, "overrides"); overrides && overrides->is_object())
            for (json& patch : *overrides)
                EntityPaths(patch, visit);
    });
}

void BlueprintPaths(json& document, const StoredPathVisitor& visit)
{
    Leaf(Member(document, "parent"), kFile, visit);
    ForEach(Member(document, "nodes"), [&](json& node) {
        if (!node.is_object())
            return;
        const json* typeValue = Member(node, "type");
        if (!typeValue || !typeValue->is_string())
            return;
        const std::string& type = typeValue->get_ref<const std::string&>();
        if (type == "Class.IsA" || type == "Class.CastTo")
            Leaf(Member(node, "param"), kProject, visit);
        json* defaults = Member(node, "defaults");
        if (!defaults || !defaults->is_object())
            return;
        for (auto it = defaults->begin(); it != defaults->end(); ++it)
            if (IsAssetPathPin(type, it.key()))
                Leaf(Member(it.value(), "value"), kProject, visit);
    });
}

void GltfPaths(json& document, const StoredPathVisitor& visit)
{
    for (const char* list : {"buffers", "images"})
        ForEach(Member(document, list), [&](json& entry) {
            json* uri = Member(entry, "uri");
            if (uri && uri->is_string() && uri->get_ref<const std::string&>().find(':') == std::string::npos)
                Leaf(uri, kUri, visit);
        });
}

void AnimGraphPaths(json& document, const StoredPathVisitor& visit)
{
    ForEach(Member(document, "layers"), [&](json& layer) {
        ForEach(Member(layer, "states"), [&](json& state) {
            ForEach(Member(state, "notifies"), [&](json& notify) {
                Leaf(Member(notify, "sound"), kFile, visit);
                Leaf(Member(notify, "effect"), kFile, visit);
            });
        });
    });
    Leaf(Member(document, "previewModel"), kFile, visit);
    ForEach(Member(document, "animationSources"), [&](json& source) {
        Leaf(source.is_object() ? Member(source, "path") : &source, kFile, visit);
    });
}

// Material parameter values (graph parameters, instance overrides): a texture's file.
void TextureValue(json& value, const StoredPathVisitor& visit)
{
    const json* type = Member(value, "type");
    if (type && type->is_string() && type->get_ref<const std::string&>() == ToString(MaterialParameterType::Texture))
        Leaf(Member(value, "texture"), kFile, visit);
}

void MaterialPaths(json& document, const StoredPathVisitor& visit)
{
    ForEach(Member(document, "parameters"), [&](json& parameter) { TextureValue(parameter, visit); });
    ForEach(Member(document, "nodes"), [&](json& node) {
        const json* type = Member(node, "type");
        if (!type || !type->is_string())
            return;
        const MaterialNodeDesc* desc = FindMaterialNodeType(type->get_ref<const std::string&>());
        if (desc && (desc->param == MaterialNodeParam::Texture || desc->param == MaterialNodeParam::Function))
            Leaf(Member(node, "param"), kFile, visit);
    });
}

} // namespace

void VisitEntityPaths(json& entity, const StoredPathVisitor& visit)
{
    EntityPaths(entity, visit);
}

void VisitEntityPaths(const json& entity, const ConstStoredPathVisitor& visit)
{
    EntityPaths(entity, visit);
}

StoredPathDocument StoredPathDocumentOf(const std::filesystem::path& file)
{
    const std::string name = Lower(PathToUtf8(file.filename()));
    if (EndsWith(name, ".scene.json") || EndsWith(name, ".uprefab") ||
        (EndsWith(name, ".json") && Lower(PathToUtf8(file.parent_path().filename())) == "scenes"))
        return StoredPathDocument::Scene;
    if (EndsWith(name, ".ugraph"))
        return StoredPathDocument::Blueprint;
    if (EndsWith(name, ".gltf"))
        return StoredPathDocument::Gltf;
    if (EndsWith(name, kSoundCueExtension))
        return StoredPathDocument::SoundCue;
    if (EndsWith(name, kParticleEffectExtension))
        return StoredPathDocument::ParticleEffect;
    if (EndsWith(name, ".uanim"))
        return StoredPathDocument::AnimGraph;
    if (EndsWith(name, ".umat") || EndsWith(name, ".umatfn"))
        return StoredPathDocument::Material;
    if (EndsWith(name, ".uminst"))
        return StoredPathDocument::MaterialInstance;
    if (EndsWith(name, kTerrainExtension))
        return StoredPathDocument::Terrain;
    return StoredPathDocument::None;
}

void VisitDocumentPaths(StoredPathDocument type, json& document, const StoredPathVisitor& visit)
{
    if (!document.is_object())
        return;
    switch (type) {
    case StoredPathDocument::None: break;
    case StoredPathDocument::Scene: ScenePaths(document, visit); break;
    case StoredPathDocument::Blueprint: BlueprintPaths(document, visit); break;
    case StoredPathDocument::Gltf: GltfPaths(document, visit); break;
    case StoredPathDocument::SoundCue:
        ForEach(Member(document, "variants"), [&](json& variant) { Leaf(Member(variant, "sound"), kFile, visit); });
        break;
    case StoredPathDocument::ParticleEffect:
        ForEach(Member(document, "emitters"), [&](json& emitter) {
            Leaf(At(emitter, {"render", "texture"}), kFile, visit);
            Leaf(At(emitter, {"render", "mesh"}), kFile, visit);
            Leaf(At(emitter, {"render", "material"}), kFile, visit);
        });
        break;
    case StoredPathDocument::AnimGraph: AnimGraphPaths(document, visit); break;
    case StoredPathDocument::Material: MaterialPaths(document, visit); break;
    case StoredPathDocument::MaterialInstance:
        Leaf(Member(document, "parent"), kFile, visit);
        ForEach(Member(document, "overrides"), [&](json& value) { TextureValue(value, visit); });
        break;
    case StoredPathDocument::Terrain:
        Leaf(Member(document, "material"), kFile, visit);
        ForEach(Member(document, "layers"), [&](json& layer) {
            Leaf(Member(layer, "albedo"), kColor, visit);
            Leaf(Member(layer, "normal"), kNormal, visit);
            Leaf(Member(layer, "orm"), kLinear, visit);
        });
        ForEach(Member(document, "foliage"), [&](json& foliage) {
            Leaf(Member(foliage, "texture"), kColor, visit);
            Leaf(Member(foliage, "mesh"), kFile, visit);
            Leaf(Member(foliage, "material"), kFile, visit);
        });
        break;
    }
}

std::span<const std::pair<std::string_view, std::string_view>> AssetPathPins()
{
    return kAssetPins;
}

bool IsAssetPathPin(std::string_view nodeType, std::string_view pin)
{
    return std::ranges::any_of(AssetPathPins(), [&](const auto& entry) { return entry.first == nodeType && entry.second == pin; });
}

} // namespace Engine
