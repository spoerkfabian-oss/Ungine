// Scene, entity and prefab commands. They change the host's scene directly and report each edit to
// it: the editor makes an undo step of it, FileHost saves the file.
#include "CommandImpl.h"

#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Game/PlayerControl.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Sprites/TileMap.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace Engine::Automation {
namespace {

namespace fs = std::filesystem;

std::string Lower(std::string text)
{
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool Contains(const std::string& text, const std::string& part) { return Lower(text).find(Lower(part)) != std::string::npos; }

std::optional<std::uint64_t> ParseId(const std::string& text)
{
    std::uint64_t id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    return error == std::errc() && end == text.data() + text.size() && !text.empty() ? std::optional(id) : std::nullopt;
}

// Floats as people write them: 0.3, not 0.30000001192092896.
void Tidy(Json& value)
{
    if (value.is_number_float())
        value = std::strtod(std::format("{:.6g}", value.get<double>()).c_str(), nullptr);
    else if (value.is_structured())
        for (Json& item : value)
            Tidy(item);
}

const std::string& NameOf(const Scene& scene, Entity e) { return scene.GetRegistry().Get<Name>(e).value; }

// Entity references inside components: the joint's bodies, the patrol route and script variables of the type entity.
template <class Visit>
void VisitReferences(Json& components, Visit&& visit)
{
    if (const auto joint = components.find("joint"); joint != components.end() && joint->is_object())
        for (const char* key : {"connectedBody", "ownerBody"})
            if (const auto it = joint->find(key); it != joint->end())
                visit(*it);
    if (const auto ai = components.find("aiController"); ai != components.end() && ai->is_object())
        if (const auto it = ai->find("patrolRoute"); it != ai->end())
            visit(*it);
    const auto script = components.find("script");
    if (script == components.end() || !script->is_object())
        return;
    if (const auto variables = script->find("variables"); variables != script->end() && variables->is_object())
        for (Json& variable : *variables)
            if (variable.is_object() && variable.contains("uuid"))
                visit(variable["uuid"]);
}

// The shorter of the two ways to write a rotation: half a turn around y is 0 180 0, not 180 0 180.
glm::vec3 RotationDegrees(const glm::quat& rotation)
{
    const auto wrap = [](float degrees) {
        const float turned = degrees - 360.0f * std::floor((degrees + 180.0f) / 360.0f);
        return turned < -179.999f ? turned + 360.0f : turned;
    };
    const auto sum = [](const glm::vec3& v) { return std::abs(v.x) + std::abs(v.y) + std::abs(v.z); };
    const glm::vec3 e = glm::degrees(glm::eulerAngles(rotation));
    const glm::vec3 one(wrap(e.x), wrap(e.y), wrap(e.z)), other(wrap(e.x + 180.0f), wrap(180.0f - e.y), wrap(e.z + 180.0f));
    return (sum(other) < sum(one) - 0.01f ? other : one) + glm::vec3(0.0f); // (no -0)
}

// Ids are texts outside: JavaScript clients cannot hold 64-bit numbers.
Json ComponentsOf(Host& host, Entity entity)
{
    Json j = Json::parse(EntityFileText(host.GetScene(), host.Assets(), entity, host.GetProject().Root()));
    j.erase("uuid");
    VisitReferences(j, [](Json& id) { id = id.is_number_unsigned() && id.get<std::uint64_t>() != 0 ? std::to_string(id.get<std::uint64_t>()) : ""; });
    const glm::vec3 degrees = RotationDegrees(host.GetScene().GetTransform(entity).rotation);
    j["transform"].erase("rotation");
    j["transform"]["rotationDegrees"] = {degrees.x, degrees.y, degrees.z};
    Tidy(j);
    return j;
}

Json VectorJson(const glm::vec3& v)
{
    Json j{v.x, v.y, v.z};
    Tidy(j);
    return j;
}

glm::vec3 ToVector(const Json& j, const char* name)
{
    if (!j.is_array() || j.size() != 3 || !std::ranges::all_of(j, [](const Json& n) { return n.is_number(); }))
        throw Failure(std::format("'{}' must be a list of 3 numbers", name));
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

Json Quaternion(const Json& degrees)
{
    const glm::quat q = glm::normalize(glm::quat(glm::radians(ToVector(degrees, "rotationDegrees"))));
    return {q.x, q.y, q.z, q.w};
}

// The patch as scene files store it: rotationDegrees and entity names are for people.
Json FilePatch(Host& host, Json patch)
{
    if (!patch.is_object())
        throw Failure("'components' must be an object");
    if (const auto transform = patch.find("transform"); transform != patch.end() && transform->is_object())
        if (const auto degrees = transform->find("rotationDegrees"); degrees != transform->end()) {
            (*transform)["rotation"] = Quaternion(*degrees);
            transform->erase("rotationDegrees");
        }
    VisitReferences(patch, [&](Json& id) {
        if (id.is_null() || (id.is_string() && id.get_ref<const std::string&>().empty()))
            id = 0;
        else if (!(id.is_number_unsigned() && id.get<std::uint64_t>() == 0))
            id = host.GetScene().GetRegistry().Get<Uuid>(FindEntity(host.GetScene(), id)).value;
    });
    return patch;
}

std::vector<std::string> PatchEntity(Host& host, Entity entity, const Json& components)
{
    return PatchEntityFile(host.GetScene(), host.Assets(), entity, FilePatch(host, components).dump(), host.GetProject().Root(), host.Models());
}

// position / rotationDegrees / scale of an argument list, as a component patch.
Json TransformArguments(const Json& args)
{
    Json transform = Json::object();
    for (const char* key : {"position", "rotationDegrees", "scale"})
        if (const auto it = args.find(key); it != args.end())
            transform[key] = *it;
    return transform;
}

struct Preset {
    const char* name;
    Json        components;
    Json        children = Json::array();
};

Json Shape(const char* shape, const char* collider, Json size)
{
    size["shape"] = collider;
    return {{"mesh", {{"model", {{"primitive", {{"shape", shape}, {"size", 1.0}}}}}}}, {"rigidBody", {{"type", "static"}}}, {"collider", std::move(size)}};
}

Preset PresetOf(const std::string& kind)
{
    if (kind == "cube")
        return {"Cube", Shape("box", "box", {{"halfExtents", {0.5, 0.5, 0.5}}})};
    if (kind == "sphere")
        return {"Sphere", Shape("sphere", "sphere", {{"radius", 0.5}})};
    if (kind == "capsule")
        return {"Capsule", Shape("capsule", "capsule", {{"radius", 0.5}, {"halfHeight", 0.5}})};
    if (kind == "plane") // solid below its surface
        return {"Plane", Shape("plane", "box", {{"halfExtents", {0.5, 0.05, 0.5}}, {"center", {0.0, -0.05, 0.0}}})};
    if (kind == "point_light")
        return {"Point Light", {{"light", {{"type", "point"}, {"intensity", 20.0}, {"range", 10.0}}}}};
    if (kind == "spot_light") // pointing down
        return {"Spot Light", {{"light", {{"type", "spot"}, {"intensity", 40.0}, {"range", 15.0}}}, {"transform", {{"rotationDegrees", {-90, 0, 0}}}}}};
    if (kind == "sprite")
        return {"Sprite", {{"sprite", Json::object()}}};
    if (kind == "tile_map")
        return {"Tile Map", {{"tileMap", {{"order", -1}}}}};
    if (kind == "camera")
        return {"Camera", {{"cameraComponent", {{"primary", true}}}}};
    if (kind == "player" || kind == "guard") {
        const bool guard = kind == "guard";
        const auto part = [](const char* name, Json primitive, Json position, Json scale) {
            return Json{{"name", name},
                        {"position", std::move(position)},
                        {"scale", std::move(scale)},
                        {"components", {{"mesh", {{"model", {{"primitive", std::move(primitive)}}}}}}}};
        };
        const CharacterController c; // a capsule as wide and high as the figure, a visor shows where it faces
        const double radius = c.radius, height = c.height;
        Json components = Json::object();
        components["character"] = {{"rotation", "movement"}};
        if (guard) {
            components["navAgent"] = components["aiController"] = Json::object();
            components["health"]   = {{"removeAfter", 4.0}, {"fallOver", true}};
        } else {
            components["player"] = {{"cameraDistance", 4.0}, {"attackDamage", kFigureAttack}};
            components["health"] = {{"respawnAfter", 3.0}};
        }
        const Json body = guard ? Json{0.75, 0.3, 0.26, 1.0} : Json{0.85, 0.87, 0.9, 1.0}, visor = guard ? Json{0.95, 0.75, 0.1, 1.0} : Json{0.05, 0.35, 0.9, 1.0};
        return {guard ? "Guard" : "Player", std::move(components),
                {part("Body", {{"shape", "capsule"}, {"size", 2.0 * radius}, {"baseColor", body}}, {0.0, 0.5 * height, 0.0},
                      {1.0, height / (4.0 * radius), 1.0}),
                 part("Visor", {{"shape", "box"}, {"size", 1.0}, {"baseColor", visor}, {"roughness", 0.25}},
                      {0.0, 0.82 * height, -0.8 * radius}, {0.36, 0.13, 0.2})}};
    }
    return {"Entity", Json::object()};
}

void Append(std::vector<std::string>& notes, std::vector<std::string> more) { std::ranges::move(more, std::back_inserter(notes)); }

// One entity of entity_create with its children.
Entity CreateOne(Host& host, const Json& spec, Entity parent, std::vector<std::string>& notes)
{
    Scene&       scene  = host.GetScene();
    const Preset preset = PresetOf(spec.value("kind", std::string("empty")));
    const Entity entity = scene.CreateEntity(spec.value("name", std::string(preset.name)), parent);
    try {
        Json components = preset.components;
        if (const auto own = spec.find("components"); own != spec.end()) {
            ApplyPatch(components, *own); // (null: this component of the preset is not wanted)
            if (const auto t = own->find("transform"); t != own->end() && t->is_object() && t->contains("rotation"))
                components["transform"].erase("rotationDegrees");
        }
        if (const Json transform = TransformArguments(spec); !transform.empty())
            ApplyPatch(components["transform"], transform);
        if (!components.empty())
            Append(notes, PatchEntity(host, entity, components));
        for (const Json* children : {&preset.children, spec.contains("children") ? &spec["children"] : nullptr})
            if (children)
                for (const Json& child : *children)
                    CreateOne(host, child, entity, notes);
    } catch (...) {
        scene.DestroyEntity(entity);
        throw;
    }
    return entity;
}

void CheckChildren(Json& spec)
{
    const auto children = spec.find("children");
    if (children == spec.end())
        return;
    for (Json& child : *children) {
        CheckArguments(*FindCommand("entity_create"), child);
        for (const char* key : {"parent", "model", "scene", "project"})
            if (child.contains(key))
                throw Failure(std::format("children cannot have '{}'", key));
        CheckChildren(child);
    }
}

Json WithNotes(Json result, const std::vector<std::string>& notes)
{
    if (!notes.empty())
        result["notes"] = notes;
    return result;
}

Json Describe(Host& host, Entity entity)
{
    const Registry& r = host.GetScene().GetRegistry();
    Json            j{{"id", EntityId(host.GetScene(), entity)}, {"components", ComponentsOf(host, entity)}};
    j["name"] = NameOf(host.GetScene(), entity);
    j["components"].erase("name");
    const Hierarchy& h = r.Get<Hierarchy>(entity);
    if (h.parent != NullEntity)
        j["parent"] = {{"id", EntityId(host.GetScene(), h.parent)}, {"name", NameOf(host.GetScene(), h.parent)}};
    constexpr std::size_t kMaxChildren = 100;
    for (std::size_t i = 0; i < std::min(h.children.size(), kMaxChildren); ++i)
        j["children"].push_back({{"id", EntityId(host.GetScene(), h.children[i])}, {"name", NameOf(host.GetScene(), h.children[i])}});
    if (h.children.size() > kMaxChildren)
        j["childCount"] = h.children.size();
    if (const Entity root = PrefabInstanceRoot(host.GetScene(), entity); root != NullEntity) {
        const std::string file = r.Get<PrefabInstance>(root).prefab;
        j["prefab"]            = {{"file", host.GetProject().Relative(PathFromUtf8(file))}, {"instance", EntityId(host.GetScene(), root)}};
        if (const auto keys = PrefabOverriddenKeys(host.GetScene(), host.Assets(), entity); !keys.empty())
            j["prefab"]["changed"] = keys;
    }
    return j;
}

// After a change: only the components it was about (entity_get shows all).
Json DescribeChange(Host& host, Entity entity, const Json& args)
{
    Json       j       = Describe(host, entity);
    const auto changed = args.find("components");
    const bool moved   = !TransformArguments(args).empty();
    for (auto it = j["components"].begin(); it != j["components"].end();) {
        const bool wanted = (changed != args.end() && changed->contains(it.key())) || (moved && it.key() == "transform");
        it                = wanted ? std::next(it) : j["components"].erase(it);
    }
    if (j["components"].empty())
        j.erase("components");
    return j;
}

} // namespace

std::string EntityId(const Scene& scene, Entity entity) { return std::to_string(scene.GetRegistry().Get<Uuid>(entity).value); }

Entity FindEntity(Scene& scene, const Json& reference)
{
    const std::string text = reference.is_string() ? reference.get<std::string>() : reference.dump();
    if (const auto id = ParseId(text))
        if (const Entity e = scene.FindByUuid(*id); e != NullEntity)
            return e;
    // By name, a path matches from the end: "Room/Table" is any Table below a Room.
    std::vector<std::string> path;
    for (std::size_t begin = 0; begin <= text.size();) {
        const std::size_t end = std::min(text.find('/', begin), text.size());
        if (end > begin)
            path.push_back(text.substr(begin, end - begin));
        begin = end + 1;
    }
    const Registry&     r = scene.GetRegistry();
    std::vector<Entity> found;
    scene.GetRegistry().ViewOf<Name>().Each([&](Entity e, Name& name) {
        bool match = name.value == text; // (a name may contain a '/')
        if (!match && !path.empty()) {
            Entity at = e;
            match     = true;
            for (std::size_t i = path.size(); match && i-- > 0; at = at != NullEntity ? r.Get<Hierarchy>(at).parent : NullEntity)
                match = at != NullEntity && r.Get<Name>(at).value == path[i];
        }
        if (match)
            found.push_back(e);
    });
    if (found.empty())
        throw Failure("there is no entity '" + text + "'");
    if (found.size() > 1) {
        std::string ids;
        for (std::size_t i = 0; i < std::min<std::size_t>(found.size(), 8); ++i)
            ids += (i ? ", " : "") + EntityId(scene, found[i]);
        throw Failure(std::format("{} entities are called '{}'; use an id: {}{}", found.size(), text, ids, found.size() > 8 ? ", ..." : ""));
    }
    return found.front();
}

Json EntitySummary(Host& host, Entity entity)
{
    const Registry& r = host.GetScene().GetRegistry();
    Json            j{{"id", EntityId(host.GetScene(), entity)},
                      {"name", NameOf(host.GetScene(), entity)},
                      {"position", VectorJson(host.GetScene().GetTransform(entity).position)}};
    const Hierarchy& h = r.Get<Hierarchy>(entity);
    if (h.parent != NullEntity)
        j["parent"] = EntityId(host.GetScene(), h.parent);
    if (!h.children.empty())
        j["children"] = h.children.size();
    const Json all = Json::parse(EntityFileText(host.GetScene(), host.Assets(), entity, host.GetProject().Root()));
    for (auto it = all.begin(); it != all.end(); ++it)
        if (it.key() != "uuid" && it.key() != "name" && it.key() != "transform")
            j["components"].push_back(it.key());
    if (r.Has<PrefabInstance>(entity))
        j["prefab"] = host.GetProject().Relative(PathFromUtf8(r.Get<PrefabInstance>(entity).prefab));
    return j;
}

Reply SceneInfo(Host& host, const Json&)
{
    Scene&              scene = host.GetScene();
    std::vector<Entity> roots;
    std::size_t         count = 0;
    scene.GetRegistry().ViewOf<Hierarchy>().Each([&](Entity e, Hierarchy& h) {
        ++count;
        if (h.parent == NullEntity)
            roots.push_back(e);
    });
    constexpr std::size_t kMaxRoots = 100;
    Json                  j{{"file", host.ScenePath().empty() ? std::string() : host.GetProject().Relative(host.ScenePath())},
                            {"entities", count},
                            {"topLevel", Json::array()},
                            {"settings", host.SceneSettings(nullptr)}};
    for (std::size_t i = 0; i < std::min(roots.size(), kMaxRoots); ++i)
        j["topLevel"].push_back(EntitySummary(host, roots[i]));
    if (roots.size() > kMaxRoots)
        j["note"] = std::format("only {} of {} top-level entities (entity_list shows the others)", kMaxRoots, roots.size());
    Tidy(j["settings"]);
    return {j};
}

Reply SceneOpen(Host& host, const Json& args)
{
    const fs::path  file = ProjectPath(host.GetProject(), args.at("file").get<std::string>());
    std::error_code ec;
    if (!fs::is_regular_file(file, ec))
        throw Failure("there is no scene '" + host.GetProject().Relative(file) + "' (asset_list with kind scene shows them)");
    host.OpenScene(file, args.value("discard", false));
    return SceneInfo(host, args);
}

namespace {

// Scene files are recognized by their name.
fs::path SceneFile(Host& host, const std::string& path)
{
    fs::path          file = ProjectPath(host.GetProject(), path);
    const std::string name = Lower(PathToUtf8(file.filename()));
    if (!name.ends_with(".json"))
        file += ".scene.json";
    else if (AssetKind(file) != "scene")
        throw Failure("scene files end with .scene.json");
    return file;
}

} // namespace

Reply SceneNew(Host& host, const Json& args)
{
    const std::string path = args.value("file", std::string());
    const fs::path    file = path.empty() ? fs::path() : SceneFile(host, path);
    std::error_code   ec;
    if (!file.empty() && fs::exists(file, ec))
        throw Failure("'" + host.GetProject().Relative(file) + "' exists already");
    host.NewScene(file, args.value("discard", false));
    return {{{"scene", file.empty() ? std::string("untitled (scene_save with `file` saves it)") : host.GetProject().Relative(file)}}};
}

Reply SceneSave(Host& host, const Json& args)
{
    const std::string path = args.value("file", std::string());
    const fs::path    file = path.empty() ? fs::path() : SceneFile(host, path);
    std::error_code   ec;
    if (!file.empty() && fs::exists(file, ec) && !args.value("overwrite", false) && file != host.ScenePath().lexically_normal())
        throw Failure("'" + host.GetProject().Relative(file) + "' exists already (overwrite replaces it)");
    host.SaveScene(file);
    return {{{"saved", host.GetProject().Relative(host.ScenePath())}}};
}

Reply SceneSet(Host& host, const Json& args)
{
    Json patch = Json::object();
    for (const char* key : {"renderer", "physics"})
        if (args.contains(key))
            patch[key] = args[key];
    if (patch.empty())
        throw Failure("scene_set needs 'renderer' or 'physics'");
    Json settings = host.SceneSettings(patch);
    Tidy(settings);
    for (auto it = settings.begin(); it != settings.end();) // only the sections that were asked for
        it = patch.contains(it.key()) ? std::next(it) : settings.erase(it);
    return {settings};
}

Reply ComponentList(Host&, const Json& args)
{
    static const Json all = [] {
        Json j = Json::parse(ComponentReferenceText());
        Tidy(j);
        j["components"]["transform"].erase("rotation");
        j["components"]["transform"]["rotationDegrees"] = {0, 0, 0};
        j["components"]["mesh"]["model"]                = {{"primitive", j["components"]["mesh"]["model"]["primitive"]}, {"file", "or a glTF file instead of primitive"}};
        j["components"]["script"]["variables"]          = {{"Speed", {{"type", "float"}, {"value", 1.0}}}};
        return j;
    }();
    const std::string only = args.value("component", std::string());
    if (only.empty())
        return {all};
    if (!all["components"].contains(only)) {
        std::string names;
        for (auto it = all["components"].begin(); it != all["components"].end(); ++it)
            names += (names.empty() ? "" : ", ") + it.key();
        throw Failure("there is no component '" + only + "' (there are: " + names + ")");
    }
    Json j{{"components", {{only, all["components"][only]}}}, {"choices", Json::object()}};
    for (auto it = all["choices"].begin(); it != all["choices"].end(); ++it)
        if (it.key().starts_with(only + "."))
            j["choices"][it.key()] = *it;
    return {j};
}

Reply EntityList(Host& host, const Json& args)
{
    Scene&            scene     = host.GetScene();
    const std::string name      = args.value("name", std::string());
    const std::string component = args.value("component", std::string());
    const std::size_t limit = args.value("limit", std::size_t{100}), offset = args.value("offset", std::size_t{0});
    std::vector<Entity> found;
    if (args.contains("parent")) {
        found = scene.GetRegistry().Get<Hierarchy>(FindEntity(scene, args["parent"])).children;
    } else { // parents before their children
        std::vector<Entity> stack;
        scene.GetRegistry().ViewOf<Hierarchy>().Each([&](Entity e, Hierarchy& h) {
            if (h.parent == NullEntity)
                stack.push_back(e);
        });
        std::ranges::reverse(stack);
        while (!stack.empty()) {
            const Entity e = stack.back();
            stack.pop_back();
            found.push_back(e);
            const auto& children = scene.GetRegistry().Get<Hierarchy>(e).children;
            stack.insert(stack.end(), children.rbegin(), children.rend());
        }
    }
    Json        list  = Json::array();
    std::size_t total = 0;
    for (const Entity e : found) {
        if (!name.empty() && !Contains(NameOf(scene, e), name))
            continue;
        std::optional<Json> summary;
        if (!component.empty()) {
            summary = EntitySummary(host, e);
            const Json components = summary->value("components", Json::array());
            if (std::ranges::find(components, Json(component)) == components.end())
                continue;
        }
        if (total++ < offset || list.size() >= limit)
            continue;
        list.push_back(summary ? std::move(*summary) : EntitySummary(host, e));
    }
    return {{{"entities", std::move(list)}, {"total", total}}};
}

Reply EntityGet(Host& host, const Json& args) { return {Describe(host, FindEntity(host.GetScene(), args.at("entity")))}; }

Reply EntityCreate(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity parent = args.contains("parent") ? FindEntity(scene, args["parent"]) : NullEntity;
    if (parent != NullEntity)
        host.RequireEditable(parent);
    if (args.contains("model")) {
        if (args.contains("kind") || args.contains("children"))
            throw Failure("a model has its own entities: leave out 'kind' and 'children'");
        const fs::path  file = ProjectPath(host.GetProject(), args["model"].get<std::string>());
        std::error_code ec;
        if (!fs::is_regular_file(file, ec))
            throw Failure("there is no model file '" + args["model"].get<std::string>() + "'");
        return host.PlaceModel(file, parent, [&host, args](Entity root) {
            std::vector<std::string> notes;
            try {
                Json components = args.value("components", Json::object());
                if (const Json transform = TransformArguments(args); !transform.empty())
                    ApplyPatch(components["transform"], transform);
                if (args.contains("name"))
                    components["name"] = args["name"];
                if (!components.empty())
                    notes = PatchEntity(host, root, components);
            } catch (...) {
                host.GetScene().DestroyEntity(root);
                throw;
            }
            const Entity roots[] = {root};
            host.Created("Place " + NameOf(host.GetScene(), root), roots);
            return WithNotes(DescribeChange(host, root, args), notes);
        });
    }
    Json spec = args;
    CheckChildren(spec);
    std::vector<std::string> notes;
    const Entity             entity  = CreateOne(host, spec, parent, notes);
    const Entity             roots[] = {entity};
    host.Created("Create " + NameOf(scene, entity), roots);
    return {WithNotes(DescribeChange(host, entity, args), notes)};
}

Reply EntitySet(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity entity = FindEntity(scene, args.at("entity"));
    host.RequireEditable(entity);
    const std::string              before = SnapshotEntityState(scene, entity);
    const std::vector<std::string> notes  = PatchEntity(host, entity, args.at("components"));
    host.Changed("Edit " + NameOf(scene, entity), scene.GetRegistry().Get<Uuid>(entity).value, before);
    return {WithNotes(DescribeChange(host, entity, args), notes)};
}

Reply TileMapEdit(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity entity = FindEntity(scene, args.at("entity"));
    host.RequireEditable(entity);
    TileMap* map = scene.GetRegistry().TryGet<TileMap>(entity);
    if (!map)
        throw Failure("'" + NameOf(scene, entity) + "' has no tileMap component (entity_create with kind tile_map makes one)");
    TileMap    edited = *map;
    const int  tiles  = std::clamp(map->columns, 1, kMaxSpriteCells) * std::clamp(map->rows, 1, kMaxSpriteCells);
    const auto whole  = [](const Json& value, const char* what, std::int64_t min, std::int64_t max) {
        if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max)) ||
            value.get<std::int64_t>() < min || value.get<std::int64_t>() > max)
            throw Failure(std::format("{} must be a whole number from {} to {}, not {}", what, min, max, value.dump()));
        return static_cast<int>(value.get<std::int64_t>());
    };
    const auto tile = [&](const Json& value, int min) {
        return static_cast<std::uint16_t>(whole(value, "a tile (image of tileMap.columns x rows)", min, std::min<std::int64_t>(tiles, kMaxTileNumber)));
    };
    std::int64_t cells = 0; // of all rectangles
    if (args.value("clear", false))
        edited.tiles.Clear();
    for (const Json& rect : args.value("rects", Json::array())) {
        for (const auto& [key, value] : rect.items())
            if (key != "x" && key != "y" && key != "width" && key != "height" && key != "tile")
                throw Failure("a rectangle has x, y, width, height and tile, not '" + key + "'");
        for (const char* key : {"x", "y", "tile"})
            if (!rect.contains(key))
                throw Failure(std::string("a rectangle needs '") + key + "'");
        const glm::ivec2 from(whole(rect["x"], "x", -kMaxTileCell - 1, kMaxTileCell), whole(rect["y"], "y", -kMaxTileCell - 1, kMaxTileCell));
        const int        width = rect.contains("width") ? whole(rect["width"], "width", 1, 65536) : 1, height = rect.contains("height") ? whole(rect["height"], "height", 1, 65536) : 1;
        cells += static_cast<std::int64_t>(width) * height;
        if (cells > kMaxFilledCells)
            throw Failure(std::format("the rectangles of one command have at most {} cells together", kMaxFilledCells));
        (void)FillTiles(edited.tiles, {from, from + glm::ivec2(width - 1, height - 1)}, TileStamp{.width = 1, .tiles = {tile(rect["tile"], 0)}});
    }
    const Json rows = args.value("rows", Json::array());
    const int  left = args.value("x", 0), bottom = args.value("y", 0);
    for (std::size_t row = 0; row < rows.size(); ++row)
        for (std::size_t column = 0; column < rows[row].size(); ++column)
            (void)edited.tiles.Set({left + static_cast<int>(column), bottom + static_cast<int>(rows.size() - 1 - row)}, tile(rows[row][column], 0));
    if (const auto solid = args.find("solid"); solid != args.end()) {
        edited.solid.clear();
        for (const Json& number : *solid)
            edited.solid.push_back(tile(number, 1));
    }
    SanitizeTileMap(edited);

    const std::string before = SnapshotEntityState(scene, entity);
    *map                     = std::move(edited);
    host.Changed("Paint " + NameOf(scene, entity), scene.GetRegistry().Get<Uuid>(entity).value, before);
    Json result{{"entity", NameOf(scene, entity)}, {"painted", map->tiles.Count()}, {"solid", map->solid}};
    if (const auto bounds = map->tiles.Bounds())
        result["cells"] = {{"x", bounds->min.x}, {"y", bounds->min.y}, {"width", bounds->Size().x}, {"height", bounds->Size().y}};
    return {std::move(result)};
}

