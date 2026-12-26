// Project, asset and packaging commands.
#include "CommandImpl.h"

#include "Engine/Ai/BehaviorTree.h"
#include "Engine/Animation/AnimGraph.h"
#include "Engine/Assets/AssetPaths.h"
#include "Engine/Assets/GltfLoader.h"
#include "Engine/Assets/Model.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Particles/ParticleEffect.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptGraph.h"
#include "Engine/Script/ScriptNodes.h"
#include "Engine/Script/ScriptRegistry.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <sstream>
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

constexpr std::array<std::pair<std::string_view, const char*>, 31> kKinds{{
    {".scene.json", "scene"},      {".uprefab", "prefab"},          {".ugraph", "blueprint"},      {".umat", "material"},
    {".uminst", "material_instance"}, {".umatfn", "material_function"}, {".uparticle", "particle_effect"}, {".uanim", "anim_graph"},
    {".ucue", "sound_cue"},        {".uphysmat", "physics_material"}, {".uenum", "enum"},          {".ustruct", "struct"},
    {".uinterface", "interface"},  {".uterrain", "terrain"},        {".glb", "model"},             {".gltf", "model"},
    {".png", "texture"},           {".jpg", "texture"},             {".jpeg", "texture"},          {".ktx2", "texture"},
    {".wav", "sound"},             {".ogg", "sound"},               {".mp3", "sound"},             {".flac", "sound"},
    {".ttf", "font"},              {".otf", "font"},                {".txt", "text"},              {".md", "text"},
    {".unav", "navigation"},       {".bin", "data"},                {".ubt", "behavior_tree"},
}};

struct Problems {
    Json list = Json::array();
    bool errors = false;
    void Add(bool error, std::string message, std::uint32_t node = 0)
    {
        Json j{{"severity", error ? "error" : "warning"}, {"message", std::move(message)}};
        if (node != 0)
            j["node"] = node;
        list.push_back(std::move(j));
        errors |= error;
    }
};

// Fields the reader dropped: unknown, misspelled or in the wrong place (defaults may be left out too).
void Dropped(const Json& given, const Json& kept, const std::string& path, Problems& problems)
{
    if (given.is_object() && kept.is_object()) {
        for (auto it = given.begin(); it != given.end(); ++it) {
            const std::string name = path.empty() ? it.key() : path + "." + it.key();
            if (const auto found = kept.find(it.key()); found != kept.end())
                Dropped(*it, *found, name, problems);
            else if (!it->is_null() && !(it->is_structured() && it->empty()) && !(it->is_string() && it->get_ref<const std::string&>().empty()) &&
                     *it != false && *it != 0)
                problems.Add(false, "'" + name + "' was not kept: unknown here, or the default anyway");
        }
    } else if (given.is_array() && kept.is_array()) {
        if (given.size() != kept.size())
            problems.Add(false, std::format("'{}' has {} entries, {} were kept", path, given.size(), kept.size()));
        else
            for (std::size_t i = 0; i < given.size(); ++i)
                Dropped(given[i], kept[i], std::format("{}[{}]", path, i), problems);
    }
}

// Files an asset names must exist.
void MissingFiles(const Project& project, const fs::path& file, Json document, Problems& problems)
{
    VisitDocumentPaths(StoredPathDocumentOf(file), document, [&](Json& value, const StoredPathInfo& info) {
        const Json* path = info.kind == StoredPathKind::Model ? (value.contains("file") ? &value["file"] : nullptr) : &value;
        if (!path || !path->is_string())
            return;
        fs::path target = PathFromUtf8(path->get<std::string>());
        if (target.is_relative())
            target = (info.base == StoredPathBase::Project ? project.Root() : file.parent_path()) / target;
        if (std::error_code ec; !fs::exists(target, ec))
            problems.Add(false, "there is no file '" + path->get<std::string>() + "'");
    });
}

// A file with this content that is gone again afterwards, for the loaders that only read files.
class TemporaryFile {
public:
    TemporaryFile(const fs::path& extension, const std::string& text)
        : m_Path(fs::temp_directory_path() / ("ungine_check_" + RandomToken().substr(0, 16) + PathToUtf8(extension)))
    {
        if (std::string error; !WritePrivateFile(m_Path, text, &error))
            throw Failure(error);
    }
    ~TemporaryFile()
    {
        std::error_code ec;
        fs::remove(m_Path, ec);
    }
    TemporaryFile(const TemporaryFile&)            = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;
    [[nodiscard]] const fs::path& Path() const { return m_Path; }

private:
    fs::path m_Path;
};

struct Checked {
    Problems    problems;
    std::string text; // as it is written; empty: broken
};

// Reads `text` as the asset `file` would be read.
Checked CheckText(Host& host, const fs::path& file, const std::string& kind, const std::string& text)
{
    Checked           out;
    const fs::path    folder = file.parent_path();
    std::string       error;
    const Json        given = Json::parse(text, nullptr, false);
    if (given.is_discarded() || !given.is_object()) {
        out.problems.Add(true, "this is not a JSON object");
        return out;
    }
    const auto parsed = [&](const auto& value, auto&& toText) {
        if (!value) {
            out.problems.Add(true, error.empty() ? "cannot be read" : error);
            return false;
        }
        out.text = toText(*value);
        return true;
    };
    try {
        if (kind == "blueprint") {
            host.LoadScriptTypes();
            ScriptGraph graph = ScriptGraphFromJson(text);
            if (const std::string problem = ResolveScriptParent(graph, file); !problem.empty())
                out.problems.Add(true, problem);
            for (const ScriptDiagnostic& d : ValidateScriptGraph(graph))
                out.problems.Add(d.error, d.message, d.node);
            out.text = ScriptGraphToJson(graph);
        } else if (kind == "material" || kind == "material_function") {
            const std::optional<MaterialGraph> graph = ParseMaterialGraph(text, folder, &error);
            if (parsed(graph, [&](const MaterialGraph& g) { return MaterialGraphToJson(g, folder); }))
                for (const MaterialProblem& p : GenerateMaterialCode(*graph).problems)
                    out.problems.Add(p.error, p.message, p.node);
        } else if (kind == "material_instance") {
            parsed(ParseMaterialInstance(text, folder, &error), [&](const MaterialInstanceFile& i) { return MaterialInstanceToJson(i, folder); });
        } else if (kind == "particle_effect") {
            parsed(ParseParticleEffect(text, folder, &error), [&](const ParticleEffect& e) { return ParticleEffectToJson(e, folder); });
        } else if (kind == "behavior_tree") {
            std::vector<std::string>          left;
            const std::optional<BehaviorTree> tree = ParseBehaviorTree(text, &error, &left);
            if (parsed(tree, [](const BehaviorTree& t) { return BehaviorTreeToJson(t); })) {
                for (std::string& message : left)
                    out.problems.Add(true, std::move(message));
                for (BehaviorProblem& problem : ValidateBehaviorTree(*tree))
                    out.problems.Add(false, std::move(problem.message), problem.node);
            }
        } else if (kind == "anim_graph") {
            const std::optional<AnimGraph> graph = ParseAnimGraph(text, folder, &error);
            if (parsed(graph, [&](const AnimGraph& g) { return AnimGraphToJson(g, folder); }))
                for (const std::string& problem : ValidateAnimGraph(*graph))
                    out.problems.Add(false, problem);
        } else {
            const TemporaryFile copy(file.extension(), text);
            if (kind == "sound_cue")
                parsed(LoadSoundCue(copy.Path(), &error), [&](const SoundCue&) { return given.dump(2) + '\n'; });
            else if (kind == "physics_material")
                parsed(LoadPhysicsMaterial(copy.Path(), &error), [&](const PhysicsMaterialData&) { return given.dump(2) + '\n'; });
            else if (kind == "enum")
                (void)ScriptRegistry::LoadEnumFile(copy.Path());
            else if (kind == "struct")
                (void)ScriptRegistry::LoadStructFile(copy.Path());
            else if (kind == "interface")
                (void)ScriptRegistry::LoadInterfaceFile(copy.Path());
            else
                throw Failure("files of the kind '" + kind + "' cannot be checked as text");
            if (!out.problems.errors)
                out.text = given.dump(2) + '\n';
        }
    } catch (const Failure&) {
        throw;
    } catch (const std::exception& e) {
        out.problems.Add(true, e.what());
        return out;
    }
    if (!out.text.empty()) {
        Json kept = Json::parse(out.text);
        Dropped(given, kept, {}, out.problems);
        MissingFiles(host.GetProject(), file, std::move(kept), out.problems);
    }
    return out;
}