Reply EntityDelete(Host& host, const Json& args)
{
    Scene&              scene = host.GetScene();
    std::vector<Entity> all;
    for (const Json& reference : args.at("entities")) {
        const Entity e = FindEntity(scene, reference);
        host.RequireEditable(e);
        if (std::ranges::find(all, e) == all.end())
            all.push_back(e);
    }
    std::vector<Entity> roots; // without those below another one
    Json                names = Json::array();
    for (const Entity e : all)
        if (std::ranges::none_of(all, [&](Entity other) { return other != e && scene.IsAncestor(other, e); })) {
            roots.push_back(e);
            names.push_back(NameOf(scene, e));
        }
    if (!roots.empty())
        host.Destroy(roots);
    return {{{"deleted", std::move(names)}}};
}

Reply EntityDuplicate(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity source = FindEntity(scene, args.at("entity"));
    host.RequireEditable(source);
    const Entity              roots[] = {source};
    const std::vector<Entity> copies  = RestoreEntities(scene, SnapshotEntities(scene, roots), RestoreMode::Duplicate);
    if (copies.empty())
        throw Failure("the entity could not be copied");
    if (args.contains("name"))
        scene.GetRegistry().Get<Name>(copies.front()).value = args["name"].get<std::string>();
    if (args.contains("position"))
        scene.EditTransform(copies.front()).position = ToVector(args["position"], "position");
    host.Created("Duplicate " + NameOf(scene, source), copies);
    return {DescribeChange(host, copies.front(), args)};
}