fs::path ExistingFile(Host& host, const Json& args)
{
    const fs::path  file = ProjectPath(host.GetProject(), args.at("file").get<std::string>());
    std::error_code ec;
    if (!fs::is_regular_file(file, ec))
        throw Failure("there is no file '" + host.GetProject().Relative(file) + "' (asset_list shows them)");
    return file;
}

std::string ReadText(const fs::path& file)
{
    const std::optional<std::string> text = Vfs::ReadText(file);
    if (!text)
        throw Failure("'" + PathToUtf8(file) + "' cannot be read");
    return *text;
}

Json ModelFacts(const fs::path& file)
{
    const ModelData model = LoadGltf(file);
    Json            j{{"vertices", model.vertices.size()}, {"triangles", model.indices.size() / 3}, {"textures", model.textures.size()},
                      {"skins", model.skins.size()},       {"materials", Json::array()},            {"meshes", Json::array()},
                      {"animations", Json::array()},       {"nodes", Json::array()}};
    j["boundsMin"] = {model.boundsMin.x, model.boundsMin.y, model.boundsMin.z};
    j["boundsMax"] = {model.boundsMax.x, model.boundsMax.y, model.boundsMax.z};
    for (const MaterialData& m : model.materials)
        j["materials"].push_back(m.name);
    for (const Mesh& m : model.meshes)
        j["meshes"].push_back(m.name);
    for (const AnimationClip& a : model.animations)
        j["animations"].push_back({{"name", a.name}, {"seconds", a.duration}});
    constexpr std::size_t kMaxNodes = 200;
    for (std::size_t i = 0; i < std::min(model.nodes.size(), kMaxNodes); ++i)
        j["nodes"].push_back(model.nodes[i].name);
    if (model.nodes.size() > kMaxNodes)
        j["nodeCount"] = model.nodes.size();
    return j;
}

const char* ParamKindName(ParamKind kind)
{
    switch (kind) {
    case ParamKind::None: return "";
    case ParamKind::Text: return "text";
    case ParamKind::Variable: return "name of a variable of the graph";
    case ParamKind::Key: return "key name";
    case ParamKind::Count: return "number of pins";
    case ParamKind::Choice: return "one of the choices";
    case ParamKind::Function: return "name of a function of the graph";
    case ParamKind::ElementType: return "element type (bool, int, float, vec3, string, entity, enum:Name, struct:Name)";
    case ParamKind::TypeAndCount: return "<element type>:<number of pins>";
    case ParamKind::PinType: return "value type (float, vec3, map:string:int, ...)";
    case ParamKind::StructType: return "struct name";
    case ParamKind::EnumType: return "enum name";
    case ParamKind::EnumValue: return "<enum>.<value>";
    case ParamKind::StructField: return "<struct>.<field>";
    case ParamKind::Cases: return "comma separated values";
    case ParamKind::Macro: return "macro of the graph or <library>.<macro>";
    case ParamKind::LibraryFunction: return "<library>.<function>";
    case ParamKind::Interface: return "interface name";
    case ParamKind::InterfaceFunction: return "<interface>.<function>";
    case ParamKind::Dispatcher: return "event dispatcher of the graph";
    case ParamKind::Timeline: return "timeline of the graph";
    case ParamKind::InputAction: return "input action of the project";
    case ParamKind::InputAxis: return "input axis of the project";
    }
    return "";
}

Json BlueprintNode(const NodeDesc& desc)
{
    ScriptGraph graph;
    ScriptNode& node = *graph.FindNode(graph.AddNode(desc.type, {}));
    for (const auto& [name, value] : desc.defaults)
        node.defaults[name] = value;
    const Json written  = Json::parse(ScriptGraphToJson(graph)).at("nodes").at(0);
    const Json defaults = written.value("defaults", Json::object());
    Json       j{{"type", desc.type},
                          {"title", desc.title},
                          {"category", desc.category},
                          {"description", desc.tooltip},
                          {"kind", desc.kind == NodeKind::Event ? "event" : desc.kind == NodeKind::Impure ? "action" : "pure"},
                          {"inputs", Json::array()},
                          {"outputs", Json::array()}};
    for (const PinInfo& pin : NodePins(graph, node)) {
        Json p{{"name", pin.name}, {"type", ToString(pin.type)}};
        if (const auto value = defaults.find(pin.name); !pin.output && value != defaults.end())
            p["default"] = value->value("value", Json());
        j[pin.output ? "outputs" : "inputs"].push_back(std::move(p));
    }
    if (desc.paramKind != ParamKind::None) {
        j["param"] = {{"meaning", ParamKindName(desc.paramKind)}, {"default", desc.paramDefault}};
        if (!desc.paramLabel.empty())
            j["param"]["label"] = desc.paramLabel;
        if (!desc.paramChoices.empty())
            j["param"]["choices"] = desc.paramChoices;
        if (desc.resolvePins)
            j["param"]["note"] = "the pins depend on it";
    }
    if (desc.latent)
        j["latent"] = true;
    return j;
}

Json MaterialNodeJson(const MaterialNodeDesc& desc)
{
    const auto pins = [](const std::vector<MaterialPinDesc>& list) {
        Json out = Json::array();
        for (const MaterialPinDesc& pin : list) {
            Json p{{"name", pin.name}, {"default", {pin.fallback.x, pin.fallback.y, pin.fallback.z, pin.fallback.w}}};
            if (!pin.implicit.empty())
                p["unconnected"] = pin.implicit;
            out.push_back(std::move(p));
        }
        return out;
    };
    Json j{{"type", desc.type},          {"title", desc.title},          {"category", desc.category},
           {"description", desc.description}, {"inputs", pins(desc.inputs)}, {"outputs", Json::array()}};
    for (const MaterialPinDesc& pin : desc.outputs)
        j["outputs"].push_back(pin.name);
    switch (desc.param) {
    case MaterialNodeParam::None: break;
    case MaterialNodeParam::Parameter: j["param"] = "name of a parameter of the material"; break;
    case MaterialNodeParam::Mask: j["param"] = "components, e.g. rgb or xz"; break;
    case MaterialNodeParam::Texture: j["param"] = "texture file"; break;
    case MaterialNodeParam::Function: j["param"] = "material function file (.umatfn)"; break;
    case MaterialNodeParam::Name: j["param"] = "name of the function's pin"; break;
    }
    return j;
}

// Every word must occur.
bool Matches(const std::string& haystack, const std::string& words)
{
    const std::string  text = Lower(haystack);
    std::istringstream in(Lower(words));
    for (std::string word; in >> word;)
        if (text.find(word) == std::string::npos)
            return false;
    return true;
}

// A box of behavior trees, with the names ListNodes looks at.
struct BehaviorBoxType {
    std::string             type, title, category;
    const BehaviorNodeDesc* desc = nullptr;
};

Json BehaviorBoxJson(const BehaviorBoxType& box)
{
    const auto value    = [](const BehaviorSetting& s) { return std::visit([](const auto& v) { return Json(v); }, s); };
    Json       settings = Json::array();
    for (const BehaviorSettingDesc& s : box.desc->settings) {
        Json j{{"name", s.key}, {"default", value(s.fallback)}, {"description", s.tooltip.empty() ? s.label : s.label + ": " + s.tooltip}};
        if (s.kind == BehaviorSettingDesc::Kind::Number)
            j.update({{"min", s.min}, {"max", s.max}, {"unit", s.unit}});
        for (const auto& [stored, label] : s.choices)
            j["choices"][stored] = label;
        if (s.kind == BehaviorSettingDesc::Kind::ValueName)
            j["choices"] = "name of one of the tree's values";
        settings.push_back(std::move(j));
    }
    return {{"type", box.type}, {"title", box.title}, {"category", box.category}, {"description", box.desc->tooltip},
            {"children", MaxBehaviorChildren(box.desc->kind)}, {"settings", std::move(settings)}};
}