Reply EntityParent(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity entity = FindEntity(scene, args.at("entity"));
    const Entity parent = args.contains("parent") ? FindEntity(scene, args["parent"]) : NullEntity;
    host.RequireEditable(entity);
    if (parent != NullEntity)
        host.RequireEditable(parent);
    if (parent == entity || (parent != NullEntity && scene.IsAncestor(entity, parent)))
        throw Failure("an entity cannot go below itself");
    scene.UpdateTransforms(); // it keeps its place in the world
    if (scene.GetRegistry().Get<Hierarchy>(entity).parent != parent)
        host.Reparent(entity, parent);
    return {DescribeChange(host, entity, Json{{"position", nullptr}})}; // its new local transform
}

Reply PrefabCreate(Host& host, const Json& args)
{
    const Entity entity = FindEntity(host.GetScene(), args.at("entity"));
    host.RequireEditable(entity);
    fs::path file = ProjectPath(host.GetProject(), args.at("file").get<std::string>());
    if (file.extension() != kPrefabExtension)
        file += kPrefabExtension;
    std::error_code ec;
    if (fs::exists(file, ec) && !args.value("overwrite", false))
        throw Failure("'" + host.GetProject().Relative(file) + "' exists already (overwrite replaces it)");
    fs::create_directories(file.parent_path(), ec);
    const std::string id = EntityId(host.GetScene(), entity);
    host.CreatePrefab(entity, file);
    return {{{"prefab", host.GetProject().Relative(file)}, {"instance", id}}};
}