template <class Desc, class Describe, class Hidden>
Json ListNodes(const Desc& types, const std::string& find, std::size_t limit, Describe&& describe, Hidden&& hidden)
{
    Json        list = Json::array(), names = Json::object();
    std::size_t total = 0;
    for (const auto& type : types) {
        if (hidden(type))
            continue;
        const std::string category = type.category.empty() ? "Other" : type.category;
        if (find.empty()) {
            names[category].push_back(type.type);
        } else if (std::string about = type.type + ' ' + type.title + ' ' + category; Matches(about, find)) {
            ++total;
            list.insert(list.begin() + static_cast<std::ptrdiff_t>(std::min(total - 1, list.size())), describe(type));
        }
    }
    if (find.empty())
        return {{"nodes", std::move(names)}, {"note", "'find' shows the details, e.g. find: \"Debug.Print\""}};
    if (total == 0) // the descriptions only when no name fits
        for (const auto& type : types)
            if (!hidden(type) && Matches(Json(describe(type)["description"]).dump(), find)) {
                ++total;
                list.push_back(describe(type));
            }
    if (list.size() > limit)
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(limit), list.end());
    return {{"nodes", std::move(list)}, {"total", total}};
}

} // namespace

std::string AssetKind(const fs::path& file)
{
    const std::string name = Lower(PathToUtf8(file.filename()));
    for (const auto& [extension, kind] : kKinds)
        if (name.ends_with(extension))
            return kind;
    return name.ends_with(".json") && file.parent_path().filename() == "Scenes" ? "scene" : "other";
}

fs::path ProjectPath(const Project& project, const std::string& path, bool inside)
{
    if (path.empty())
        throw Failure("a path is empty");
    const fs::path  given = PathFromUtf8(path);
    const fs::path  file  = (given.is_absolute() ? given : project.Root() / given).lexically_normal();
    if (!inside)
        return file;
    std::error_code ec;
    const fs::path  root = fs::weakly_canonical(project.Root(), ec), real = fs::weakly_canonical(file, ec);
    const fs::path  relative = real.lexically_relative(root);
    if (ec || relative.empty() || *relative.begin() == "..")
        throw Failure("'" + path + "' is outside the project folder");
    return file;
}

Reply ProjectInfo(Host& host, const Json&)
{
    Project& project = host.GetProject();
    Json     scenes  = Json::array();
    for (const fs::path& file : Vfs::ListFiles(project.ContentDirectory(), true))
        if (AssetKind(file) == "scene")
            scenes.push_back(project.Relative(file));
    Json settings = Json::parse(ProjectSettingsText(project.settings));
    return {{{"name", project.settings.name}, {"file", PathToUtf8(project.File())}, {"scenes", std::move(scenes)}, {"settings", std::move(settings)}}};
}

Reply ProjectSet(Host& host, const Json& args)
{
    Project&    project = host.GetProject();
    const Json& patch   = args.at("settings");
    Json        wanted  = Json::parse(ProjectSettingsText(project.settings));
    ApplyPatch(wanted, patch);
    ProjectSettings next = project.settings;
    if (std::string error; !ApplyProjectSettingsText(next, wanted.dump(), &error))
        throw Failure(error);
    if (const auto name = patch.find("name"); name != patch.end()) {
        if (!name->is_string() || !IsValidProjectName(name->get<std::string>()))
            throw Failure("the name may have letters, digits, spaces, '-' and '_'");
        next.name = name->get<std::string>();
    }
    const Json result = Json::parse(ProjectSettingsText(next));
    RequireApplied(patch, result);
    if (patch.contains("startScene") && !next.startScene.empty())
        if (std::error_code ec; !fs::is_regular_file(ProjectPath(project, next.startScene), ec))
            throw Failure("there is no scene '" + next.startScene + "'");
    host.ProjectChanged(result.dump());
    Json answer = Json::object();
    for (auto it = patch.begin(); it != patch.end(); ++it)
        answer[it.key()] = result.value(it.key(), Json());
    return {{{"settings", std::move(answer)}}};
}

Reply AssetList(Host& host, const Json& args)
{
    const Project&    project = host.GetProject();
    const fs::path    folder  = args.contains("folder") ? ProjectPath(project, args["folder"].get<std::string>()) : project.ContentDirectory();
    const std::string kind = args.value("kind", std::string()), name = Lower(args.value("name", std::string()));
    const std::size_t limit = args.value("limit", std::size_t{200});
    std::error_code   ec;
    if (!fs::is_directory(folder, ec))
        throw Failure("there is no folder '" + project.Relative(folder) + "'");
    std::vector<std::pair<std::string, fs::path>> files;
    for (const fs::path& file : Vfs::ListFiles(folder, true)) {
        const std::string path = project.Relative(file);
        if (PathToUtf8(file.filename()).starts_with('.') || (!kind.empty() && AssetKind(file) != kind) ||
            (!name.empty() && Lower(path).find(name) == std::string::npos))
            continue;
        files.emplace_back(path, file);
    }
    std::ranges::sort(files);
    Json list = Json::array();
    for (const auto& [path, file] : files) {
        if (list.size() >= limit)
            break;
        const auto size = fs::file_size(file, ec);
        list.push_back({{"file", path}, {"kind", AssetKind(file)}, {"bytes", ec ? 0 : size}});
    }
    return {{{"assets", std::move(list)}, {"total", files.size()}}};
}

Reply AssetRead(Host& host, const Json& args)
{
    const fs::path    file = ExistingFile(host, args);
    const std::string kind = AssetKind(file);
    Json              j{{"file", host.GetProject().Relative(file)}, {"kind", kind}};
    if (kind == "model") {
        j["model"] = ModelFacts(file);
        return {j};
    }
    std::error_code ec;
    if (fs::file_size(file, ec) > 4u * 1024 * 1024)
        throw Failure("the file is larger than 4 MB");
    const std::string text = ReadText(file);
    if (Json content = Json::parse(text, nullptr, false); !content.is_discarded())
        j["content"] = std::move(content);
    else if (kind == "text")
        j["content"] = text;
    else
        throw Failure("a file of the kind '" + kind + "' has no text to show");
    return {j};
}

Reply AssetCheck(Host& host, const Json& args)
{
    const fs::path    file = ExistingFile(host, args);
    const std::string kind = AssetKind(file);
    Problems          problems;
    if (kind == "model") {
        try {
            (void)LoadGltf(file);
        } catch (const std::exception& e) {
            problems.Add(true, e.what());
        }
    } else if (kind == "scene" || kind == "prefab") {
        try {
            Scene                    scratch;
            std::vector<ModelHandle> models;
            if (kind == "scene")
                models = LoadSceneFile(file, scratch, nullptr);
            else
                (void)InstantiatePrefab(scratch, nullptr, file, NullEntity, {}, models);
            MissingFiles(host.GetProject(), file, Json::parse(ReadText(file)), problems);
        } catch (const std::exception& e) {
            problems.Add(true, e.what());
        }
    } else {
        problems = CheckText(host, file, kind, ReadText(file)).problems;
    }
    return {{{"file", host.GetProject().Relative(file)}, {"kind", kind}, {"ok", !problems.errors}, {"problems", std::move(problems.list)}}};
}