Reply PrefabPlace(Host& host, const Json& args)
{
    Scene&          scene  = host.GetScene();
    const Entity    parent = args.contains("parent") ? FindEntity(scene, args["parent"]) : NullEntity;
    const fs::path  file   = ProjectPath(host.GetProject(), args.at("file").get<std::string>());
    std::error_code ec;
    if (!fs::is_regular_file(file, ec))
        throw Failure("there is no prefab '" + host.GetProject().Relative(file) + "'");
    if (parent != NullEntity)
        host.RequireEditable(parent);
    Transform t;
    if (args.contains("position"))
        t.position = ToVector(args["position"], "position");
    if (args.contains("scale"))
        t.scale = ToVector(args["scale"], "scale");
    if (args.contains("rotationDegrees"))
        t.rotation = glm::normalize(glm::quat(glm::radians(ToVector(args["rotationDegrees"], "rotationDegrees"))));
    const Entity root = InstantiatePrefab(scene, host.Assets(), file, parent, t, host.Models());
    if (args.contains("name"))
        scene.GetRegistry().Get<Name>(root).value = args["name"].get<std::string>();
    const Entity roots[] = {root};
    host.Created("Place " + PathToUtf8(file.stem()), roots);
    return {DescribeChange(host, root, args)};
}

Reply PrefabEdit(Host& host, const Json& args)
{
    Scene&       scene  = host.GetScene();
    const Entity entity = FindEntity(scene, args.at("entity"));
    host.RequireEditable(entity);
    if (PrefabInstanceRoot(scene, entity) == NullEntity)
        throw Failure("'" + NameOf(scene, entity) + "' is not part of a prefab instance");
    const std::string  id     = EntityId(scene, entity);
    const std::string  action = args.at("action").get<std::string>();
    const std::size_t  level  = args.value("level", std::size_t{0});
    if (action == "apply" && level >= PrefabLevels(scene, entity).size())
        throw Failure("the entity comes from fewer nested prefabs than that level");
    host.EditPrefab(action == "apply" ? PrefabAction::Apply : action == "revert" ? PrefabAction::Revert : PrefabAction::Unlink, entity,
                    args.value("component", std::string()), level);
    const auto   uuid  = ParseId(id);
    const Entity again = uuid ? scene.FindByUuid(*uuid) : NullEntity; // rebuilt with the same id
    return {again != NullEntity ? DescribeChange(host, again, args) : Json{{"done", action}}};
}

} // namespace Engine::Automation