Reply AssetWrite(Host& host, const Json& args)
{
    const Project&    project = host.GetProject();
    const fs::path    file    = ProjectPath(project, args.at("file").get<std::string>());
    const std::string kind    = AssetKind(file);
    if (kind == "scene" || kind == "prefab")
        throw Failure("scenes and prefabs are made with the scene, entity and prefab commands");
    static constexpr std::string_view kWritable[] = {"blueprint", "material",  "material_function", "material_instance", "particle_effect", "anim_graph", "behavior_tree",
                                                     "sound_cue", "physics_material", "enum",       "struct",            "interface"};
    if (std::ranges::find(kWritable, kind) == std::end(kWritable))
        throw Failure("the extension of '" + project.Relative(file) + "' is not one of an asset that can be written (asset_example shows them)");
    return {WriteAsset(host, file, args.at("content").dump(), args.value("force", false))};
}

Json WriteAsset(Host& host, const fs::path& file, const std::string& text, bool force)
{
    const Project& project  = host.GetProject();
    const fs::path relative = file.lexically_relative(project.ContentDirectory());
    if (relative.empty() || *relative.begin() == "..")
        throw Failure("assets belong below Content/");
    const Checked checked = CheckText(host, file, AssetKind(file), text);
    Json          result{{"file", project.Relative(file)}, {"problems", checked.problems.list}};
    if (checked.text.empty() || (checked.problems.errors && !force)) {
        std::string message = "not written:";
        for (const Json& p : checked.problems.list)
            message += "\n- " + p["severity"].get<std::string>() + ": " + p["message"].get<std::string>() +
                       (p.contains("node") ? std::format(" (node {})", p["node"].get<std::uint32_t>()) : "");
        if (!checked.text.empty())
            message += "\n(force writes it anyway)";
        throw Failure(message);
    }
    host.BeforeAssetWrite(file);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (std::string error; !WriteFileAtomic(file, checked.text, &error))
        throw Failure(error);
    host.AssetWritten(file);
    return result;
}

Reply AssetExample(Host&, const Json& args)
{
    const std::string kind = args.at("kind").get<std::string>();
    Json              content;
    const char*       file = "";
    const char*       note = "";
    if (kind == "blueprint") {
        ScriptGraph graph;
        graph.variables.push_back({.name = "Speed", .type = PinType::Float, .value = 90.0f, .exposed = true});
        const auto begin = graph.AddNode("Event.BeginPlay", {0, 0}), print = graph.AddNode("Debug.Print", {300, 0});
        graph.FindNode(print)->defaults["Text"] = std::string("Hello");
        (void)graph.Connect(begin, "Then", print, "Exec");
        if (graph.links.empty()) // pin names from the registry
            for (const PinInfo& out : NodePins(graph, *graph.FindNode(begin)))
                for (const PinInfo& in : NodePins(graph, *graph.FindNode(print)))
                    if (graph.links.empty() && out.output && !in.output && out.type.kind == PinKind::Exec && in.type.kind == PinKind::Exec)
                        (void)graph.Connect(begin, out.name, print, in.name);
        content = Json::parse(ScriptGraphToJson(graph));
        file    = "Content/Scripts/Hello.ugraph";
        note    = "links go from an output pin to an input pin of nodes by id; entity_set with {\"script\":{\"graph\":\"Content/Scripts/Hello.ugraph\"}} attaches it";
    } else if (kind == "material" || kind == "material_function") {
        const bool function = kind == "material_function";
        content             = Json::parse(MaterialGraphToJson(function ? MakeDefaultMaterialFunction() : MakeDefaultMaterialGraph(), {}));
        file                = function ? "Content/Materials/Tint.umatfn" : "Content/Materials/Paint.umat";
        note                = "entity_set with {\"materialOverrides\":{\"materials\":[\"Content/Materials/Paint.umat\"]}} uses a material";
    } else if (kind == "material_instance") {
        MaterialInstanceFile instance;
        instance.parent = "Paint.umat";
        const MaterialGraph defaults = MakeDefaultMaterialGraph();
        for (const MaterialParameter& p : defaults.parameters)
            instance.overrides.push_back({.name = p.name, .type = p.type, .value = p.value, .texture = p.texture});
        content = Json::parse(MaterialInstanceToJson(instance, {}));
        file    = "Content/Materials/RedPaint.uminst";
        note    = "parent: a material or instance, relative to this file";
    } else if (kind == "particle_effect") {
        content = Json::parse(ParticleEffectToJson(MakeDefaultParticleEffect(), {}));
        file    = "Content/Effects/Sparks.uparticle";
    } else if (kind == "behavior_tree") {
        content = Json::parse(BehaviorTreeToJson(MakeBehaviorTree(BehaviorPreset::Guard)));
        file    = "Content/AI/Guard.ubt";
        note    = "boxes: node_list with graph \"behavior\"; entity_set with {\"aiController\":{\"behavior\":\"Content/AI/Guard.ubt\"}} gives it to an entity (with navAgent, in a scene with navMeshBounds)";
    } else if (kind == "anim_graph") {
        content = Json::parse(AnimGraphToJson(MakeDefaultAnimGraph(), {}));
        file    = "Content/Animations/Hero.uanim";
    } else if (kind == "sound_cue") {
        content = {{"version", 1},     {"variants", {{{"sound", "../Sounds/step1.wav"}, {"weight", 1.0}, {"volume", 1.0}, {"pitch", 1.0}}}},
                   {"volumeMin", 0.9}, {"volumeMax", 1.0}, {"pitchMin", 0.95}, {"pitchMax", 1.05}, {"noRepeat", true},
                   {"priority", 128},  {"maxInstances", 0}, {"limitMode", "steal"}};
        file    = "Content/Sounds/Steps.ucue";
        note    = "sound paths are relative to this file";
    } else if (kind == "physics_material") {
        content = {{"version", 1}, {"friction", 0.5}, {"restitution", 0.0}, {"surface", "Default"}, {"absorption", 0.6}};
        file    = "Content/Physics/Ice.uphysmat";
    } else if (kind == "enum") {
        content = {{"version", 1}, {"enum", "Color"}, {"values", {"Red", "Green"}}};
        file    = "Content/Types/Color.uenum";
    } else if (kind == "struct") {
        content = {{"version", 1}, {"struct", "Item"}, {"fields", {{{"name", "Count"}, {"type", "int"}, {"value", 1}}}}};
        file    = "Content/Types/Item.ustruct";
    } else {
        content = {{"version", 1},
                   {"interface", "Damageable"},
                   {"functions", {{{"name", "TakeDamage"}, {"inputs", {{{"name", "Amount"}, {"type", "float"}}}}, {"outputs", Json::array()}}}}};
        file    = "Content/Types/Damageable.uinterface";
    }
    Json j{{"kind", kind}, {"file", file}, {"content", std::move(content)}};
    if (*note)
        j["note"] = note;
    return {j};
}

Reply NodeList(Host& host, const Json& args)
{
    const std::string find  = args.value("find", std::string());
    const std::size_t limit = args.value("limit", std::size_t{25});
    if (args.value("graph", std::string("blueprint")) == "material")
        return {ListNodes(MaterialNodeTypes(), find, limit, MaterialNodeJson, [](const MaterialNodeDesc& d) { return d.hidden; })};
    if (args.value("graph", std::string()) == "behavior") {
        std::vector<BehaviorBoxType> boxes;
        for (const BehaviorNodeDesc& d : BehaviorNodeTypes())
            boxes.push_back({d.id, d.title, ToString(d.kind), &d});
        return {ListNodes(boxes, find, limit, BehaviorBoxJson, [](const BehaviorBoxType&) { return false; })};
    }
    host.LoadScriptTypes();
    return {ListNodes(ScriptNodeTypes(), find, limit, BlueprintNode, [](const NodeDesc& d) { return d.hidden; })};
}

Reply PackageGame(Host& host, const Json& args)
{
    const std::string mode = args.value("mode", std::string("game")), dlc = args.value("dlc", std::string());
    if ((mode == "dlc") != !dlc.empty())
        throw Failure("'dlc' names the folder of Content/DLC and belongs to the mode dlc");
    return host.Package({.output = ProjectPath(host.GetProject(), args.at("output").get<std::string>(), false), .patch = mode == "patch", .dlc = dlc});
}

} // namespace Engine::Automation
