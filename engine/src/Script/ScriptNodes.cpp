#include "Engine/Script/ScriptNodes.h"
#include "Engine/Terrain/TerrainData.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Assets/Primitives.h"
#include "Engine/Audio/AudioSystem.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Navigation/NavigationWorld.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Animation/AnimationSystem.h"
#include "Engine/Particles/ParticleWorld.h"
#include "Engine/Physics/Ragdoll.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/GameOptions.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/LevelStreaming.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"
#include "Engine/Sprites/TileMap.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <random>
#include <unordered_map>

namespace Engine {

namespace {

// --- Registry construction helpers --------------------------------------------------------------

PinInfo In(std::string name, PinType type) { return {std::move(name), type, false}; }
PinInfo Out(std::string name, PinType type) { return {std::move(name), type, true}; }
PinInfo ExecIn(std::string name = "In") { return In(std::move(name), PinType::Exec); }
PinInfo ExecOut(std::string name = "Then") { return Out(std::move(name), PinType::Exec); }

using P = PinType;

NodeDesc Pure(std::string type, std::string title, std::string category, std::vector<PinInfo> pins,
              std::function<void(ScriptContext&)> evaluate, std::string tooltip = {})
{
    NodeDesc d;
    d.type     = std::move(type);
    d.title    = std::move(title);
    d.category = std::move(category);
    d.tooltip  = std::move(tooltip);
    d.kind     = NodeKind::Pure;
    d.pins     = std::move(pins);
    d.evaluate = std::move(evaluate);
    return d;
}

// Impure node with "In" and "Then": `run` does the work, then the chain continues at "Then".
NodeDesc Action(std::string type, std::string title, std::string category, std::vector<PinInfo> data,
                std::function<void(ScriptContext&)> run, std::string tooltip = {})
{
    NodeDesc d;
    d.type     = std::move(type);
    d.title    = std::move(title);
    d.category = std::move(category);
    d.tooltip  = std::move(tooltip);
    d.kind     = NodeKind::Impure;
    d.pins     = {ExecIn(), ExecOut()};
    d.pins.insert(d.pins.end(), data.begin(), data.end());
    d.execute = [run = std::move(run)](ScriptContext& c, int) {
        run(c);
        return 1; // "Then"
    };
    return d;
}

NodeDesc Flow(std::string type, std::string title, std::vector<PinInfo> pins, std::function<int(ScriptContext&, int)> execute,
              std::string tooltip = {})
{
    NodeDesc d;
    d.type     = std::move(type);
    d.title    = std::move(title);
    d.category = "Flow";
    d.tooltip  = std::move(tooltip);
    d.kind     = NodeKind::Impure;
    d.pins     = std::move(pins);
    d.execute  = std::move(execute);
    return d;
}

NodeDesc Event(std::string type, std::string title, std::vector<PinInfo> outputs, std::string tooltip = {})
{
    NodeDesc d;
    d.type     = std::move(type);
    d.title    = std::move(title);
    d.category = "Events";
    d.tooltip  = std::move(tooltip);
    d.kind     = NodeKind::Event;
    d.pins     = {ExecOut("Out")};
    d.pins.insert(d.pins.end(), outputs.begin(), outputs.end());
    return d;
}

NodeDesc WithDefaults(NodeDesc d, std::vector<std::pair<std::string, ScriptValue>> defaults)
{
    d.defaults = std::move(defaults);
    return d;
}

NodeDesc WithParam(NodeDesc d, ParamKind kind, std::string label, std::string def, std::vector<std::string> choices = {})
{
    d.paramKind    = kind;
    d.paramLabel   = std::move(label);
    d.paramDefault = std::move(def);
    d.paramChoices = std::move(choices);
    return d;
}

// --- Scene helpers ------------------------------------------------------------------------------

bool Alive(ScriptContext& c, Entity e)
{
    const Registry& r = c.GetScene().GetRegistry();
    return e != NullEntity && r.Valid(e) && r.Has<Transform>(e);
}

// Target entity of a pin; reports invalid ones.
std::optional<Entity> Target(ScriptContext& c, int pin)
{
    const Entity e = c.InEntity(pin);
    if (!Alive(c, e)) {
        c.Error("Target is not a valid entity");
        return std::nullopt;
    }
    return e;
}

// Mesh entities of a target's subtree (itself included): material nodes on a model root reach
// every mesh of the model.
template <class F>
std::uint32_t ForEachMeshBelow(ScriptContext& c, Entity root, F&& fn)
{
    Registry&           registry = c.GetScene().GetRegistry();
    std::uint32_t       count    = 0;
    std::vector<Entity> stack{root};
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (!registry.Valid(e))
            continue;
        if (registry.Has<MeshRenderer>(e)) {
            fn(e);
            ++count;
        }
        if (const Hierarchy* h = registry.TryGet<Hierarchy>(e))
            stack.insert(stack.end(), h->children.begin(), h->children.end());
    }
    return count;
}

void SetMaterialParameter(ScriptContext& c, Entity target, const std::string& name, glm::vec4 value, std::int32_t submesh)
{
    if (name.empty())
        return c.Error("Parameter name is empty");
    Registry& registry = c.GetScene().GetRegistry();
    const std::uint32_t meshes = ForEachMeshBelow(c, target, [&](Entity e) {
        if (!registry.Has<MaterialOverrides>(e))
            registry.Emplace<MaterialOverrides>(e, MaterialOverrides{});
        MaterialOverrides& o = registry.Get<MaterialOverrides>(e);
        auto it = std::find_if(o.parameters.begin(), o.parameters.end(), [&](const MaterialParameterOverride& p) {
            return p.name == name && p.submesh == submesh;
        });
        if (it == o.parameters.end())
            o.parameters.push_back({name, value, submesh});
        else if (it->value != value)
            it->value = value;
        else
            return; // unchanged: no GPU update
        c.GetScene().MarkChanged(e);
    });
    if (meshes == 0)
        c.Error("Target has no mesh (Mesh Renderer) in its hierarchy");
}

// The entity with the AnimationController: the target itself or the first one below it (the
// blueprint often sits on the character, the model instance is a child).
std::optional<Entity> ControllerTarget(ScriptContext& c, int pin)
{
    const auto entity = Target(c, pin);
    if (!entity)
        return std::nullopt;
    if (!c.Animation()) {
        c.Error("No animation system");
        return std::nullopt;
    }
    const Registry&     r = c.GetScene().GetRegistry();
    std::vector<Entity> queue{*entity};
    for (std::size_t i = 0; i < queue.size(); ++i) {
        if (r.Has<AnimationController>(queue[i])) {
            c.Animation()->Prepare(c.GetScene(), queue[i]); // names are checked once bound
            return queue[i];
        }
        for (const Entity child : r.Get<Hierarchy>(queue[i]).children)
            queue.push_back(child);
    }
    c.Error("Target has no Animation Controller");
    return std::nullopt;
}

std::optional<Entity> AnimatorTarget(ScriptContext& c, int pin)
{
    const std::optional<Entity> entity = Target(c, pin);
    if (!entity)
        return std::nullopt;
    if (!c.GetScene().GetRegistry().Has<Animator>(*entity)) {
        c.Error("Target has no Animator");
        return std::nullopt;
    }
    return entity;
}

glm::mat4 World(ScriptContext& c, Entity e)
{
    c.GetScene().UpdateTransforms(); // cheap when nothing is dirty
    return c.GetScene().GetRegistry().Get<WorldTransform>(e).matrix;
}

glm::mat4 ParentWorld(ScriptContext& c, Entity e)
{
    const Registry& r      = c.GetScene().GetRegistry();
    const Entity    parent = r.Get<Hierarchy>(e).parent;
    return parent != NullEntity && r.Valid(parent) ? World(c, parent) : glm::mat4(1.0f);
}

glm::vec3 ScaleOf(const glm::mat4& m)
{
    return {glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))};
}

glm::quat RotationOf(const glm::mat4& m)
{
    const glm::vec3 s = glm::max(ScaleOf(m), glm::vec3(1e-6f));
    return glm::normalize(glm::quat_cast(glm::mat3(glm::vec3(m[0]) / s.x, glm::vec3(m[1]) / s.y, glm::vec3(m[2]) / s.z)));
}

// Script math can produce NaN / infinity (Pow(-1, 0.5), Exp(100), a singular parent): such values
// never reach transforms or the physics engine. The node reports an error and does nothing.
bool FiniteInput(ScriptContext& c, const glm::vec3& v)
{
    if (IsFinite(v))
        return true;
    c.Error("Ignored a non-finite vector (NaN or infinity)");
    return false;
}

void SetWorldPosition(ScriptContext& c, Entity e, const glm::vec3& p)
{
    const glm::mat4 parent = ParentWorld(c, e);
    const glm::vec3 local  = glm::vec3(glm::inverse(parent) * glm::vec4(p, 1.0f));
    if (FiniteInput(c, local))
        c.GetScene().EditTransform(e).position = local;
}

void SetWorldRotation(ScriptContext& c, Entity e, const glm::quat& q)
{
    const glm::quat parent = RotationOf(ParentWorld(c, e));
    const glm::quat local  = glm::normalize(glm::conjugate(parent) * q);
    if (IsFinite(local))
        c.GetScene().EditTransform(e).rotation = local;
    else
        c.Error("Ignored a non-finite rotation (NaN or infinity)");
}

void SetLocalScale(ScriptContext& c, Entity e, const glm::vec3& scale)
{
    if (FiniteInput(c, scale))
        c.GetScene().EditTransform(e).scale = scale;
}

glm::quat FromEulerDegrees(const glm::vec3& degrees) { return glm::quat(glm::radians(degrees)); }
glm::vec3 ToEulerDegrees(const glm::quat& q) { return glm::degrees(glm::eulerAngles(q)); }

std::mt19937& Rng()
{
    static thread_local std::mt19937 rng{std::random_device{}()};
    return rng;
}

// Variable nodes: pins typed like the variable (float if it does not exist).
PinType VariableType(const ScriptGraph& graph, const ScriptNode& node)
{
    const ScriptVariable* v = graph.FindVariableInScope(node.function, node.param);
    return v ? v->type : PinType::Float;
}

// Element type of an array variable node (float if it is none).
PinType VariableElement(const ScriptGraph& graph, const ScriptNode& node)
{
    const PinType t = VariableType(graph, node);
    return IsArray(t) ? ElementType(t) : PinType::Float;
}

// Element type named by a param ("int", "struct:Item", "vec3:3" -> Vec3, "intArray" -> int[]); float
// if it names none.
PinType ElementParam(const std::string& param)
{
    const auto t = PinTypeFromString(SplitTypeAndCount(param, 0).first);
    return t && t->kind != PinKind::Exec ? *t : PinType::Float;
}

// Any value type named by a param (scalars and containers).
PinType ValueParam(const std::string& param)
{
    const auto t = PinTypeFromString(param);
    return t && t->kind != PinKind::Exec ? *t : PinType::Float;
}

std::vector<ScriptParam> FunctionParams(const ScriptGraph& graph, const std::string& name, bool inputs)
{
    const ScriptFunction* f = graph.FindFunction(name);
    return f ? (inputs ? f->inputs : f->outputs) : std::vector<ScriptParam>{};
}

int MouseButtonFromName(const std::string& name) { return name == "Right" ? 1 : name == "Middle" ? 2 : 0; }

// The camera of a pin: unconnected = the scene's primary camera (not self).
Entity CameraOf(ScriptContext& c, int pin)
{
    return c.Connected(pin) ? c.InEntity(pin) : c.GetScene().FindPrimaryCamera();
}

// "Item.count" -> {"Item", "count"} (the part after the first dot may be empty).
std::pair<std::string, std::string> SplitDotted(const std::string& param)
{
    const std::size_t dot = param.find('.');
    return dot == std::string::npos ? std::pair{param, std::string()} : std::pair{param.substr(0, dot), param.substr(dot + 1)};
}

// Comma separated case values, trimmed.
std::vector<std::string> SplitCases(const std::string& param)
{
    std::vector<std::string> cases;
    std::size_t              start = 0;
    while (start <= param.size()) {
        const std::size_t comma = std::min(param.find(',', start), param.size());
        std::string       c     = param.substr(start, comma - start);
        c.erase(0, c.find_first_not_of(' '));
        c.erase(c.find_last_not_of(' ') + 1);
        if (!c.empty())
            cases.push_back(std::move(c));
        start = comma + 1;
    }
    return cases;
}

// Map type of a param / map variable (a string -> int map if it names none).
PinType MapParam(const std::string& param)
{
    const PinType t = ValueParam(param);
    return IsMap(t) ? t : PinType::Map(PinType::String, PinType::Int);
}

std::uint32_t CountParam(const std::string& param, std::uint32_t min, std::uint32_t max)
{
    std::uint32_t n = min;
    std::from_chars(param.data(), param.data() + param.size(), n);
    return std::clamp(n, min, max);
}

// Values of the data inputs from pin `first` on (calls forwarding their arguments).
std::vector<ScriptValue> DataInputs(ScriptContext& c, int first)
{
    std::vector<ScriptValue>  args;
    std::span<const PinInfo>  pins = c.Pins();
    for (int i = first; i < static_cast<int>(pins.size()); ++i)
        if (!pins[static_cast<std::size_t>(i)].output && pins[static_cast<std::size_t>(i)].type != PinType::Exec)
            args.push_back(c.In(i));
    return args;
}

// Pins of a call: (exec) inputs then outputs of a signature.
std::vector<PinInfo> SignaturePins(std::vector<PinInfo> pins, const std::vector<ScriptParam>& inputs,
                                   const std::vector<ScriptParam>& outputs)
{
    for (const ScriptParam& p : inputs)
        pins.push_back(In(p.name, p.type));
    for (const ScriptParam& p : outputs)
        pins.push_back(Out(p.name, p.type));
    return pins;
}

// A macro of the graph, or "<Library>.<Macro>".
const ScriptMacro* FindMacroRef(const ScriptGraph& graph, const std::string& name)
{
    if (const ScriptMacro* m = graph.FindMacro(name))
        return m;
    return name.find('.') != std::string::npos ? ScriptRegistry::FindLibraryMacro(name) : nullptr;
}

// --- Timelines and tweens ------------------------------------------------------------------------

// Timeline node pins: 0..5 exec inputs, 6 New Time, 7 Update, 8 Finished, 9 Reversed, 10 Time,
// then one per track. State: flag = playing, flag2 = reversed, time = position.
constexpr int kTimelineUpdate = 7, kTimelineFinished = 8, kTimelineReversed = 9, kTimelineTime = 10, kTimelineTracks = 11;

int RunTimeline(ScriptContext& c, int entry)
{
    if (entry == kScriptResume) // further outputs of a tick (event tracks, Finished)
        return c.ResumeData();
    const ScriptTimeline* t = c.Graph().FindTimeline(c.Param());
    if (!t) {
        c.Error("Unknown timeline '" + c.Param() + "'");
        return kScriptStop;
    }
    ScriptContext::NodeState& s = c.State();
    const double length         = std::max(t->length, 1e-4f);
    const auto   outputs        = [&] {
        c.Out(kTimelineReversed, s.flag2);
        c.Out(kTimelineTime, static_cast<float>(s.time));
        for (std::size_t i = 0; i < t->tracks.size(); ++i) {
            const ScriptTimelineTrack& track = t->tracks[i];
            if (track.kind == ScriptTrackKind::Event)
                continue;
            const glm::vec3 v = EvaluateTrack(track, static_cast<float>(s.time));
            c.Out(kTimelineTracks + static_cast<int>(i), track.kind == ScriptTrackKind::Vector ? ScriptValue(v) : ScriptValue(v.x));
        }
    };
    if (entry >= 0) {
        switch (entry) {
        case 0: s.flag = true, s.flag2 = false; break;                // Play
        case 1: s.flag = true, s.flag2 = false, s.time = 0.0; break;   // Play from Start
        case 2: s.flag = false; break;                                // Stop
        case 3: s.flag = true, s.flag2 = true; break;                 // Reverse
        case 4: s.flag = true, s.flag2 = true, s.time = length; break; // Reverse from End
        case 5: s.time = std::clamp(static_cast<double>(c.InFloat(6)), 0.0, length); break;
        default: break;
        }
        c.SetTicking(s.flag);
        outputs();
        return kScriptStop; // Update fires with the next tick
    }
    if (entry != kScriptTick || !s.flag) {
        c.SetTicking(false);
        return kScriptStop;
    }
    const double before = s.time;
    double       after  = before + (s.flag2 ? -1.0 : 1.0) * c.DeltaTime();
    bool         wrapped = false, finished = false;
    const bool   around  = t->loop && c.DeltaTime() >= length; // a whole turn or more: every event key once
    if (!s.flag2 && after >= length) {
        wrapped  = t->loop;
        finished = !t->loop;
        after    = t->loop ? std::fmod(after, length) : length;
    } else if (s.flag2 && after <= 0.0) {
        wrapped  = t->loop;
        finished = !t->loop;
        after    = t->loop ? length + std::fmod(after, length) : 0.0;
    }
    s.time = after;
    outputs();
    // Event keys passed: (before, after] forward, [after, before) backwards (both ends at the start).
    const auto passed = [&](double k) {
        const bool atStart = s.flag2 ? before >= length && k >= length : before <= 0.0 && k <= 0.0;
        if (atStart || around)
            return true;
        if (!s.flag2)
            return wrapped ? k > before || k <= after : k > before && k <= after;
        return wrapped ? k < before || k >= after : k < before && k >= after;
    };
    std::vector<int> fire{kTimelineUpdate};
    for (std::size_t i = 0; i < t->tracks.size(); ++i)
        if (t->tracks[i].kind == ScriptTrackKind::Event)
            for (const ScriptTimelineKey& k : t->tracks[i].keys)
                if (passed(k.time))
                    fire.push_back(kTimelineTracks + static_cast<int>(i));
    if (finished) {
        s.flag = false;
        c.SetTicking(false);
        fire.push_back(kTimelineFinished);
    }
    for (std::size_t i = 1; i < fire.size(); ++i)
        c.PushContinuation(fire[i]);
    return fire.front();
}

// Tweens: 0 In, 1 Target, 2 value, 3 Duration, 4 Completed. State: value = target, values = {from,
// to, duration}, time = elapsed. A new trigger restarts from the current value.
int RunTween(ScriptContext& c, int entry, const std::function<ScriptValue(ScriptContext&, Entity)>& current,
             const std::function<void(ScriptContext&, Entity, const ScriptValue&, const ScriptValue&, float)>& apply)
{
    ScriptContext::NodeState& s = c.State();
    if (entry == 0) {
        const auto e = Target(c, 1);
        if (!e)
            return kScriptStop;
        s.value  = *e;
        s.values = {current(c, *e), c.In(2), c.InFloat(3)};
        s.time   = 0.0;
        c.SetTicking(true);
        return kScriptStop;
    }
    if (entry != kScriptTick || s.values.size() != 3)
        return kScriptStop;
    const Entity e = std::get<Entity>(s.value);
    if (!Alive(c, e)) {
        c.SetTicking(false);
        return kScriptStop;
    }
    s.time += c.DeltaTime();
    const float duration = std::get<float>(s.values[2]);
    const float alpha    = duration > 0.0f ? std::min(static_cast<float>(s.time) / duration, 1.0f) : 1.0f;
    apply(c, e, s.values[0], s.values[1], ScriptEase(c.Param(), alpha));
    if (alpha < 1.0f)
        return kScriptStop;
    c.SetTicking(false);
    return 4; // Completed
}

// --- Keys ---------------------------------------------------------------------------------------

struct KeyEntry {
    std::string name;
    int         code;
};

const std::vector<KeyEntry>& KeyTable()
{
    static const std::vector<KeyEntry> table = [] {
        std::vector<KeyEntry> t;
        for (char c = 'A'; c <= 'Z'; ++c)
            t.push_back({std::string(1, c), c});
        for (char c = '0'; c <= '9'; ++c)
            t.push_back({std::string(1, c), c});
        const std::pair<const char*, int> named[] = {
            {"Space", 32},        {"Enter", 257},       {"Escape", 256},    {"Tab", 258},        {"Backspace", 259},
            {"Right", 262},       {"Left", 263},        {"Down", 264},      {"Up", 265},         {"LeftShift", 340},
            {"LeftControl", 341}, {"LeftAlt", 342},     {"RightShift", 344}, {"RightControl", 345}};
        for (const auto& [name, code] : named)
            t.push_back({name, code});
        for (int i = 1; i <= 12; ++i)
            t.push_back({"F" + std::to_string(i), 289 + i});
        return t;
    }();
    return table;
}

// --- The catalog --------------------------------------------------------------------------------

std::vector<NodeDesc> BuildRegistry()
{
    std::vector<NodeDesc> r;
    const auto add = [&](NodeDesc d) { r.push_back(std::move(d)); };

    // Events (outputs filled by ScriptSystem when they fire).
    add(Event("Event.BeginPlay", "Event BeginPlay", {}, "When play starts (or the script is added while playing)"));
    add(Event("Event.Tick", "Event Tick", {Out("Delta Seconds", P::Float)}, "Every frame while playing"));
    add(Event("Event.EndPlay", "Event EndPlay", {}, "When play stops or the script / entity is removed"));
    add(Event("Event.Construction", "Construction Script",  {},
              "Runs in the editor after changes and when play starts (before BeginPlay); entities it creates are rebuilt "
              "each time and not saved. No latent nodes, timers or timelines"));
    const auto contactOutputs = [] {
        return std::vector<PinInfo>{Out("Other", P::Entity),   Out("Is Trigger", P::Bool), Out("Point", P::Vec3),
                                    Out("Normal", P::Vec3),    Out("Impulse", P::Float),   Out("Surface", P::String),
                                    Out("Other Surface", P::String)};
    };
    add(Event("Event.CollisionBegin", "On Collision Begin", contactOutputs(),
              "This entity starts touching another body (physics). Normal: towards the other body; Impulse: "
              "estimated (N*s); Surface: physics material surfaces"));
    add(Event("Event.CollisionEnd", "On Collision End", contactOutputs(),
              "This entity stops touching another body (the last contact seen)"));
    add(Event("Event.CollisionStay", "On Collision Stay", contactOutputs(),
              "Every physics step while this entity touches another body (Physics settings: Persist events)"));
    add(WithParam(Event("Event.Hit", "On Hit",
                        {Out("Other", P::Entity), Out("Point", P::Vec3), Out("Normal", P::Vec3), Out("Impulse", P::Float),
                         Out("Surface", P::String), Out("Other Surface", P::String)},
                        "This entity started touching a solid body at least this hard (impact sounds, damage)"),
                  ParamKind::Text, "Min Impulse", "1"));
    add(Event("Event.JointBroken", "On Joint Broken",
              {Out("Joint", P::Entity), Out("Body A", P::Entity), Out("Body B", P::Entity)},
              "A joint on this entity (or connecting it) exceeded its break force / torque"));
    add(Event("Event.AnimNotify", "On Anim Notify", {Out("Name", P::String), Out("State", P::String), Out("Location", P::Vec3)},
              "A state of the animation graph on this entity or below it passed a notify (Location: its bone, else the entity)"));
    add(Event("Event.AiSpotted", "On AI Target Spotted", {Out("Target", P::Entity), Out("Location", P::Vec3), Out("Sense", P::String)},
              "The AI on this entity noticed a target (Sense: Sight, Touch, Damage or Team)"));
    add(Event("Event.AiLost", "On AI Target Lost", {Out("Target", P::Entity), Out("Location", P::Vec3)},
              "The AI on this entity forgot its target (Location: where it was last)"));
    add(Event("Event.AiHeard", "On AI Heard Noise", {Out("Location", P::Vec3), Out("From", P::Entity)},
              "The AI on this entity heard a noise (at most once a second)"));
    add(Event("Event.Damage", "On Damage", {Out("Amount", P::Float), Out("From", P::Entity), Out("Location", P::Vec3)},
              "An AI or the player hit this entity (or a part of it), or Apply Damage was called on it. Health has lost the amount already; without Health subtract it from a value of your own"));
    add(Event("Event.Died", "On Death", {Out("By", P::Entity), Out("Location", P::Vec3)}, "The Health of this entity has reached 0 (By: who hit it last)"));
    add(Event("Event.Respawned", "On Respawn", {}, "This entity lives again: Respawn after has passed, or its Health was set"));
    add(Event("Event.LevelLoaded", "On Level Loaded", {Out("Level", P::String)},
              "A streamed level was added to the scene (Level: its file, relative to the project)"));
    add(Event("Event.LevelUnloaded", "On Level Unloaded", {Out("Level", P::String)},
              "A streamed level was removed from the scene"));
    add(Event("Event.MigrateSaveGame", "On Migrate Save Game",
              {Out("Slot", P::String), Out("From Version", P::Int), Out("To Version", P::Int)},
              "A save slot of an older save version (project settings) was just read: convert its values with "
              "Get / Set Save Value (the slot then counts as current; Save Game to Slot writes the new version)"));
    add(Event("Event.UIClicked", "On UI Clicked", {}, "An interactive UI button was clicked"));
    add(Event("Event.UIValueChanged", "On UI Value Changed", {Out("Value", P::Float)},
              "A UI slider value changed"));
    add(Event("Event.UICheckedChanged", "On UI Checked Changed", {Out("Checked", P::Bool)},
              "A UI checkbox changed state"));
    add(WithParam(Event("Event.KeyPressed", "On Key Pressed", {}, "The key went down this frame"), ParamKind::Key,
                  "Key", "Space"));
    add(WithParam(Event("Event.KeyReleased", "On Key Released", {}, "The key went up this frame"), ParamKind::Key,
                  "Key", "Space"));
    {
        // Declared events (ScriptGraph::events) have parameters: outputs here, inputs on the calls.
        NodeDesc d = Event("Event.Custom", "Custom Event", {},
                           "Runs when a Call Custom Event node with this name runs (or a bound dispatcher, a timer)");
        d.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecOut("Out")};
            if (const ScriptEventDecl* e = g.FindEvent(n.param))
                for (const ScriptParam& p : e->params)
                    pins.push_back(Out(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Text, "Name", "MyEvent"));
    }

    // Flow control.
    add(Flow("Flow.Branch", "Branch", {ExecIn(), In("Condition", P::Bool), ExecOut("True"), ExecOut("False")},
             [](ScriptContext& c, int) { return c.InBool(1) ? 2 : 3; }, "If / else"));
    {
        NodeDesc d = Flow("Flow.Sequence", "Sequence", {}, [](ScriptContext& c, int entry) {
            const std::int32_t outputs = static_cast<std::int32_t>(CountParam(c.Param(), 2, 16));
            const std::int32_t next    = entry == kScriptResume ? c.ResumeData() : 0;
            if (next + 1 < outputs)
                c.PushContinuation(next + 1);
            return 1 + next;
        }, "Runs the outputs one after another");
        d.resolvePins = [](const ScriptGraph&, const ScriptNode& node) {
            std::vector<PinInfo> pins{ExecIn()};
            for (std::uint32_t i = 0, n = CountParam(node.param, 2, 16); i < n; ++i)
                pins.push_back(ExecOut("Then " + std::to_string(i)));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Count, "Outputs", "2"));
    }
    add(WithDefaults(Flow("Flow.ForLoop", "For Loop",
             {ExecIn(), In("First Index", P::Int), In("Last Index", P::Int), ExecOut("Loop Body"), Out("Index", P::Int),
              ExecOut("Completed")},
             [](ScriptContext& c, int entry) {
                 const std::int32_t index = entry == kScriptResume ? c.ResumeData() : c.InInt(1);
                 if (index > c.InInt(2))
                     return 5;
                 c.Out(4, index);
                 c.PushContinuation(index + 1);
                 return 3;
             },
             "Runs Loop Body for First..Last (inclusive), then Completed"),
                     {{"Last Index", std::int32_t{9}}}));
    add(Flow("Flow.WhileLoop", "While Loop", {ExecIn(), In("Condition", P::Bool), ExecOut("Loop Body"), ExecOut("Completed")},
             [](ScriptContext& c, int) {
                 if (!c.InBool(1))
                     return 3;
                 c.PushContinuation(0);
                 return 2;
             },
             "Runs Loop Body while Condition is true"));
    add(Flow("Flow.DoOnce", "Do Once", {ExecIn(), ExecIn("Reset"), ExecOut("Completed")},
             [](ScriptContext& c, int entry) {
                 ScriptContext::NodeState& s = c.State();
                 if (entry == 1) {
                     s.flag = false;
                     return kScriptStop;
                 }
                 if (s.flag)
                     return kScriptStop;
                 s.flag = true;
                 return 2;
             },
             "Passes only the first time (until Reset)"));
    add(Flow("Flow.FlipFlop", "Flip Flop", {ExecIn(), ExecOut("A"), ExecOut("B"), Out("Is A", P::Bool)},
             [](ScriptContext& c, int) {
                 ScriptContext::NodeState& s = c.State();
                 const bool                a = !s.flag;
                 s.flag                     = a;
                 c.Out(3, a);
                 return a ? 1 : 2;
             },
             "Alternates between A and B"));
    add(Flow("Flow.Gate", "Gate",
             {ExecIn("Enter"), ExecIn("Open"), ExecIn("Close"), ExecIn("Toggle"), In("Start Closed", P::Bool), ExecOut("Exit")},
             [](ScriptContext& c, int entry) {
                 ScriptContext::NodeState& s = c.State();
                 if (!s.flag2) { // first use: initial state
                     s.flag2 = true;
                     s.flag  = !c.InBool(4);
                 }
                 switch (entry) {
                 case 0: return s.flag ? 5 : kScriptStop;
                 case 1: s.flag = true; break;
                 case 2: s.flag = false; break;
                 case 3: s.flag = !s.flag; break;
                 default: break;
                 }
                 return kScriptStop;
             },
             "Enter passes while the gate is open"));
    add(WithDefaults(Flow("Flow.Delay", "Delay", {ExecIn(), In("Duration", P::Float), ExecOut("Completed")},
             [](ScriptContext& c, int entry) {
                 ScriptContext::NodeState& s = c.State();
                 if (entry == kScriptResume) {
                     s.flag = false;
                     return 2;
                 }
                 if (s.flag) // already waiting: ignored (like UE)
                     return kScriptStop;
                 s.flag = true;
                 c.Suspend(std::max(c.InFloat(1), 0.0f), 0);
                 return kScriptStop;
             },
             "Continues after Duration seconds (latent)"),
                     {{"Duration", 1.0f}}));
    r.back().latent = true;
    {
        NodeDesc d = Flow("Flow.CallEvent", "Call Custom Event", {ExecIn(), ExecOut()},
                          [](ScriptContext& c, int) {
                              c.CallEvent(c.Param(), DataInputs(c, 2));
                              return 1;
                          },
                          "Runs the Custom Event nodes with this name");
        d.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), ExecOut()};
            if (const ScriptEventDecl* e = g.FindEvent(n.param))
                for (const ScriptParam& p : e->params)
                    pins.push_back(In(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Text, "Event", "MyEvent"));
    }

    // Variables (pins typed like the variable).
    {
        NodeDesc get = Pure("Variable.Get", "Get", "Variables", {}, [](ScriptContext& c) {
            if (const ScriptValue* v = c.Variable(c.Param()))
                c.Out(0, *v);
            else
                c.Error("Unknown variable '" + c.Param() + "'");
        });
        get.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            return std::vector<PinInfo>{Out("Value", VariableType(g, n))};
        };
        add(WithParam(std::move(get), ParamKind::Variable, "Variable", ""));

        NodeDesc set = Flow("Variable.Set", "Set", {}, [](ScriptContext& c, int) {
            if (ScriptValue* v = c.Variable(c.Param())) {
                *v = Convert(c.In(1), TypeOf(*v));
                c.Out(3, *v);
            } else {
                c.Error("Unknown variable '" + c.Param() + "'");
            }
            return 2;
        });
        set.category    = "Variables";
        set.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            const PinType t = VariableType(g, n);
            return std::vector<PinInfo>{ExecIn(), In("Value", t), ExecOut(), Out("Value", t)};
        };
        add(WithParam(std::move(set), ParamKind::Variable, "Variable", ""));
    }

    // Debug.
    add(WithDefaults(Action("Debug.Print", "Print String", "Debug", {In("Text", P::String), In("Duration", P::Float)},
                            [](ScriptContext& c) { c.Print(c.InString(2), c.InFloat(3)); }, "Log + message on screen"),
                     {{"Text", std::string("Hello")}, {"Duration", 2.0f}}));

    // Math: float.
    const auto binaryF = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Math.") + id + "Float", title, "Math|Float",
                 {In("A", P::Float), In("B", P::Float), Out("Result", P::Float)},
                 [fn](ScriptContext& c) { c.Out(2, fn(c.InFloat(0), c.InFloat(1))); }));
    };
    binaryF("Add", "+ (float)", [](float a, float b) { return a + b; });
    binaryF("Subtract", "- (float)", [](float a, float b) { return a - b; });
    binaryF("Multiply", "* (float)", [](float a, float b) { return a * b; });
    binaryF("Divide", "/ (float)", [](float a, float b) { return b != 0.0f ? a / b : 0.0f; });
    binaryF("Min", "Min (float)", [](float a, float b) { return std::min(a, b); });
    binaryF("Max", "Max (float)", [](float a, float b) { return std::max(a, b); });
    binaryF("Pow", "Power", [](float a, float b) { return std::pow(a, b); });
    binaryF("Mod", "% (float)", [](float a, float b) { return b != 0.0f ? std::fmod(a, b) : 0.0f; });
    const auto unaryF = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Math.") + id, title, "Math|Float", {In("Value", P::Float), Out("Result", P::Float)},
                 [fn](ScriptContext& c) { c.Out(1, fn(c.InFloat(0))); }));
    };
    unaryF("Abs", "Abs", [](float x) { return std::abs(x); });
    unaryF("Negate", "Negate", [](float x) { return -x; });
    unaryF("Sin", "Sin (radians)", [](float x) { return std::sin(x); });
    unaryF("Cos", "Cos (radians)", [](float x) { return std::cos(x); });
    unaryF("Sqrt", "Sqrt", [](float x) { return x > 0.0f ? std::sqrt(x) : 0.0f; });
    unaryF("Floor", "Floor", [](float x) { return std::floor(x); });
    add(Pure("Math.Clamp", "Clamp (float)", "Math|Float",
             {In("Value", P::Float), In("Min", P::Float), In("Max", P::Float), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(3, std::clamp(c.InFloat(0), c.InFloat(1), std::max(c.InFloat(1), c.InFloat(2)))); }));
    add(Pure("Math.Lerp", "Lerp", "Math|Float",
             {In("A", P::Float), In("B", P::Float), In("Alpha", P::Float), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(3, c.InFloat(0) + (c.InFloat(1) - c.InFloat(0)) * c.InFloat(2)); }));
    add(Pure("Math.RandomFloat", "Random Float in Range", "Math|Float",
             {In("Min", P::Float), In("Max", P::Float), Out("Result", P::Float)}, [](ScriptContext& c) {
                 const float lo = c.InFloat(0), hi = std::max(c.InFloat(0), c.InFloat(1));
                 c.Out(2, std::uniform_real_distribution<float>(lo, hi)(Rng()));
             }));

    // Math: int.
    const auto binaryI = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Math.") + id + "Int", title, "Math|Int", {In("A", P::Int), In("B", P::Int), Out("Result", P::Int)},
                 [fn](ScriptContext& c) { c.Out(2, static_cast<std::int32_t>(fn(c.InInt(0), c.InInt(1)))); }));
    };
    binaryI("Add", "+ (int)", [](std::int64_t a, std::int64_t b) { return a + b; });
    binaryI("Subtract", "- (int)", [](std::int64_t a, std::int64_t b) { return a - b; });
    binaryI("Multiply", "* (int)", [](std::int64_t a, std::int64_t b) { return a * b; });
    binaryI("Divide", "/ (int)", [](std::int64_t a, std::int64_t b) { return b != 0 ? a / b : 0; });
    binaryI("Mod", "% (int)", [](std::int64_t a, std::int64_t b) { return b != 0 ? a % b : 0; });
    add(Pure("Math.RandomInt", "Random Int in Range", "Math|Int", {In("Min", P::Int), In("Max", P::Int), Out("Result", P::Int)},
             [](ScriptContext& c) {
                 const std::int32_t lo = c.InInt(0), hi = std::max(c.InInt(0), c.InInt(1));
                 c.Out(2, std::uniform_int_distribution<std::int32_t>(lo, hi)(Rng()));
             }));

    // Comparison / logic.
    const auto compareF = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Compare.") + id + "Float", title, "Logic", {In("A", P::Float), In("B", P::Float), Out("Result", P::Bool)},
                 [fn](ScriptContext& c) { c.Out(2, static_cast<bool>(fn(c.InFloat(0), c.InFloat(1)))); }));
    };
    compareF("Less", "< (float)", [](float a, float b) { return a < b; });
    compareF("Greater", "> (float)", [](float a, float b) { return a > b; });
    compareF("LessEqual", "<= (float)", [](float a, float b) { return a <= b; });
    compareF("GreaterEqual", ">= (float)", [](float a, float b) { return a >= b; });
    compareF("Equal", "== (float)", [](float a, float b) { return std::abs(a - b) <= 1e-4f; });
    const auto compareI = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Compare.") + id + "Int", title, "Logic", {In("A", P::Int), In("B", P::Int), Out("Result", P::Bool)},
                 [fn](ScriptContext& c) { c.Out(2, static_cast<bool>(fn(c.InInt(0), c.InInt(1)))); }));
    };
    compareI("Less", "< (int)", [](std::int32_t a, std::int32_t b) { return a < b; });
    compareI("Greater", "> (int)", [](std::int32_t a, std::int32_t b) { return a > b; });
    compareI("Equal", "== (int)", [](std::int32_t a, std::int32_t b) { return a == b; });
    add(Pure("Compare.EqualEntity", "== (entity)", "Logic", {In("A", P::Entity), In("B", P::Entity), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InEntity(0) == c.InEntity(1)); }));
    const auto logic = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Logic.") + id, title, "Logic", {In("A", P::Bool), In("B", P::Bool), Out("Result", P::Bool)},
                 [fn](ScriptContext& c) { c.Out(2, static_cast<bool>(fn(c.InBool(0), c.InBool(1)))); }));
    };
    logic("And", "AND", [](bool a, bool b) { return a && b; });
    logic("Or", "OR", [](bool a, bool b) { return a || b; });
    logic("Xor", "XOR", [](bool a, bool b) { return a != b; });
    add(Pure("Logic.Not", "NOT", "Logic", {In("Value", P::Bool), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(1, !c.InBool(0)); }));

    // Vectors.
    add(Pure("Vector.Make", "Make Vector", "Math|Vector", {In("X", P::Float), In("Y", P::Float), In("Z", P::Float), Out("Vector", P::Vec3)},
             [](ScriptContext& c) { c.Out(3, glm::vec3(c.InFloat(0), c.InFloat(1), c.InFloat(2))); }));
    add(Pure("Vector.Break", "Break Vector", "Math|Vector",
             {In("Vector", P::Vec3), Out("X", P::Float), Out("Y", P::Float), Out("Z", P::Float)}, [](ScriptContext& c) {
                 const glm::vec3 v = c.InVec3(0);
                 c.Out(1, v.x);
                 c.Out(2, v.y);
                 c.Out(3, v.z);
             }));
    const auto binaryV = [&](const char* id, const char* title, auto fn) {
        add(Pure(std::string("Vector.") + id, title, "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Result", P::Vec3)},
                 [fn](ScriptContext& c) { c.Out(2, glm::vec3(fn(c.InVec3(0), c.InVec3(1)))); }));
    };
    binaryV("Add", "+ (vector)", [](glm::vec3 a, glm::vec3 b) { return a + b; });
    binaryV("Subtract", "- (vector)", [](glm::vec3 a, glm::vec3 b) { return a - b; });
    binaryV("Cross", "Cross", [](glm::vec3 a, glm::vec3 b) { return glm::cross(a, b); });
    add(Pure("Vector.Scale", "* (vector, float)", "Math|Vector", {In("Vector", P::Vec3), In("Scale", P::Float), Out("Result", P::Vec3)},
             [](ScriptContext& c) { c.Out(2, c.InVec3(0) * c.InFloat(1)); }));
    add(Pure("Vector.Dot", "Dot", "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(2, glm::dot(c.InVec3(0), c.InVec3(1))); }));
    add(Pure("Vector.Length", "Vector Length", "Math|Vector", {In("Vector", P::Vec3), Out("Length", P::Float)},
             [](ScriptContext& c) { c.Out(1, glm::length(c.InVec3(0))); }));
    add(Pure("Vector.Normalize", "Normalize", "Math|Vector", {In("Vector", P::Vec3), Out("Result", P::Vec3)}, [](ScriptContext& c) {
        const glm::vec3 v = c.InVec3(0);
        const float     l = glm::length(v);
        c.Out(1, l > 1e-8f ? v / l : glm::vec3(0.0f));
    }));
    add(Pure("Vector.Distance", "Distance", "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Distance", P::Float)},
             [](ScriptContext& c) { c.Out(2, glm::distance(c.InVec3(0), c.InVec3(1))); }));
    add(Pure("Vector.Lerp", "Lerp (vector)", "Math|Vector",
             {In("A", P::Vec3), In("B", P::Vec3), In("Alpha", P::Float), Out("Result", P::Vec3)},
             [](ScriptContext& c) { c.Out(3, glm::mix(c.InVec3(0), c.InVec3(1), c.InFloat(2))); }));

    // Conversion / strings.
    add(Pure("Convert.IntToFloat", "Int to Float", "Convert", {In("Value", P::Int), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(1, static_cast<float>(c.InInt(0))); }));
    add(Pure("Convert.FloatToInt", "Float to Int (truncate)", "Convert", {In("Value", P::Float), Out("Result", P::Int)},
             [](ScriptContext& c) { c.Out(1, c.InInt(0)); }));
    add(Pure("Convert.Round", "Round", "Convert", {In("Value", P::Float), Out("Result", P::Int)},
             [](ScriptContext& c) { c.Out(1, std::get<std::int32_t>(Convert(std::round(c.InFloat(0)), P::Int))); }));
    add(Pure("String.Append", "Append", "String", {In("A", P::String), In("B", P::String), Out("Result", P::String)},
             [](ScriptContext& c) { c.Out(2, c.InString(0) + c.InString(1)); }));
    add(Pure("String.FromFloat", "To String (float)", "String", {In("Value", P::Float), Out("Result", P::String)},
             [](ScriptContext& c) { c.Out(1, c.InString(0)); }));
    add(Pure("String.FromVector", "To String (vector)", "String", {In("Value", P::Vec3), Out("Result", P::String)},
             [](ScriptContext& c) { c.Out(1, c.InString(0)); }));
    add(Pure("String.FromEntity", "Get Display Name", "String", {In("Entity", P::Entity), Out("Result", P::String)},
             [](ScriptContext& c) {
                 const Entity e = c.InEntity(0);
                 c.Out(1, Alive(c, e) ? c.GetScene().GetRegistry().Get<Name>(e).value : std::string("none"));
             }));

    // Time / input.
    add(Pure("Time.GameTime", "Get Game Time", "Utilities", {Out("Seconds", P::Float)},
             [](ScriptContext& c) { c.Out(0, static_cast<float>(c.Time())); }, "Seconds since play started"));
    add(WithParam(Pure("Input.IsKeyDown", "Is Key Down", "Input", {Out("Down", P::Bool)},
                       [](ScriptContext& c) {
                           const Input* input = c.GetInput();
                           const int    key   = KeyFromName(c.Param());
                           c.Out(0, input && key >= 0 && input->IsKeyDown(key));
                       }),
                  ParamKind::Key, "Key", "Space"));
    add(Pure("Input.MoveAxis", "Get Move Input (WASD)", "Input", {Out("Axis", P::Vec3)}, [](ScriptContext& c) {
        const Input* in = c.GetInput();
        glm::vec3    v(0.0f);
        if (in) {
            v.x = (in->IsKeyDown('D') ? 1.0f : 0.0f) - (in->IsKeyDown('A') ? 1.0f : 0.0f);
            v.z = (in->IsKeyDown('S') ? 1.0f : 0.0f) - (in->IsKeyDown('W') ? 1.0f : 0.0f);
        }
        c.Out(0, v);
    }, "x = D - A, z = S - W (forward is -Z)"));

    // Entities.
    add(Pure("Entity.Self", "Self", "Entity", {Out("Self", P::Entity)}, [](ScriptContext& c) { c.Out(0, c.Self()); },
             "The entity this script belongs to"));
    add(Pure("Entity.FindByName", "Find Entity by Name", "Entity",
             {In("Name", P::String), Out("Entity", P::Entity), Out("Found", P::Bool)}, [](ScriptContext& c) {
                 const std::string name  = c.InString(0);
                 Entity            found = NullEntity;
                 c.GetScene().GetRegistry().ViewOf<Name>().Each([&](Entity e, Name& n) {
                     if (found == NullEntity && n.value == name)
                         found = e;
                 });
                 c.Out(1, found);
                 c.Out(2, found != NullEntity);
             }));
    add(Pure("Entity.IsValid", "Is Valid", "Entity", {In("Entity", P::Entity), Out("Valid", P::Bool)},
             [](ScriptContext& c) { c.Out(1, Alive(c, c.InEntity(0))); }));

    add(Action("Animation.Play", "Play Animation", "Animation", {In("Target", P::Entity)}, [](ScriptContext& c) {
        if (const auto entity = AnimatorTarget(c, 2))
            c.GetScene().GetRegistry().Get<Animator>(*entity).playing = true;
    }));
    add(Action("Animation.Stop", "Stop Animation", "Animation", {In("Target", P::Entity)}, [](ScriptContext& c) {
        if (const auto entity = AnimatorTarget(c, 2))
            c.GetScene().GetRegistry().Get<Animator>(*entity).playing = false;
    }));
    add(Action("Animation.SetClip", "Set Animation Clip", "Animation",
               {In("Target", P::Entity), In("Clip", P::Int)}, [](ScriptContext& c) {
                   if (const auto entity = AnimatorTarget(c, 2)) {
                       const std::int32_t clip = c.InInt(3);
                       if (clip < 0) {
                           c.Error("Animation clip index cannot be negative");
                           return;
                       }
                       Animator& animator = c.GetScene().GetRegistry().Get<Animator>(*entity);
                       animator.clipIndex = static_cast<std::uint32_t>(clip);
                       animator.sampledClip = ~std::uint32_t{0};
                       animator.timeSeconds = 0.0f;
                   }
               }));
    add(Action("Animation.SetSpeed", "Set Animation Speed", "Animation",
               {In("Target", P::Entity), In("Speed", P::Float)}, [](ScriptContext& c) {
                   if (const auto entity = AnimatorTarget(c, 2)) {
                       const float speed = c.InFloat(3);
                       if (!std::isfinite(speed) || speed < 0.0f) {
                           c.Error("Animation speed must be finite and non-negative");
                           return;
                       }
                       c.GetScene().GetRegistry().Get<Animator>(*entity).speed = speed;
                   }
               }));
    add(Action("Animation.SetLooping", "Set Animation Looping", "Animation",
               {In("Target", P::Entity), In("Loop", P::Bool)}, [](ScriptContext& c) {
                   if (const auto entity = AnimatorTarget(c, 2))
                       c.GetScene().GetRegistry().Get<Animator>(*entity).looping = c.InBool(3);
               }));
    add(Action("Animation.BlendTo", "Blend To Animation", "Animation",
               {In("Target", P::Entity), In("Clip", P::Int), In("Weight", P::Float)}, [](ScriptContext& c) {
                   if (const auto entity = AnimatorTarget(c, 2)) {
                       const std::int32_t clip = c.InInt(3);
                       const float weight = c.InFloat(4);
                       if (clip < 0 || !std::isfinite(weight)) {
                           c.Error("Blend clip index must be non-negative and weight finite");
                           return;
                       }
                       Animator& animator = c.GetScene().GetRegistry().Get<Animator>(*entity);
                       if (animator.blendClipIndex != static_cast<std::uint32_t>(clip)) {
                           animator.blendClipIndex = static_cast<std::uint32_t>(clip);
                           animator.sampledBlendClip = ~std::uint32_t{0};
                       }
                       animator.blendWeight = std::clamp(weight, 0.0f, 1.0f);
                   }
               }));
    // Animation graphs (AnimationController / AnimationSystem). Target: the controller's entity
    // or an ancestor of it (the first controller below is used).
    const auto animParam = [](ScriptContext& c, bool ok, const std::string& name) {
        if (!ok)
            c.Error("Unknown animation parameter '" + name + "'");
    };
    add(Action("Anim.SetFloat", "Set Anim Float", "Animation",
               {In("Target", P::Entity), In("Parameter", P::String), In("Value", P::Float)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       animParam(c, c.Animation()->SetFloat(*e, c.InString(3), c.InFloat(4)), c.InString(3));
               }, "Sets a Float parameter of the animation graph (e.g. Speed for a blend space)"));
    add(Action("Anim.SetBool", "Set Anim Bool", "Animation",
               {In("Target", P::Entity), In("Parameter", P::String), In("Value", P::Bool)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       animParam(c, c.Animation()->SetBool(*e, c.InString(3), c.InBool(4)), c.InString(3));
               }));
    add(Action("Anim.SetInt", "Set Anim Int", "Animation",
               {In("Target", P::Entity), In("Parameter", P::String), In("Value", P::Int)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       animParam(c, c.Animation()->SetInt(*e, c.InString(3), c.InInt(4)), c.InString(3));
               }));
    add(Action("Anim.SetTrigger", "Set Anim Trigger", "Animation", {In("Target", P::Entity), In("Parameter", P::String)},
               [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       animParam(c, c.Animation()->SetTrigger(*e, c.InString(3)), c.InString(3));
               }, "Sets a Trigger parameter; it stays set until a transition uses it"));
    add(Pure("Anim.GetParameter", "Get Anim Parameter", "Animation",
             {In("Target", P::Entity), In("Parameter", P::String), Out("Value", P::Float)}, [](ScriptContext& c) {
                 const auto e = ControllerTarget(c, 0);
                 c.Out(2, e ? c.Animation()->Parameter(*e, c.InString(1)).value_or(0.0f) : 0.0f);
             }));
    add(Pure("Anim.GetState", "Get Anim State", "Animation",
             {In("Target", P::Entity), In("Layer", P::String), Out("State", P::String), Out("Time", P::Float)},
             [](ScriptContext& c) {
                 const auto e = ControllerTarget(c, 0);
                 c.Out(2, e ? c.Animation()->CurrentState(*e, c.InString(1)) : std::string());
                 c.Out(3, e ? c.Animation()->StateTime(*e, c.InString(1)) : 0.0f);
             }, "Current state of a layer (empty Layer: the first) and its normalized time (1.5 = middle of the 2nd loop)"));
    add(Action("Anim.SetLayerWeight", "Set Anim Layer Weight", "Animation",
               {In("Target", P::Entity), In("Layer", P::String), In("Weight", P::Float)}, [](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2); e && !c.Animation()->SetLayerWeight(*e, c.InString(3), c.InFloat(4)))
                       c.Error("Unknown animation layer '" + c.InString(3) + "'");
               }));
    const auto ikGoal = [](ScriptContext& c, bool ok) {
        if (!ok)
            c.Error("Unknown IK goal '" + c.InString(3) + "'");
    };
    add(Action("Anim.SetIkTarget", "Set IK Target", "Animation",
               {In("Target", P::Entity), In("Goal", P::String), In("Location", P::Vec3)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       ikGoal(c, c.Animation()->SetIkTarget(*e, c.InString(3), c.InVec3(4)));
               }, "World position a Two Bone / Look At / FABRIK goal reaches for"));
    add(Action("Anim.SetIkTargetEntity", "Set IK Target Entity", "Animation",
               {In("Target", P::Entity), In("Goal", P::String), In("Follow", P::Entity)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       ikGoal(c, c.Animation()->SetIkTargetEntity(*e, c.InString(3), c.InEntity(4)));
               }, "The goal follows this entity's position every frame"));
    add(Action("Anim.ClearIkTarget", "Clear IK Target", "Animation", {In("Target", P::Entity), In("Goal", P::String)},
               [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       ikGoal(c, c.Animation()->ClearIkTarget(*e, c.InString(3)));
               }));
    add(WithDefaults(Action("Anim.SetIkWeight", "Set IK Weight", "Animation",
                            {In("Target", P::Entity), In("Goal", P::String), In("Weight", P::Float)}, [=](ScriptContext& c) {
                                if (const auto e = ControllerTarget(c, 2))
                                    ikGoal(c, c.Animation()->SetIkWeight(*e, c.InString(3), c.InFloat(4)));
                            }),
                     {{"Weight", 1.0f}}));
    add(Action("Anim.SetIkEnabled", "Set IK Enabled", "Animation",
               {In("Target", P::Entity), In("Goal", P::String), In("Enabled", P::Bool)}, [=](ScriptContext& c) {
                   if (const auto e = ControllerTarget(c, 2))
                       ikGoal(c, c.Animation()->SetIkEnabled(*e, c.InString(3), c.InBool(4)));
               }));
    // Morph targets by name on every mesh below the target (the target itself included).
    const auto morphOf = [](ScriptContext& c, Entity mesh) -> const MeshMorph* {
        AssetManager* assets = c.Assets();
        const Model*  model  = assets ? assets->Get(c.GetScene().GetRegistry().Get<MeshRenderer>(mesh).model) : nullptr;
        const std::uint32_t index = c.GetScene().GetRegistry().Get<MeshRenderer>(mesh).meshIndex;
        return model && index < model->meshes.size() ? &model->meshes[index].morph : nullptr;
    };
    add(Action("Morph.SetWeight", "Set Morph Weight", "Animation",
               {In("Target", P::Entity), In("Morph Target", P::String), In("Weight", P::Float)}, [=](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (!e)
                       return;
                   const std::string name   = c.InString(3);
                   const float       weight = c.InFloat(4);
                   Registry&         reg    = c.GetScene().GetRegistry();
                   std::uint32_t     found  = 0;
                   ForEachMeshBelow(c, *e, [&](Entity mesh) {
                       const MeshMorph* morph = morphOf(c, mesh);
                       if (!morph)
                           return;
                       const auto it = std::ranges::find(morph->targetNames, name);
                       if (it == morph->targetNames.end())
                           return;
                       MorphWeights* weights = reg.TryGet<MorphWeights>(mesh);
                       if (!weights)
                           weights = &reg.Emplace<MorphWeights>(mesh, MorphWeights{.weights = morph->defaultWeights});
                       if (weights->weights.size() < morph->TargetCount())
                           weights->weights.resize(morph->TargetCount(), 0.0f);
                       weights->weights[static_cast<std::size_t>(it - morph->targetNames.begin())] =
                           std::isfinite(weight) ? weight : 0.0f;
                       ++found;
                   });
                   if (found == 0)
                       c.Error("No mesh with the morph target '" + name + "'");
               }, "Weight of a morph target (blend shape) by name on the meshes below the target; clips that animate it override it"));
    add(Pure("Morph.GetWeight", "Get Morph Weight", "Animation",
             {In("Target", P::Entity), In("Morph Target", P::String), Out("Weight", P::Float), Out("Found", P::Bool)},
             [=](ScriptContext& c) {
                 float value = 0.0f;
                 bool  found = false;
                 if (const auto e = Target(c, 0))
                     ForEachMeshBelow(c, *e, [&](Entity mesh) {
                         const MeshMorph* morph = found ? nullptr : morphOf(c, mesh);
                         if (!morph)
                             return;
                         const auto it = std::ranges::find(morph->targetNames, c.InString(1));
                         if (it == morph->targetNames.end())
                             return;
                         const auto  t       = static_cast<std::size_t>(it - morph->targetNames.begin());
                         const auto* weights = c.GetScene().GetRegistry().TryGet<MorphWeights>(mesh);
                         value = weights && t < weights->weights.size() ? weights->weights[t] : morph->defaultWeights[t];
                         found = true;
                     });
                 c.Out(2, value);
                 c.Out(3, found);
             }));
    add(Action("Animation.SetRootMotion", "Set Root Motion", "Animation",
               {In("Target", P::Entity), In("Enabled", P::Bool)}, [](ScriptContext& c) {
                   if (const auto entity = AnimatorTarget(c, 2))
                       c.GetScene().GetRegistry().Get<Animator>(*entity).applyRootMotion = c.InBool(3);
               }));
    add(Pure("Animation.IsPlaying", "Is Animation Playing", "Animation",
             {In("Target", P::Entity), Out("Playing", P::Bool)}, [](ScriptContext& c) {
                 const Entity entity = c.InEntity(0);
                 const Registry& registry = c.GetScene().GetRegistry();
                 c.Out(1, Alive(c, entity) && registry.Has<Animator>(entity) && registry.Get<Animator>(entity).playing);
             }));

    add(Pure("Entity.GetPosition", "Get World Position", "Transform", {In("Target", P::Entity), Out("Position", P::Vec3)},
             [](ScriptContext& c) {
                 if (const auto e = Target(c, 0))
                     c.Out(1, glm::vec3(World(c, *e)[3]));
             }));
    add(Pure("Entity.GetRotation", "Get World Rotation", "Transform", {In("Target", P::Entity), Out("Rotation", P::Vec3)},
             [](ScriptContext& c) {
                 if (const auto e = Target(c, 0))
                     c.Out(1, ToEulerDegrees(RotationOf(World(c, *e))));
             }, "Euler angles in degrees (X, Y, Z)"));
    add(Pure("Entity.GetScale", "Get Scale", "Transform", {In("Target", P::Entity), Out("Scale", P::Vec3)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 0))
            c.Out(1, c.GetScene().GetTransform(*e).scale);
    }, "Local scale"));
    add(Pure("Entity.GetForward", "Get Forward Vector", "Transform", {In("Target", P::Entity), Out("Forward", P::Vec3)},
             [](ScriptContext& c) {
                 if (const auto e = Target(c, 0))
                     c.Out(1, glm::normalize(-glm::vec3(World(c, *e)[2])));
             }, "World -Z of the entity"));
    add(Action("Entity.SetPosition", "Set World Position", "Transform", {In("Target", P::Entity), In("Position", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2))
                       SetWorldPosition(c, *e, c.InVec3(3));
               }));
    add(Action("Entity.AddOffset", "Add World Offset", "Transform", {In("Target", P::Entity), In("Offset", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2))
                       SetWorldPosition(c, *e, glm::vec3(World(c, *e)[3]) + c.InVec3(3));
               }));
    add(Action("Entity.SetRotation", "Set World Rotation", "Transform", {In("Target", P::Entity), In("Rotation", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2))
                       SetWorldRotation(c, *e, FromEulerDegrees(c.InVec3(3)));
               }, "Euler angles in degrees"));
    add(Action("Entity.AddRotation", "Add World Rotation", "Transform", {In("Target", P::Entity), In("Degrees", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2))
                       SetWorldRotation(c, *e, glm::normalize(FromEulerDegrees(c.InVec3(3)) * RotationOf(World(c, *e))));
               }, "Rotates by Euler angles in degrees (world axes)"));
    add(Action("Entity.SetScale", "Set Scale", "Transform", {In("Target", P::Entity), In("Scale", P::Vec3)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2))
            SetLocalScale(c, *e, c.InVec3(3));
    }, "Local scale"));
    add(Action("Entity.Destroy", "Destroy Entity", "Entity", {In("Target", P::Entity)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2))
            c.Destroy(*e);
    }, "Destroys the entity and its children (their scripts get End Play first)"));
    add(Action("Entity.SpawnEmpty", "Spawn Entity", "Entity",
               {In("Location", P::Vec3), In("Name", P::String), In("Parent", P::Entity), Out("Spawned", P::Entity)},
               [](ScriptContext& c) {
                   Scene&       scene  = c.GetScene();
                   const Entity parent = c.Connected(4) ? c.InEntity(4) : NullEntity; // unconnected: a root
                   if (parent != NullEntity && !Alive(c, parent)) {
                       c.Error("Parent is not a valid entity");
                       return;
                   }
                   const std::string name = c.InString(3);
                   const Entity      e    = scene.CreateEntity(name.empty() ? std::string("Entity") : name, parent);
                   SetWorldPosition(c, e, c.InVec3(2));
                   c.Out(5, e);
               }, "Creates an empty entity at a world location (optionally under a parent); add components with other nodes"));
    add(WithParam(WithDefaults(Action("Entity.SpawnPrimitive", "Spawn Primitive", "Entity",
                         {In("Location", P::Vec3), In("Size", P::Float), In("Simulate Physics", P::Bool), In("Name", P::String),
                          Out("Spawned", P::Entity)},
                         [](ScriptContext& c) {
                             AssetManager* assets = c.Assets();
                             if (!assets) {
                                 c.Error("No asset manager");
                                 return;
                             }
                             const PrimitiveShape shape = PrimitiveShapeFromString(c.Param()).value_or(PrimitiveShape::Box);
                             const float          size  = std::max(c.InFloat(3), 0.01f);
                             const ModelHandle model = assets->CreatePrimitive({.shape = shape, .size = size});
                             c.KeepModel(model.index, model.generation);
                             Scene&            scene = c.GetScene();
                             const std::string name  = c.InString(5);
                             const Entity e = scene.CreateEntity(name.empty() ? std::string(ToString(shape)) : name);
                             if (const glm::vec3 location = c.InVec3(2); FiniteInput(c, location))
                                 scene.EditTransform(e).position = location;
                             Registry& r = scene.GetRegistry();
                             r.Emplace<MeshRenderer>(e, MeshRenderer{.model = model, .meshIndex = 0});
                             if (c.InBool(4)) {
                                 const float h = size * 0.5f;
                                 Collider    collider;
                                 switch (shape) {
                                 case PrimitiveShape::Box: collider.halfExtents = glm::vec3(h); break;
                                 case PrimitiveShape::Plane:
                                     collider.halfExtents = {h, 0.01f, h};
                                     break;
                                 case PrimitiveShape::Sphere:
                                     collider.shape  = ColliderShape::Sphere;
                                     collider.radius = h;
                                     break;
                                 case PrimitiveShape::Capsule:
                                     collider.shape      = ColliderShape::Capsule;
                                     collider.radius     = h;
                                     collider.halfHeight = h;
                                     break;
                                 }
                                 r.Emplace<Collider>(e, collider);
                                 r.Emplace<RigidBody>(e, RigidBody{.type = shape == PrimitiveShape::Plane ? BodyType::Static
                                                                                                          : BodyType::Dynamic});
                             }
                             c.Out(6, e);
                         }, "Creates a primitive entity (optionally a dynamic body); removed when play stops"),
                               {{"Size", 0.5f}, {"Simulate Physics", true}}),
                  ParamKind::Choice, "Shape", "box", {"box", "sphere", "capsule", "plane"}));
    add(Action("Entity.SpawnPrefab", "Spawn Prefab", "Entity",
               {In("Prefab", P::String), In("Location", P::Vec3), In("Rotation", P::Vec3), Out("Spawned", P::Entity)},
               [](ScriptContext& c) {
                   const std::string file = c.InString(2);
                   if (file.empty()) {
                       c.Error("No prefab file");
                       return;
                   }
                   Transform t;
                   t.position = c.InVec3(3);
                   t.rotation = FromEulerDegrees(c.InVec3(4));
                   std::vector<ModelHandle> models;
                   try {
                       const Entity e = InstantiatePrefab(c.GetScene(), c.Assets(), file, NullEntity, t, models);
                       c.Out(5, e);
                       c.Construct(e); // like placed ones: before their BeginPlay
                   } catch (const std::exception& ex) {
                       c.Error(ex.what());
                   }
                   for (ModelHandle h : models)
                       c.KeepModel(h.index, h.generation);
               }, "Instantiates a .uprefab (path relative to the project) at a world location (Euler degrees); "
                  "construction scripts run now, BeginPlay on the next frame"));

    // Physics.
    add(Action("Physics.AddImpulse", "Add Impulse", "Physics", {In("Target", P::Entity), In("Impulse", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Physics())
                       if (const glm::vec3 impulse = c.InVec3(3); FiniteInput(c, impulse))
                           c.Physics()->AddImpulse(*e, impulse);
               }, "Dynamic bodies (kg*m/s)"));
    add(Action("Physics.SetVelocity", "Set Linear Velocity", "Physics", {In("Target", P::Entity), In("Velocity", P::Vec3)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Physics())
                       if (const glm::vec3 velocity = c.InVec3(3); FiniteInput(c, velocity))
                           c.Physics()->SetLinearVelocity(*e, velocity);
               }));
    add(Pure("Physics.GetVelocity", "Get Linear Velocity", "Physics", {In("Target", P::Entity), Out("Velocity", P::Vec3)},
             [](ScriptContext& c) {
                 if (const auto e = Target(c, 0); e && c.Physics())
                     c.Out(1, c.Physics()->LinearVelocity(*e));
             }));
    add(WithDefaults(Action("Physics.Raycast", "Raycast", "Physics",
               {In("Start", P::Vec3), In("Direction", P::Vec3), In("Distance", P::Float), In("Ignore", P::Entity),
                Out("Hit", P::Bool), Out("Hit Entity", P::Entity), Out("Hit Point", P::Vec3), Out("Hit Normal", P::Vec3),
                Out("Surface", P::String)},
               [](ScriptContext& c) {
                   const float distance = c.InFloat(4);
                   std::optional<PhysicsHit> hit;
                   if (c.Physics())
                       hit = c.Physics()->Raycast(c.InVec3(2), c.InVec3(3), distance, c.Connected(5) ? c.InEntity(5) : c.Self());
                   c.Out(6, hit.has_value());
                   c.Out(7, hit ? hit->entity : NullEntity);
                   c.Out(8, hit ? hit->point : glm::vec3(0.0f));
                   c.Out(9, hit ? hit->normal : glm::vec3(0.0f));
                   c.Out(10, hit ? hit->surface : std::string());
               }, "Closest body hit (Ignore: self when unconnected); Surface: its physics material"),
                     {{"Direction", glm::vec3(0.0f, -1.0f, 0.0f)}, {"Distance", 1000.0f}}));
    add(Action("Physics.CharacterInput", "Set Character Input", "Physics",
               {In("Target", P::Entity), In("Move", P::Vec3), In("Jump", P::Bool)}, [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Physics())
                       if (const glm::vec3 move = c.InVec3(3); FiniteInput(c, move))
                           c.Physics()->SetCharacterInput(*e, move, c.InBool(4));
               }, "Character Controller: horizontal velocity (m/s) and jump"));
    add(Action("Physics.CharacterCrouch", "Set Character Crouch", "Physics", {In("Target", P::Entity), In("Crouch", P::Bool)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Physics())
                       c.Physics()->SetCharacterCrouch(*e, c.InBool(3));
               }, "Crouch, or stand up as soon as there is room above"));
    add(Action("Physics.CharacterYaw", "Set Character Yaw", "Physics", {In("Target", P::Entity), In("Yaw", P::Float)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Physics())
                       c.Physics()->SetCharacterYaw(*e, glm::radians(c.InFloat(3)));
               }, "Heading in degrees (0: looking along -Z) for the Script rotation mode; turns at the turn speed"));
    add(Pure("Physics.CharacterState", "Get Character State", "Physics",
             {In("Target", P::Entity), Out("On Ground", P::Bool), Out("Ground", P::String), Out("Velocity", P::Vec3),
              Out("Ground Velocity", P::Vec3), Out("Ground Entity", P::Entity), Out("Crouching", P::Bool), Out("Yaw", P::Float)},
             [](ScriptContext& c) {
                 const auto e = Target(c, 0);
                 const std::optional<CharacterState> state = e && c.Physics() ? c.Physics()->GetCharacterState(*e) : std::nullopt;
                 static constexpr const char* kGround[] = {"OnGround", "OnSteepGround", "NotSupported", "InAir"};
                 c.Out(1, state && state->onGround);
                 c.Out(2, std::string(state ? kGround[static_cast<int>(state->ground)] : "None"));
                 c.Out(3, state ? state->velocity : glm::vec3(0.0f));
                 c.Out(4, state ? state->groundVelocity : glm::vec3(0.0f));
                 c.Out(5, state ? state->groundEntity : NullEntity);
                 c.Out(6, state && state->crouching);
                 c.Out(7, state ? glm::degrees(state->yaw) : 0.0f);
             }, "Ground: OnGround, OnSteepGround, NotSupported, InAir (None: no character)"));

    // Joints and ragdolls (edit the components; the physics follows on its next step).
    const auto jointOf = [](ScriptContext& c, int pin) -> Joint* {
        const auto e = Target(c, pin);
        Joint* joint = e ? c.GetScene().GetRegistry().TryGet<Joint>(*e) : nullptr;
        if (e && !joint)
            c.Error("Target has no Joint");
        return joint;
    };
    add(Action("Joint.SetEnabled", "Set Joint Enabled", "Physics", {In("Target", P::Entity), In("Enabled", P::Bool)},
               [jointOf](ScriptContext& c) {
                   if (Joint* joint = jointOf(c, 2))
                       joint->enabled = c.InBool(3);
               }, "Removes / restores a joint (also re-enables a broken one)"));
    add(Action("Joint.Connect", "Connect Joint", "Physics", {In("Target", P::Entity), In("Other", P::Entity)},
               [jointOf](ScriptContext& c) {
                   Joint* joint = jointOf(c, 2);
                   if (!joint)
                       return;
                   const Entity    other    = c.InEntity(3);
                   const Registry& registry = c.GetScene().GetRegistry();
                   joint->connectedBody = other != NullEntity && registry.Valid(other) ? registry.Get<Uuid>(other).value : 0;
               }, "Joins the target's joint to another body (unconnected / none: the world), from the current poses"));
    add(WithParam(WithDefaults(Action("Joint.SetMotor", "Set Joint Motor", "Physics",
                                      {In("Target", P::Entity), In("Value", P::Float), In("Max Force", P::Float)},
                                      [jointOf](ScriptContext& c) {
                                          Joint* joint = jointOf(c, 2);
                                          if (!joint)
                                              return;
                                          const std::string& mode = c.Param();
                                          joint->motor.mode = mode == "velocity" ? JointMotorMode::Velocity
                                                              : mode == "position" ? JointMotorMode::Position
                                                                                   : JointMotorMode::Off;
                                          // Angles in degrees for hinges and twists, metres for sliders.
                                          const bool angular = joint->type != JointType::Slider;
                                          joint->motor.target   = angular ? glm::radians(c.InFloat(3)) : c.InFloat(3);
                                          joint->motor.maxForce = std::max(c.InFloat(4), 0.0f);
                                      }, "Hinge / swing-twist: angle (deg) or speed (deg/s); slider: position (m) or speed (m/s)"),
                               {{"Max Force", 1000.0f}}),
                  ParamKind::Choice, "Mode", "velocity", {"off", "velocity", "position"}));
    add(Pure("Joint.GetState", "Get Joint State", "Physics",
             {In("Target", P::Entity), Out("Active", P::Bool), Out("Angle", P::Float), Out("Position", P::Float),
              Out("Force", P::Float), Out("Torque", P::Float)},
             [](ScriptContext& c) {
                 const auto       e     = Target(c, 0);
                 const JointState state = e && c.Physics() ? c.Physics()->GetJointState(*e) : JointState{};
                 c.Out(1, state.active);
                 c.Out(2, glm::degrees(state.angle));
                 c.Out(3, state.position);
                 c.Out(4, glm::length(state.force));
                 c.Out(5, glm::length(state.torque));
             }, "Hinge angle (deg), slider / distance position (m), last step's force (N) and torque (N*m)"));
    add(WithDefaults(Action("Ragdoll.Create", "Create Ragdoll", "Physics",
                            {In("Target", P::Entity), In("Mass", P::Float), Out("Bones", P::Int)},
                            [](ScriptContext& c) {
                                const auto e = Target(c, 2);
                                std::size_t bones = 0;
                                if (e && c.Assets())
                                    if (const auto* instance = c.GetScene().GetRegistry().TryGet<ModelInstance>(*e))
                                        if (const Model* model = c.Assets()->Get(instance->model))
                                            bones = CreateRagdoll(c.GetScene(), *e, *model, {.mass = std::max(c.InFloat(3), 0.01f)});
                                if (e && bones == 0)
                                    c.Error("Target is not a ready, skinned model instance");
                                c.Out(4, static_cast<std::int32_t>(bones));
                            }, "Bodies + joints for the skeleton of a model instance (kinematic until simulated)"),
                     {{"Mass", 70.0f}}));
    add(Action("Ragdoll.SetSimulating", "Set Ragdoll Simulating", "Physics", {In("Target", P::Entity), In("Simulate", P::Bool)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (e && !c.GetScene().GetRegistry().Has<Ragdoll>(*e))
                       return c.Error("Target has no Ragdoll");
                   if (e)
                       SetRagdollSimulating(c.GetScene(), *e, c.InBool(3));
               }, "Simulate: the bones fall (the animation pauses); off: they follow the animation again"));
    add(Pure("Ragdoll.IsSimulating", "Is Ragdoll Simulating", "Physics", {In("Target", P::Entity), Out("Simulating", P::Bool)},
             [](ScriptContext& c) {
                 const auto     e       = Target(c, 0);
                 const Ragdoll* ragdoll = e ? c.GetScene().GetRegistry().TryGet<Ragdoll>(*e) : nullptr;
                 c.Out(1, ragdoll && ragdoll->simulate);
             }));

    // Lights.
    add(Action("Light.SetColor", "Set Light Color", "Light", {In("Target", P::Entity), In("Color", P::Vec3)}, [](ScriptContext& c) {
        const auto e = Target(c, 2);
        if (Light* light = e ? c.GetScene().GetRegistry().TryGet<Light>(*e) : nullptr) {
            light->color = glm::max(c.InVec3(3), glm::vec3(0.0f));
            c.GetScene().MarkChanged(*e);
        } else if (e) {
            c.Error("Target has no Light");
        }
    }));
    add(Action("Light.SetIntensity", "Set Light Intensity", "Light", {In("Target", P::Entity), In("Intensity", P::Float)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (Light* light = e ? c.GetScene().GetRegistry().TryGet<Light>(*e) : nullptr) {
                       light->intensity = std::max(c.InFloat(3), 0.0f);
                       c.GetScene().MarkChanged(*e);
                   } else if (e) {
                       c.Error("Target has no Light");
                   }
               }));
    add(Pure("Light.GetIntensity", "Get Light Intensity", "Light", {In("Target", P::Entity), Out("Intensity", P::Float)},
             [](ScriptContext& c) {
                 const auto e = Target(c, 0);
                 if (const Light* light = e ? c.GetScene().GetRegistry().TryGet<Light>(*e) : nullptr)
                     c.Out(1, light->intensity);
             }));

    // Audio. Sound paths: absolute or relative to the working directory (the project root); a sound
    // cue (.ucue) works wherever a sound does.
    const auto busParam = [](NodeDesc desc, const char* fallback) {
        return WithParam(std::move(desc), ParamKind::Choice, "Bus", fallback, {"world", "music", "ui", "ambient"});
    };
    const auto bus = [](ScriptContext& c, AudioBus fallback) { return AudioBusFromString(c.Param()).value_or(fallback); };
    add(busParam(WithDefaults(Action("Audio.PlaySound", "Play Sound 2D", "Audio", {In("Sound", P::String), In("Volume", P::Float)},
                                     [bus](ScriptContext& c) {
                                         if (!c.Audio())
                                             return c.Error("No audio system");
                                         if (!c.Audio()->Play2D(c.InString(2), c.InFloat(3), bus(c, AudioBus::Ui)))
                                             c.Error("Cannot play '" + c.InString(2) + "'");
                                     }, "Non-positional one-shot (UI, music stingers)"),
                              {{"Volume", 1.0f}}),
                 "ui"));
    add(busParam(WithDefaults(Action("Audio.PlaySoundAt", "Play Sound at Location", "Audio",
                                     {In("Sound", P::String), In("Location", P::Vec3), In("Volume", P::Float), In("Pitch", P::Float)},
                                     [bus](ScriptContext& c) {
                                         if (!c.Audio())
                                             return c.Error("No audio system");
                                         if (!c.Audio()->PlayAt(c.InString(2), c.InVec3(3), c.InFloat(4), c.InFloat(5), bus(c, AudioBus::World)))
                                             c.Error("Cannot play '" + c.InString(2) + "'");
                                     }, "3D one-shot at a point (impacts, footsteps)"),
                              {{"Volume", 1.0f}, {"Pitch", 1.0f}}),
                 "world"));
    add(Action("Audio.Play", "Play Audio Source", "Audio", {In("Target", P::Entity)}, [](ScriptContext& c) {
        const auto e = Target(c, 2);
        if (!e || !c.Audio())
            return;
        if (!c.GetScene().GetRegistry().Has<AudioSource>(*e))
            return c.Error("Target has no Audio Source");
        c.Audio()->Play(*e);
    }, "(Re)starts the entity's Audio Source"));
    add(Action("Audio.Stop", "Stop Audio Source", "Audio", {In("Target", P::Entity), In("Fade Out", P::Float)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Audio())
                       c.Audio()->Stop(*e, std::max(c.InFloat(3), 0.0f));
               }, "Fade Out in seconds"));
    add(Pure("Audio.IsPlaying", "Is Audio Playing", "Audio", {In("Target", P::Entity), Out("Playing", P::Bool)},
             [](ScriptContext& c) {
                 const auto e = Target(c, 0);
                 c.Out(1, e && c.Audio() && c.Audio()->IsPlaying(*e));
             }));
    add(Action("Audio.SetVolume", "Set Audio Volume", "Audio", {In("Target", P::Entity), In("Volume", P::Float)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (AudioSource* a = e ? c.GetScene().GetRegistry().TryGet<AudioSource>(*e) : nullptr)
                       a->volume = std::max(c.InFloat(3), 0.0f);
                   else if (e)
                       c.Error("Target has no Audio Source");
               }, "Audio Source volume (applied smoothly while playing)"));
    add(Action("Audio.SetPitch", "Set Audio Pitch", "Audio", {In("Target", P::Entity), In("Pitch", P::Float)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (AudioSource* a = e ? c.GetScene().GetRegistry().TryGet<AudioSource>(*e) : nullptr)
                       a->pitch = std::clamp(c.InFloat(3), 0.01f, 16.0f);
                   else if (e)
                       c.Error("Target has no Audio Source");
               }, "Playback rate: 2 = one octave up"));
    add(busParam(WithDefaults(Action("Audio.SetBusVolume", "Set Bus Volume", "Audio", {In("Volume", P::Float)},
                                     [bus](ScriptContext& c) {
                                         if (c.Audio())
                                             c.Audio()->Engine().SetBusVolume(bus(c, AudioBus::Music), std::max(c.InFloat(2), 0.0f));
                                     }, "Mixer bus volume until play stops (options menus, ducking)"),
                              {{"Volume", 1.0f}}),
                 "music"));
    add(WithDefaults(Action("Audio.ActivateSnapshot", "Activate Audio Snapshot", "Audio",
                            {In("Snapshot", P::String), In("Fade", P::Float)},
                            [](ScriptContext& c) {
                                if (!c.Audio())
                                    return c.Error("No audio system");
                                if (!c.Audio()->ActivateSnapshot(c.InString(2), c.InFloat(3)))
                                    c.Error("No audio snapshot '" + c.InString(2) + "' (Project Settings > Audio)");
                            }, "Fades a project mix snapshot in (Fade < 0: the snapshot's own fade time)"),
                     {{"Fade", -1.0f}}));
    add(WithDefaults(Action("Audio.DeactivateSnapshot", "Deactivate Audio Snapshot", "Audio",
                            {In("Snapshot", P::String), In("Fade", P::Float)},
                            [](ScriptContext& c) {
                                if (c.Audio())
                                    c.Audio()->DeactivateSnapshot(c.InString(2), c.InFloat(3));
                            }, "Fades a snapshot out (Fade < 0: the snapshot's own fade time)"),
                     {{"Fade", -1.0f}}));
    add(Pure("Audio.SnapshotWeight", "Get Audio Snapshot Weight", "Audio", {In("Snapshot", P::String), Out("Weight", P::Float)},
             [](ScriptContext& c) { c.Out(1, c.Audio() ? c.Audio()->SnapshotWeight(c.InString(0)) : 0.0f); }));

    // Particles. Effect paths: absolute or relative to the working directory (the project root).
    add(WithDefaults(Action("Particles.SpawnAt", "Spawn Emitter at Location", "Particles",
                            {In("Effect", P::String), In("Location", P::Vec3), In("Rotation", P::Vec3), In("Scale", P::Float),
                             Out("Handle", P::Int)},
                            [](ScriptContext& c) {
                                if (!c.Particles())
                                    return c.Error("No particle system");
                                const glm::quat rotation(glm::radians(c.InVec3(4)));
                                const std::uint32_t id = c.Particles()->SpawnAt(c.InString(2), c.InVec3(3), rotation, c.InFloat(5));
                                if (id == 0)
                                    c.Error("Cannot load particle effect '" + c.InString(2) + "'");
                                c.Out(6, static_cast<std::int32_t>(id));
                            }, "Fire-and-forget effect (removed once finished). Rotation in degrees."),
                     {{"Scale", 1.0f}}));
    add(Action("Particles.StopSpawned", "Stop Spawned Emitter", "Particles", {In("Handle", P::Int), In("Immediate", P::Bool)},
               [](ScriptContext& c) {
                   if (c.Particles())
                       c.Particles()->StopOneShot(static_cast<std::uint32_t>(std::max(c.InInt(2), 0)), c.InBool(3));
               }, "Stops a looping effect from Spawn Emitter at Location"));
    add(Action("Particles.Play", "Play Particles", "Particles", {In("Target", P::Entity)}, [](ScriptContext& c) {
        const auto e = Target(c, 2);
        if (!e || !c.Particles())
            return c.Error("No particle system");
        if (!c.GetScene().GetRegistry().Has<ParticleSystem>(*e))
            return c.Error("Target has no Particle System");
        c.Particles()->Play(*e);
    }, "(Re)starts the entity's Particle System"));
    add(Action("Particles.Stop", "Stop Particles", "Particles", {In("Target", P::Entity), In("Immediate", P::Bool)},
               [](ScriptContext& c) {
                   if (const auto e = Target(c, 2); e && c.Particles())
                       c.Particles()->Stop(*e, c.InBool(3));
               }, "Stops spawning (Immediate: removes the particles too)"));
    add(Pure("Particles.IsActive", "Is Particles Active", "Particles", {In("Target", P::Entity), Out("Active", P::Bool), Out("Count", P::Int)},
             [](ScriptContext& c) {
                 const auto e = Target(c, 0);
                 c.Out(1, e && c.Particles() && c.Particles()->IsActive(*e));
                 c.Out(2, e && c.Particles() ? static_cast<std::int32_t>(c.Particles()->ParticleCount(*e)) : 0);
             }));
    add(WithParam(Action("Particles.SetScale", "Set Particle Scale", "Particles", {In("Target", P::Entity), In("Scale", P::Float)},
                         [](ScriptContext& c) {
                             const auto e = Target(c, 2);
                             ParticleSystem* p = e ? c.GetScene().GetRegistry().TryGet<ParticleSystem>(*e) : nullptr;
                             if (!p)
                                 return c.Error("Target has no Particle System");
                             const float value = std::max(c.InFloat(3), 0.0f);
                             const std::string& which = c.Param();
                             (which == "size" ? p->sizeScale : which == "velocity" ? p->velocityScale
                                                : which == "lifetime"             ? p->lifetimeScale
                                                : which == "speed"                ? p->speed
                                                                                  : p->spawnScale) = value;
                         }, "Live multiplier of the running effect"),
                  ParamKind::Choice, "Scale", "spawn", {"spawn", "size", "velocity", "lifetime", "speed"}));
    add(WithDefaults(Action("Particles.SetTint", "Set Particle Tint", "Particles",
                            {In("Target", P::Entity), In("Color", P::Vec3), In("Alpha", P::Float)},
                            [](ScriptContext& c) {
                                const auto e = Target(c, 2);
                                ParticleSystem* p = e ? c.GetScene().GetRegistry().TryGet<ParticleSystem>(*e) : nullptr;
                                if (!p)
                                    return c.Error("Target has no Particle System");
                                p->tint = glm::vec4(glm::max(c.InVec3(3), glm::vec3(0.0f)), std::max(c.InFloat(4), 0.0f));
                            }, "Multiplies every particle's color (HDR: > 1 glows)"),
                     {{"Color", glm::vec3(1.0f)}, {"Alpha", 1.0f}}));

    // Decals. Texture paths: absolute or relative to the working directory (the project root).
    add(WithDefaults(Action("Decal.SpawnAt", "Spawn Decal at Location", "Rendering",
                            {In("Texture", P::String), In("Location", P::Vec3), In("Normal", P::Vec3), In("Size", P::Float),
                             In("Angle", P::Float), In("Lifetime", P::Float), In("Color", P::Vec3), Out("Spawned", P::Entity)},
                            [](ScriptContext& c) {
                                glm::vec3 normal = c.InVec3(4);
                                if (!(glm::dot(normal, normal) > 1e-8f))
                                    return c.Error("Normal must not be zero");
                                normal = glm::normalize(normal);
                                Scene&       scene = c.GetScene();
                                const Entity e     = scene.CreateEntity("Decal");
                                Transform&   t     = scene.EditTransform(e);
                                if (const glm::vec3 location = c.InVec3(3); FiniteInput(c, location))
                                    t.position = location;
                                // Decal -Z projects into the surface: +Z along the normal, then spun around it.
                                const glm::vec3 up = std::abs(normal.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                                const glm::vec3 x  = glm::normalize(glm::cross(up, normal));
                                const glm::mat3 basis(x, glm::cross(normal, x), normal);
                                t.rotation = glm::angleAxis(glm::radians(c.InFloat(6)), normal) * glm::quat_cast(basis);
                                const float size = std::max(c.InFloat(5), 0.01f);
                                std::string texture = c.InString(2);
                                if (!texture.empty())
                                    texture = PathToUtf8(std::filesystem::absolute(PathFromUtf8(texture)).lexically_normal());
                                scene.GetRegistry().Emplace<Decal>(e, Decal{.halfExtents = {0.5f * size, 0.5f * size, std::max(0.25f * size, 0.05f)},
                                                                            .albedo      = std::move(texture),
                                                                            .color       = glm::vec4(glm::max(c.InVec3(8), glm::vec3(0.0f)), 1.0f),
                                                                            .lifetime    = std::max(c.InFloat(7), 0.0f)});
                                c.Out(9, e);
                            }, "Projects a texture onto the surface (Normal: away from it). Lifetime 0 = forever, "
                               "else it fades out and is destroyed. Angle in degrees."),
                     {{"Normal", glm::vec3(0.0f, 1.0f, 0.0f)}, {"Size", 1.0f}, {"Lifetime", 10.0f}, {"Color", glm::vec3(1.0f)}}));

    // Materials (MaterialOverrides on every mesh of the target's hierarchy). Parameters reach
    // node-graph materials (.umat / .uminst) only; glTF materials have none.
    add(WithDefaults(Action("Material.SetScalar", "Set Material Scalar Parameter", "Rendering",
                            {In("Target", P::Entity), In("Name", P::String), In("Value", P::Float), In("Submesh", P::Int)},
                            [](ScriptContext& c) {
                                if (const auto e = Target(c, 2))
                                    SetMaterialParameter(c, *e, c.InString(3), glm::vec4(c.InFloat(4), 0.0f, 0.0f, 0.0f), c.InInt(5));
                            }, "Overrides a scalar parameter of the target's materials (Submesh -1: all)"),
                     {{"Submesh", std::int32_t{-1}}}));
    add(WithDefaults(Action("Material.SetVector", "Set Material Vector Parameter", "Rendering",
                            {In("Target", P::Entity), In("Name", P::String), In("Color", P::Vec3), In("Alpha", P::Float),
                             In("Submesh", P::Int)},
                            [](ScriptContext& c) {
                                if (const auto e = Target(c, 2))
                                    SetMaterialParameter(c, *e, c.InString(3), glm::vec4(c.InVec3(4), c.InFloat(5)), c.InInt(6));
                            }, "Overrides a vector / color parameter of the target's materials (Submesh -1: all)"),
                     {{"Color", glm::vec3(1.0f)}, {"Alpha", 1.0f}, {"Submesh", std::int32_t{-1}}}));
    add(WithDefaults(Action("Material.Set", "Set Material", "Rendering",
                            {In("Target", P::Entity), In("Material", P::String), In("Submesh", P::Int)},
                            [](ScriptContext& c) {
                                const auto e = Target(c, 2);
                                if (!e)
                                    return;
                                std::string path = c.InString(3);
                                if (!path.empty()) {
                                    const std::filesystem::path file = PathFromUtf8(path);
                                    if (!IsMaterialFile(file) && !IsMaterialInstanceFile(file))
                                        return c.Error("'" + path + "' is not a material (.umat / .uminst)");
                                    path = PathToUtf8(std::filesystem::absolute(file).lexically_normal());
                                }
                                const std::int32_t submesh  = c.InInt(4);
                                Registry&          registry = c.GetScene().GetRegistry();
                                const std::uint32_t meshes = ForEachMeshBelow(c, *e, [&](Entity m) {
                                    std::size_t count = 1; // submeshes of the mesh (without assets: the slots known)
                                    if (AssetManager* assets = c.Assets())
                                        if (const Model* model = assets->Get(registry.Get<MeshRenderer>(m).model)) {
                                            const std::uint32_t mesh = registry.Get<MeshRenderer>(m).meshIndex;
                                            if (mesh < model->meshes.size())
                                                count = model->meshes[mesh].submeshes.size();
                                        }
                                    if (!registry.Has<MaterialOverrides>(m))
                                        registry.Emplace<MaterialOverrides>(m, MaterialOverrides{});
                                    MaterialOverrides& o = registry.Get<MaterialOverrides>(m);
                                    if (submesh < 0) {
                                        o.materials.resize(std::max(o.materials.size(), count));
                                        std::fill(o.materials.begin(), o.materials.end(), path);
                                    } else {
                                        o.materials.resize(std::max(o.materials.size(), static_cast<std::size_t>(submesh) + 1));
                                        o.materials[static_cast<std::size_t>(submesh)] = path;
                                    }
                                    c.GetScene().MarkChanged(m);
                                });
                                if (meshes == 0)
                                    c.Error("Target has no mesh (Mesh Renderer) in its hierarchy");
                            }, "Replaces the material of the target's meshes with a .umat / .uminst (empty: the "
                               "model's own; Submesh -1: all)"),
                     {{"Submesh", std::int32_t{-1}}}));
    add(Action("Material.ClearParameters", "Clear Material Parameters", "Rendering", {In("Target", P::Entity)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (!e)
                       return;
                   Registry& registry = c.GetScene().GetRegistry();
                   ForEachMeshBelow(c, *e, [&](Entity m) {
                       if (MaterialOverrides* o = registry.TryGet<MaterialOverrides>(m); o && !o->parameters.empty()) {
                           o->parameters.clear();
                           c.GetScene().MarkChanged(m);
                       }
                   });
               }, "Removes the parameter values set on the target's meshes (the materials' own apply again)"));

    // Terrains: height and normal of the ground below / above a location (holes: not found).
    add(Pure("Terrain.GetHeight", "Get Terrain Height", "Terrain",
             {In("Location", P::Vec3), Out("Height", P::Float), Out("Normal", P::Vec3), Out("Found", P::Bool), Out("Terrain", P::Entity)},
             [](ScriptContext& c) {
                 const glm::vec3 p     = c.InVec3(0);
                 bool            found = false;
                 c.GetScene().GetRegistry().ViewOf<Terrain, WorldTransform>().Each([&](Entity e, Terrain& t, WorldTransform& wt) {
                     if (found)
                         return;
                     const std::shared_ptr<TerrainData> data = TerrainStore::Instance().Get(t.data);
                     if (!data)
                         return;
                     const glm::vec3 origin = glm::vec3(wt.matrix[3]) - glm::vec3(0.5f * data->size, 0.0f, 0.5f * data->size);
                     const glm::vec2 local(p.x - origin.x, p.z - origin.z);
                     if (local.x < 0.0f || local.y < 0.0f || local.x > data->size || local.y > data->size || TerrainHole(*data, local))
                         return;
                     found = true;
                     c.Out(1, origin.y + TerrainHeight(*data, local));
                     c.Out(2, TerrainNormal(*data, local));
                     c.Out(4, e);
                 });
                 if (!found) {
                     c.Out(1, 0.0f);
                     c.Out(2, glm::vec3(0.0f, 1.0f, 0.0f));
                     c.Out(4, NullEntity);
                 }
                 c.Out(3, found);
             }, "World height (Y) and normal of the first terrain under the location's X/Z (not found over holes)"));

    // Navigation (AI). Profile params: a NavSettings profile name.
    {
        NodeDesc d = Flow("AI.MoveTo", "AI Move To",
                          {ExecIn(), In("Target", P::Entity), In("Location", P::Vec3), In("Acceptance Radius", P::Float),
                           ExecOut("Success"), ExecOut("Failed")},
                          [](ScriptContext& c, int entry) {
                              ScriptContext::NodeState& s   = c.State();
                              NavigationWorld*          nav = c.Navigation();
                              const Entity              e   = c.InEntity(1);
                              if (!nav || !Alive(c, e)) {
                                  s.flag = false;
                                  if (!nav)
                                      c.Error("Navigation is not available here");
                                  return 5;
                              }
                              if (entry != kScriptResume) {
                                  nav->MoveTo(e, c.InVec3(2), c.InFloat(3));
                                  if (s.flag) // already waiting: the waiting chain follows the new target
                                      return kScriptStop;
                              }
                              switch (nav->MoveStatus(e)) {
                              case NavMoveStatus::Moving:
                                  s.flag = true;
                                  c.Suspend(0.0f, 0);
                                  return kScriptStop;
                              case NavMoveStatus::Arrived:
                                  s.flag = false;
                                  return 4;
                              default:
                                  s.flag = false;
                                  return 5;
                              }
                          },
                          "Moves the entity's Nav Agent along the navmesh; continues when it arrives (Success) or "
                          "cannot reach the location (Failed). Acceptance Radius < 0: the agent's stopping distance.");
        d.category = "AI";
        add(WithDefaults(std::move(d), {{"Acceptance Radius", -1.0f}}));
        r.back().latent = true;
    }
    add(Action("AI.StopMovement", "AI Stop Movement", "AI", {In("Target", P::Entity)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2); e && c.Navigation())
            c.Navigation()->StopMovement(*e);
    }, "Cancels the Nav Agent's current move (a waiting AI Move To fails)"));
    add(Pure("AI.GetMoveStatus", "Get AI Move Status", "AI",
             {In("Target", P::Entity), Out("Moving", P::Bool), Out("Velocity", P::Vec3), Out("Status", P::String)},
             [](ScriptContext& c) {
                 NavigationWorld*    nav    = c.Navigation();
                 const Entity        e      = c.InEntity(0);
                 const NavMoveStatus status = nav ? nav->MoveStatus(e) : NavMoveStatus::Idle;
                 c.Out(1, status == NavMoveStatus::Moving);
                 c.Out(2, nav ? nav->AgentVelocity(e) : glm::vec3(0.0f));
                 constexpr const char* names[] = {"Idle", "Moving", "Arrived", "Failed"};
                 c.Out(3, std::string(names[static_cast<int>(status)]));
             }));
    const auto profileIndex = [](ScriptContext& c) -> std::uint32_t {
        const NavigationWorld* nav = c.Navigation();
        if (!nav)
            return 0;
        const auto index = nav->Settings().Profile(c.Param());
        if (!index)
            c.Error("Unknown navigation profile '" + c.Param() + "'");
        return static_cast<std::uint32_t>(index.value_or(0));
    };
    add(WithParam(Pure("AI.FindPath", "Find Path", "AI",
                       {In("Start", P::Vec3), In("End", P::Vec3), Out("Points", P::Vec3Array), Out("Found", P::Bool),
                        Out("Complete", P::Bool), Out("Length", P::Float)},
                       [profileIndex](ScriptContext& c) {
                           NavPath path;
                           if (c.Navigation())
                               path = c.Navigation()->FindPath(c.InVec3(0), c.InVec3(1), profileIndex(c));
                           std::vector<ScriptValue> points(path.points.begin(), path.points.end());
                           c.Out(2, MakeArray(P::Vec3, std::move(points)));
                           c.Out(3, path.Found());
                           c.Out(4, path.status == NavPathStatus::Complete);
                           c.Out(5, path.Length());
                       }, "Corners of the shortest path on the navmesh (partial: up to the closest reachable point)"),
                  ParamKind::Text, "Profile", "Default"));
    add(WithParam(Pure("AI.RandomPoint", "Get Random Reachable Point", "AI",
                       {In("Origin", P::Vec3), In("Radius", P::Float), Out("Point", P::Vec3), Out("Found", P::Bool)},
                       [profileIndex](ScriptContext& c) {
                           std::optional<glm::vec3> point;
                           if (NavigationWorld* nav = c.Navigation())
                               point = c.InFloat(1) > 0.0f ? nav->RandomPointInRadius(c.InVec3(0), c.InFloat(1), profileIndex(c))
                                                           : nav->RandomPoint(profileIndex(c));
                           c.Out(2, point.value_or(c.InVec3(0)));
                           c.Out(3, point.has_value());
                       }, "Random navmesh point reachable from Origin within Radius (Radius 0: anywhere)"),
                  ParamKind::Text, "Profile", "Default"));
    add(WithParam(Pure("AI.ProjectPoint", "Project Point to Navigation", "AI",
                       {In("Point", P::Vec3), Out("Projected", P::Vec3), Out("Found", P::Bool)},
                       [profileIndex](ScriptContext& c) {
                           const auto point = c.Navigation() ? c.Navigation()->ProjectPoint(c.InVec3(0), profileIndex(c))
                                                             : std::nullopt;
                           c.Out(1, point.value_or(c.InVec3(0)));
                           c.Out(2, point.has_value());
                       }, "Closest navmesh point (within 2 m sideways, 4 m up / down)"),
                  ParamKind::Text, "Profile", "Default"));
    add(WithParam(Pure("AI.Raycast", "Navigation Raycast", "AI",
                       {In("Start", P::Vec3), In("End", P::Vec3), Out("Hit", P::Bool), Out("Point", P::Vec3),
                        Out("Normal", P::Vec3)},
                       [profileIndex](ScriptContext& c) {
                           const NavRaycastHit hit = c.Navigation() ? c.Navigation()->Raycast(c.InVec3(0), c.InVec3(1), profileIndex(c))
                                                                    : NavRaycastHit{};
                           c.Out(2, hit.hit);
                           c.Out(3, hit.point);
                           c.Out(4, hit.normal);
                       }, "Walks the navmesh from Start towards End; Hit when a wall is in the way"),
                  ParamKind::Text, "Profile", "Default"));
    add(Action("AI.SetAgentSpeed", "Set Agent Speed", "AI", {In("Target", P::Entity), In("Speed", P::Float)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   NavAgent*  a = e ? c.GetScene().GetRegistry().TryGet<NavAgent>(*e) : nullptr;
                   if (!a)
                       return c.Error("Target has no Nav Agent");
                   a->maxSpeed = std::max(c.InFloat(3), 0.0f);
               }, "Maximum speed of the Nav Agent (m/s)"));
    add(Action("AI.SetObstacleEnabled", "Set Nav Obstacle Enabled", "AI", {In("Target", P::Entity), In("Enabled", P::Bool)},
               [](ScriptContext& c) {
                   const auto   e = Target(c, 2);
                   NavObstacle* o = e ? c.GetScene().GetRegistry().TryGet<NavObstacle>(*e) : nullptr;
                   if (!o)
                       return c.Error("Target has no Nav Obstacle");
                   o->enabled = c.InBool(3);
               }, "Cuts the obstacle out of the navmesh (enabled) or gives the area back"));

    // Behavior trees and senses (AiSystem).
    const auto aiTarget = [](ScriptContext& c, int pin) -> std::optional<Entity> {
        if (!c.Ai()) {
            c.Error("AI is not available here");
            return std::nullopt;
        }
        return Target(c, pin);
    };
    add(WithDefaults(Action("AI.MakeNoise", "Make Noise", "AI", {In("Target", P::Entity), In("Radius", P::Float)},
                            [aiTarget](ScriptContext& c) {
                                if (const auto e = aiTarget(c, 2))
                                    c.Ai()->MakeNoise(glm::vec3(c.GetScene().GetRegistry().Get<WorldTransform>(*e).matrix[3]), c.InFloat(3), *e);
                            }, "AIs within Radius hear a noise at the target (half as far through walls); its own team ignores it"),
                     {{"Radius", 10.0f}}));
    add(WithDefaults(Action("AI.MakeNoiseAt", "Make Noise at Location", "AI", {In("Location", P::Vec3), In("Radius", P::Float)},
                            [](ScriptContext& c) {
                                if (c.Ai())
                                    c.Ai()->MakeNoise(c.InVec3(2), c.InFloat(3));
                                else
                                    c.Error("AI is not available here");
                            }, "AIs of every team within Radius hear a noise there, e.g. a thrown stone (half as far through walls)"),
                     {{"Radius", 10.0f}}));
    add(WithDefaults(Action("AI.ApplyDamage", "Apply Damage", "AI",
                            {In("Target", P::Entity), In("Amount", P::Float), In("From", P::Entity)},
                            [aiTarget](ScriptContext& c) {
                                if (const auto e = aiTarget(c, 2))
                                    c.Ai()->ApplyDamage(c.GetScene(), *e, c.InFloat(3), c.InEntity(4));
                            }, "Takes Health of the target and runs its On Damage; its AI feels it and knows From (unconnected: this entity)"),
                     {{"Amount", 10.0f}}));
    add(WithDefaults(Action("AI.Heal", "Heal", "AI", {In("Target", P::Entity), In("Amount", P::Float)},
                            [](ScriptContext& c) {
                                if (const auto e = Target(c, 2))
                                    (void)AiSystem::Heal(c.GetScene().GetRegistry(), *e, c.InFloat(3));
                            }, "Gives Health back, at most up to its maximum (not to the dead: Set Health)"),
                     {{"Amount", 25.0f}}));
    add(WithDefaults(Action("AI.SetHealth", "Set Health", "AI", {In("Target", P::Entity), In("Current", P::Float)},
                            [](ScriptContext& c) {
                                const auto e      = Target(c, 2);
                                Health*    health = e ? c.GetScene().GetRegistry().TryGet<Health>(*e) : nullptr;
                                if (health)
                                    health->current = std::clamp(Finite(c.InFloat(3), health->current), 0.0f, std::max(health->max, 0.0f));
                                else if (e)
                                    c.Error("Target has no Health");
                            }, "0 kills it; more brings a dead one back where it is"),
                     {{"Current", 100.0f}}));
    add(Pure("AI.GetHealth", "Get Health", "AI",
             {In("Target", P::Entity), Out("Current", P::Float), Out("Max", P::Float), Out("Percent", P::Float), Out("Alive", P::Bool)},
             [](ScriptContext& c) {
                 const Registry& registry = c.GetScene().GetRegistry();
                 const Entity    e        = c.InEntity(0);
                 const Health*   health   = registry.Valid(e) ? registry.TryGet<Health>(e) : nullptr;
                 c.Out(1, health ? health->current : 0.0f);
                 c.Out(2, health ? health->max : 0.0f);
                 c.Out(3, health && health->max > 0.0f ? 100.0f * health->current / health->max : 0.0f);
                 c.Out(4, health && health->current > 0.0f);
             }, "The Health of an entity (unconnected: this one); all 0 without Health"));
    add(Action("AI.CallTeam", "AI Alarm Team", "AI", {In("Target", P::Entity), In("Radius", P::Float)},
               [aiTarget](ScriptContext& c) {
                   if (const auto e = aiTarget(c, 2))
                       (void)c.Ai()->CallTeam(c.GetScene(), *e, c.InFloat(3));
               }, "The AI tells its team within Radius about its target"));
    add(Action("AI.Forget", "AI Forget Target", "AI", {In("Target", P::Entity)}, [aiTarget](ScriptContext& c) {
        if (const auto e = aiTarget(c, 2))
            c.Ai()->Forget(*e);
    }, "The AI forgets its target and noises"));
    add(WithDefaults(Action("AI.SetEnabled", "Set AI Enabled", "AI", {In("Target", P::Entity), In("Enabled", P::Bool)},
                            [aiTarget](ScriptContext& c) {
                                const auto    e  = aiTarget(c, 2);
                                AiController* ai = e ? c.GetScene().GetRegistry().TryGet<AiController>(*e) : nullptr;
                                if (ai)
                                    ai->enabled = c.InBool(3);
                                else if (e)
                                    c.Error("Target has no AI Controller");
                            }, "Switched off it stops, forgets everything and is no target for others (e.g. defeated)"),
                     {{"Enabled", true}}));
    add(Pure("AI.GetTarget", "Get AI Target", "AI",
             {In("Target", P::Entity), Out("Enemy", P::Entity), Out("Sees", P::Bool), Out("Remembers", P::Bool),
              Out("Last Location", P::Vec3), Out("Awareness", P::Float), Out("Action", P::String)},
             [](ScriptContext& c) {
                 const std::optional<AiInfo> info = c.Ai() ? c.Ai()->Inspect(c.InEntity(0)) : std::nullopt;
                 c.Out(1, info ? info->target : NullEntity);
                 c.Out(2, info && info->sees);
                 c.Out(3, info && info->knows);
                 c.Out(4, info ? info->lastKnown : glm::vec3(0.0f));
                 c.Out(5, info ? info->awareness : 0.0f);
                 c.Out(6, info ? info->action : std::string());
             }, "Whom the AI is after, what it knows about it and what it does (Awareness: 0 nothing .. 1 sure, e.g. for a \"!\")"));
    const auto aiValue = [&]<class T>(const char* name, P type, T fallback, auto read) {
        const std::string title(name);
        add(WithParam(Action("AI.Set" + title, "Set AI " + title, "AI", {In("Target", P::Entity), In("Value", type)},
                             [aiTarget, read](ScriptContext& c) {
                                 if (const auto e = aiTarget(c, 2); e && !c.Ai()->SetValue(*e, c.Param(), AiValue(read(c, 3))))
                                     c.Error("Its behavior has no value '" + c.Param() + "' of this type");
                             }, "Writes a value of the entity's behavior tree"),
                      ParamKind::Text, "Value name", ""));
        add(WithParam(Pure("AI.Get" + title, "Get AI " + title, "AI", {In("Target", P::Entity), Out("Value", type), Out("Found", P::Bool)},
                           [fallback](ScriptContext& c) {
                               const std::optional<AiValue> value = c.Ai() ? c.Ai()->Value(c.InEntity(0), c.Param()) : std::nullopt;
                               const T*                     typed = value ? std::get_if<T>(&*value) : nullptr;
                               c.Out(1, typed ? *typed : fallback);
                               c.Out(2, typed != nullptr);
                           }, "Reads a value of the entity's behavior tree"),
                      ParamKind::Text, "Value name", ""));
    };
    aiValue("Bool", P::Bool, false, [](ScriptContext& c, int pin) { return c.InBool(pin); });
    aiValue("Number", P::Float, 0.0f, [](ScriptContext& c, int pin) { return c.InFloat(pin); });
    aiValue("Text", P::String, std::string(), [](ScriptContext& c, int pin) { return c.InString(pin); });
    aiValue("Place", P::Vec3, glm::vec3(0.0f), [](ScriptContext& c, int pin) { return c.InVec3(pin); });
    aiValue("Entity", P::Entity, NullEntity, [](ScriptContext& c, int pin) { return c.InEntity(pin); });

    // Functions (created by the editor's function list; their nodes are not in the palette).
    {
        NodeDesc entry;
        entry.type     = "Function.Entry";
        entry.title    = "Function Entry";
        entry.category = "Functions";
        entry.kind     = NodeKind::Event;
        entry.hidden   = true;
        entry.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecOut()};
            for (const ScriptParam& p : FunctionParams(g, n.param, true))
                pins.push_back(Out(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(entry), ParamKind::Function, "Function", ""));

        NodeDesc ret = Flow("Function.Return", "Return", {}, [](ScriptContext&, int) { return kScriptReturn; },
                            "Ends the function and hands its outputs to the caller");
        ret.category    = "Functions";
        ret.hidden      = true;
        ret.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn()};
            for (const ScriptParam& p : FunctionParams(g, n.param, false))
                pins.push_back(In(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(ret), ParamKind::Function, "Function", ""));

        // Calls are run by ScriptSystem itself (execute / evaluate are never reached).
        NodeDesc call = Flow("Function.Call", "Call Function", {}, [](ScriptContext&, int) { return 1; });
        call.category    = "Functions";
        call.hidden      = true;
        call.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), ExecOut()};
            for (const ScriptParam& p : FunctionParams(g, n.param, true))
                pins.push_back(In(p.name, p.type));
            for (const ScriptParam& p : FunctionParams(g, n.param, false))
                pins.push_back(Out(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(call), ParamKind::Function, "Function", ""));

        NodeDesc pure = Pure("Function.CallPure", "Call Pure Function", "Functions", {}, [](ScriptContext&) {});
        pure.hidden      = true;
        pure.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins;
            for (const ScriptParam& p : FunctionParams(g, n.param, true))
                pins.push_back(In(p.name, p.type));
            for (const ScriptParam& p : FunctionParams(g, n.param, false))
                pins.push_back(Out(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(pure), ParamKind::Function, "Function", ""));

        // Inheritance: the parent class's version of the overridden function / event (compiled
        // into calls of the renamed parent version; never executed themselves).
        const auto parentFunctionPins = [](bool exec) {
            return [exec](const ScriptGraph& g, const ScriptNode& n) {
                std::vector<PinInfo> pins;
                if (exec)
                    pins = {ExecIn(), ExecOut()};
                const ScriptFunction* f = g.inherited ? g.inherited->FindFunction(n.param) : nullptr;
                if (f) {
                    for (const ScriptParam& p : f->inputs)
                        pins.push_back(In(p.name, p.type));
                    for (const ScriptParam& p : f->outputs)
                        pins.push_back(Out(p.name, p.type));
                }
                return pins;
            };
        };
        NodeDesc parent = Flow("Function.CallParent", "Call Parent Function", {}, [](ScriptContext&, int) { return 1; },
                               "Runs the parent class's version of this function");
        parent.category    = "Functions";
        parent.hidden      = true;
        parent.resolvePins = parentFunctionPins(true);
        add(WithParam(std::move(parent), ParamKind::Function, "Function", ""));
        NodeDesc parentPure = Pure("Function.CallParentPure", "Call Parent Function", "Functions", {}, [](ScriptContext&) {},
                                   "The parent class's version of this pure function");
        parentPure.hidden      = true;
        parentPure.resolvePins = parentFunctionPins(false);
        add(WithParam(std::move(parentPure), ParamKind::Function, "Function", ""));

        NodeDesc parentEvent = Flow("Flow.CallParentEvent", "Call Parent Event", {}, [](ScriptContext&, int) { return 1; },
                                    "Runs the parent class's handlers of this event (its outputs as inputs)");
        parentEvent.category    = "Functions";
        parentEvent.hidden      = true;
        parentEvent.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), ExecOut()};
            ScriptNode           event;
            const std::size_t    colon = n.param.find(':');
            event.type                 = n.param.substr(0, colon);
            event.param                = colon == std::string::npos ? std::string() : n.param.substr(colon + 1);
            const NodeDesc* desc       = FindScriptNodeType(event.type);
            if (desc && desc->kind == NodeKind::Event && desc->resolvePins)
                for (const PinInfo& p : desc->resolvePins(g, event))
                    if (p.type != P::Exec)
                        pins.push_back(In(p.name, p.type));
            if (desc && desc->kind == NodeKind::Event && !desc->resolvePins)
                for (const PinInfo& p : desc->pins)
                    if (p.type != P::Exec)
                        pins.push_back(In(p.name, p.type));
            return pins;
        };
        add(WithParam(std::move(parentEvent), ParamKind::Text, "Event", ""));
    }

    // Classes (Blueprint inheritance): the param is the class graph (.ugraph, like the Script
    // component's path); a script is of a class when its graph is that one or inherits from it.
    add(WithParam(Pure("Class.IsA", "Is A", "Classes", {In("Target", P::Entity), Out("Result", P::Bool)},
                       [](ScriptContext& c) { c.Out(1, c.IsA(c.InEntity(0), c.Param())); },
                       "Is the target's script of this Blueprint class (or a child class of it)?"),
                  ParamKind::Text, "Class", ""));
    add([](NodeDesc d) { d.category = "Classes"; return d; }(WithParam(Flow("Class.CastTo", "Cast To",
                       {ExecIn(), In("Target", P::Entity), ExecOut("Success"), ExecOut("Failed"), Out("As", P::Entity)},
                       [](ScriptContext& c, int) {
                           const Entity target = c.InEntity(1);
                           const bool   is     = c.IsA(target, c.Param());
                           c.Out(4, is ? target : NullEntity);
                           return is ? 2 : 3;
                       },
                       "Continues with Success (As = the target) when the target's script is of this Blueprint class "
                       "or a child class, else with Failed"),
                  ParamKind::Text, "Class", "")));

    // Arrays. Read nodes take the element type as param (adapts when an array is connected);
    // nodes that change an array work on an array variable.
    const auto arrayRead = [&](const char* type, const char* title, std::function<std::vector<PinInfo>(PinType)> pins,
                               std::function<void(ScriptContext&, PinType)> eval, const char* tooltip = "") {
        NodeDesc d = Pure(type, title, "Array", {}, [eval](ScriptContext& c) { eval(c, ElementParam(c.Param())); }, tooltip);
        d.resolvePins = [pins](const ScriptGraph&, const ScriptNode& n) { return pins(ElementParam(n.param)); };
        d.inference   = ParamInference::ElementType;
        add(WithParam(std::move(d), ParamKind::ElementType, "Element", "float"));
    };
    arrayRead("Array.Length", "Length", [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Length", P::Int)}; },
              [](ScriptContext& c, PinType) { c.Out(1, static_cast<std::int32_t>(ArrayItems(c.In(0)).items.size())); });
    arrayRead("Array.IsEmpty", "Is Empty", [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Empty", P::Bool)}; },
              [](ScriptContext& c, PinType) { c.Out(1, ArrayItems(c.In(0)).items.empty()); });
    arrayRead("Array.Get", "Get (a copy)",
              [](PinType e) {
                  return std::vector<PinInfo>{In("Array", ArrayOf(e)), In("Index", P::Int), Out("Item", e), Out("Valid", P::Bool)};
              },
              [](ScriptContext& c, PinType e) {
                  const ScriptValue  value = c.In(0);
                  const ScriptArray& a     = ArrayItems(value);
                  const std::int32_t i     = c.InInt(1);
                  const bool         valid = i >= 0 && static_cast<std::size_t>(i) < a.items.size();
                  c.Out(2, valid ? a.items[static_cast<std::size_t>(i)] : DefaultValue(e));
                  c.Out(3, valid);
              }, "Item at Index (0-based); Valid is false outside the array");
    arrayRead("Array.Last", "Last",
              [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Item", e), Out("Valid", P::Bool)}; },
              [](ScriptContext& c, PinType e) {
                  const ScriptValue  value = c.In(0);
                  const ScriptArray& a     = ArrayItems(value);
                  c.Out(1, a.items.empty() ? DefaultValue(e) : a.items.back());
                  c.Out(2, !a.items.empty());
              });
    arrayRead("Array.Contains", "Contains",
              [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), In("Item", e), Out("Result", P::Bool)}; },
              [](ScriptContext& c, PinType) {
                  const ScriptValue value = c.In(0), item = c.In(1);
                  c.Out(2, std::ranges::any_of(ArrayItems(value).items, [&](const ScriptValue& v) { return ValuesEqual(v, item); }));
              });
    arrayRead("Array.Find", "Find",
              [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), In("Item", e), Out("Index", P::Int)}; },
              [](ScriptContext& c, PinType) {
                  const ScriptValue  value = c.In(0), item = c.In(1);
                  const ScriptArray& a     = ArrayItems(value);
                  std::int32_t       index = -1;
                  for (std::size_t i = 0; i < a.items.size() && index < 0; ++i)
                      if (ValuesEqual(a.items[i], item))
                          index = static_cast<std::int32_t>(i);
                  c.Out(2, index);
              }, "First index of Item, -1 if missing");
    {
        const auto count = [](const std::string& param) {
            return static_cast<std::uint32_t>(std::clamp(SplitTypeAndCount(param, 2).second, 1, 16));
        };
        NodeDesc d = Pure("Array.Make", "Make Array", "Array", {}, [count](ScriptContext& c) {
            const PinType            e = ElementParam(c.Param());
            const std::uint32_t      n = count(c.Param());
            std::vector<ScriptValue> items;
            for (std::uint32_t i = 0; i < n; ++i)
                items.push_back(Convert(c.In(static_cast<int>(i)), e));
            c.Out(static_cast<int>(n), MakeArray(e, std::move(items)));
        });
        d.resolvePins = [count](const ScriptGraph&, const ScriptNode& n) {
            const PinType        e = ElementParam(n.param);
            std::vector<PinInfo> pins;
            for (std::uint32_t i = 0, c = count(n.param); i < c; ++i)
                pins.push_back(In(std::to_string(i), e));
            pins.push_back(Out("Array", ArrayOf(e)));
            return pins;
        };
        d.inference = ParamInference::ElementType;
        add(WithParam(std::move(d), ParamKind::TypeAndCount, "Element : count", "float:2"));
    }
    const auto arrayWrite = [&](const char* type, const char* title, std::function<std::vector<PinInfo>(PinType)> data,
                                std::function<void(ScriptContext&, ScriptValue&, PinType)> run, const char* tooltip = "") {
        NodeDesc d = Flow(type, title, {}, [run](ScriptContext& c, int) {
            ScriptValue* v = c.Variable(c.Param());
            if (!v || !IsArray(TypeOf(*v))) {
                c.Error("'" + c.Param() + "' is not an array variable");
                return 1;
            }
            run(c, *v, ElementType(TypeOf(*v))); // reads its inputs before changing the array
            return 1;
        }, tooltip);
        d.category      = "Array";
        d.arrayVariable = true;
        d.resolvePins   = [data](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), ExecOut()};
            const std::vector<PinInfo> extra = data(VariableElement(g, n));
            pins.insert(pins.end(), extra.begin(), extra.end());
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Variable, "Array", ""));
    };
    arrayWrite("Array.Add", "Add", [](PinType e) { return std::vector<PinInfo>{In("Item", e), Out("Index", P::Int)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   ScriptValue  item = c.In(2);
                   ScriptArray& a    = MutableArray(v, e);
                   a.items.push_back(std::move(item));
                   c.Out(3, static_cast<std::int32_t>(a.items.size() - 1));
               }, "Appends Item to the array variable");
    arrayWrite("Array.AddUnique", "Add Unique", [](PinType e) { return std::vector<PinInfo>{In("Item", e), Out("Index", P::Int)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   ScriptValue  item = c.In(2);
                   ScriptArray& a    = MutableArray(v, e);
                   const auto   it   = std::ranges::find_if(a.items, [&](const ScriptValue& x) { return ValuesEqual(x, item); });
                   if (it == a.items.end()) {
                       a.items.push_back(std::move(item));
                       c.Out(3, static_cast<std::int32_t>(a.items.size() - 1));
                   } else {
                       c.Out(3, static_cast<std::int32_t>(it - a.items.begin()));
                   }
               }, "Appends Item unless it is already in the array");
    arrayWrite("Array.Insert", "Insert", [](PinType e) { return std::vector<PinInfo>{In("Item", e), In("Index", P::Int)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   ScriptValue        item  = c.In(2);
                   const std::int32_t index = c.InInt(3);
                   ScriptArray&       a     = MutableArray(v, e);
                   const auto         at    = std::clamp<std::int64_t>(index, 0, static_cast<std::int64_t>(a.items.size()));
                   a.items.insert(a.items.begin() + at, std::move(item));
               }, "Inserts Item before Index (clamped)");
    arrayWrite("Array.SetAt", "Set Array Element", [](PinType e) { return std::vector<PinInfo>{In("Index", P::Int), In("Item", e)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   const std::int32_t index = c.InInt(2);
                   ScriptValue        item  = c.In(3);
                   ScriptArray&       a     = MutableArray(v, e);
                   if (index >= 0 && static_cast<std::size_t>(index) < a.items.size())
                       a.items[static_cast<std::size_t>(index)] = std::move(item);
                   else
                       c.Error("Index " + std::to_string(index) + " is outside the array");
               });
    arrayWrite("Array.RemoveAt", "Remove Index", [](PinType) { return std::vector<PinInfo>{In("Index", P::Int), Out("Removed", P::Bool)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   const std::int32_t index = c.InInt(2);
                   ScriptArray&       a     = MutableArray(v, e);
                   const bool         valid = index >= 0 && static_cast<std::size_t>(index) < a.items.size();
                   if (valid)
                       a.items.erase(a.items.begin() + index);
                   c.Out(3, valid);
               });
    arrayWrite("Array.Remove", "Remove Item", [](PinType e) { return std::vector<PinInfo>{In("Item", e), Out("Removed", P::Bool)}; },
               [](ScriptContext& c, ScriptValue& v, PinType e) {
                   const ScriptValue item = c.In(2);
                   ScriptArray&      a    = MutableArray(v, e);
                   c.Out(3, std::erase_if(a.items, [&](const ScriptValue& x) { return ValuesEqual(x, item); }) > 0);
               }, "Removes every element equal to Item");
    arrayWrite("Array.Clear", "Clear", [](PinType) { return std::vector<PinInfo>{}; },
               [](ScriptContext&, ScriptValue& v, PinType e) { MutableArray(v, e).items.clear(); });
    {
        NodeDesc d = Flow("Flow.ForEach", "For Each Loop", {}, [](ScriptContext& c, int entry) {
            ScriptContext::NodeState& s     = c.State();
            std::int32_t              index = 0;
            if (entry == kScriptResume)
                index = c.ResumeData();
            else
                s.value = c.In(1); // iterates the array as it was when the loop started
            const ScriptArray& a = ArrayItems(s.value);
            if (index < 0 || static_cast<std::size_t>(index) >= a.items.size()) {
                s.value = false;
                return 5;
            }
            c.Out(3, a.items[static_cast<std::size_t>(index)]);
            c.Out(4, index);
            c.PushContinuation(index + 1);
            return 2;
        }, "Runs Loop Body for every element, then Completed");
        d.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const PinType e = ElementParam(n.param);
            return std::vector<PinInfo>{ExecIn(), In("Array", ArrayOf(e)), ExecOut("Loop Body"), Out("Element", e),
                                        Out("Index", P::Int), ExecOut("Completed")};
        };
        d.inference = ParamInference::ElementType;
        add(WithParam(std::move(d), ParamKind::ElementType, "Element", "float"));
    }

    // Layout helpers.
    {
        NodeDesc d = Pure("Utility.Reroute", "Reroute", "Utility", {}, [](ScriptContext& c) { c.Out(1, c.In(0)); },
                          "Passes a value through (to route links)");
        d.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const PinType t = ValueParam(n.param);
            return std::vector<PinInfo>{In("In", t), Out("Out", t)};
        };
        d.inference = ParamInference::PinType;
        add(WithParam(std::move(d), ParamKind::PinType, "Type", "float"));
        NodeDesc e = Flow("Utility.RerouteExec", "Reroute (exec)", {ExecIn(), ExecOut("Out")},
                          [](ScriptContext&, int) { return 1; }, "Passes the execution through (to route links)");
        e.category = "Utility";
        add(std::move(e));
    }

    // Timers: fire a Custom Event of this script.
    add(WithDefaults(Action("Timer.Set", "Set Timer by Event", "Utilities",
                            {In("Event", P::String), In("Time", P::Float), In("Looping", P::Bool), Out("Handle", P::Int)},
                            [](ScriptContext& c) { c.Out(5, c.SetTimer(c.InString(2), c.InFloat(3), c.InBool(4))); },
                            "Runs the Custom Event 'Event' after Time seconds (repeatedly when Looping)"),
                     {{"Event", std::string("MyEvent")}, {"Time", 1.0f}}));
    add(Action("Timer.Clear", "Clear Timer", "Utilities", {In("Handle", P::Int)},
               [](ScriptContext& c) { c.ClearTimer(c.InInt(2)); }));
    add(Pure("Timer.Remaining", "Get Timer Remaining", "Utilities",
             {In("Handle", P::Int), Out("Seconds", P::Float), Out("Active", P::Bool)}, [](ScriptContext& c) {
                 const float remaining = c.TimerRemaining(c.InInt(0));
                 c.Out(1, std::max(remaining, 0.0f));
                 c.Out(2, remaining >= 0.0f);
             }));

    // Mouse (positions in game-view pixels, origin top left).
    const std::vector<std::string> buttons{"Left", "Right", "Middle"};
    add(WithParam(Event("Event.MouseButtonPressed", "On Mouse Button Pressed", {Out("Position", P::Vec3)},
                        "The button went down over the game view"),
                  ParamKind::Choice, "Button", "Left", buttons));
    add(WithParam(Event("Event.MouseButtonReleased", "On Mouse Button Released", {Out("Position", P::Vec3)},
                        "The button went up"),
                  ParamKind::Choice, "Button", "Left", buttons));
    add(Pure("Input.MousePosition", "Get Mouse Position", "Input", {Out("Position", P::Vec3), Out("In View", P::Bool)},
             [](ScriptContext& c) {
                 const Input*         in = c.GetInput();
                 const ScriptViewport vp = c.Viewport();
                 const glm::vec2      p  = in ? in->MousePosition() - vp.origin : glm::vec2(-1.0f);
                 c.Out(0, glm::vec3(p, 0.0f));
                 c.Out(1, in && p.x >= 0.0f && p.y >= 0.0f && p.x < vp.size.x && p.y < vp.size.y);
             }, "x, y in pixels (z = 0)"));
    add(Pure("Input.MouseDelta", "Get Mouse Delta", "Input", {Out("Delta", P::Vec3)}, [](ScriptContext& c) {
        const Input* in = c.GetInput();
        c.Out(0, in ? glm::vec3(in->MouseDelta(), 0.0f) : glm::vec3(0.0f));
    }, "Movement since the last frame in pixels"));
    add(WithParam(Pure("Input.IsMouseButtonDown", "Is Mouse Button Down", "Input", {Out("Down", P::Bool)},
                       [](ScriptContext& c) {
                           const Input* in = c.GetInput();
                           c.Out(0, in && in->IsMouseDown(MouseButtonFromName(c.Param())));
                       }),
                  ParamKind::Choice, "Button", "Left", buttons));

    // Cameras (Camera pins: unconnected = the scene's primary camera).
    add(Pure("Camera.GetPrimary", "Get Active Camera", "Camera", {Out("Camera", P::Entity), Out("Found", P::Bool)},
             [](ScriptContext& c) {
                 const Entity e = c.GetScene().FindPrimaryCamera();
                 c.Out(0, e);
                 c.Out(1, e != NullEntity);
             }, "The camera the game renders through"));
    add(Action("Camera.SetPrimary", "Set Active Camera", "Camera", {In("Camera", P::Entity)}, [](ScriptContext& c) {
        const auto e = Target(c, 2);
        Registry&  r = c.GetScene().GetRegistry();
        if (!e || !r.Has<CameraComponent>(*e)) {
            if (e)
                c.Error("Target has no Camera");
            return;
        }
        r.ViewOf<CameraComponent>().Each([&](Entity other, CameraComponent& cam) { cam.primary = other == *e; });
    }, "Makes the camera primary (the others not)"));
    add(WithDefaults(Action("Camera.SetFov", "Set Field of View", "Camera", {In("Camera", P::Entity), In("Degrees", P::Float)},
                            [](ScriptContext& c) {
                                const Entity e = CameraOf(c, 2);
                                if (CameraComponent* cam = Alive(c, e) ? c.GetScene().GetRegistry().TryGet<CameraComponent>(e) : nullptr)
                                    cam->fovY = glm::radians(std::clamp(c.InFloat(3), 1.0f, 170.0f));
                                else
                                    c.Error("No camera");
                            }, "Vertical field of view"),
                     {{"Degrees", 60.0f}}));
    add(WithDefaults(Action("Camera.SetViewHeight", "Set View Height", "Camera", {In("Camera", P::Entity), In("Meters", P::Float)},
                            [](ScriptContext& c) {
                                const Entity e = CameraOf(c, 2);
                                CameraComponent* cam = Alive(c, e) ? c.GetScene().GetRegistry().TryGet<CameraComponent>(e) : nullptr;
                                if (!cam)
                                    return c.Error("No camera");
                                const float height = c.InFloat(3);
                                cam->parallel      = std::isfinite(height) && height > 0.0f;
                                if (cam->parallel)
                                    cam->viewHeight = std::clamp(height, 0.01f, 100000.0f);
                            }, "2D: a view without perspective that shows this many meters from bottom to top (zoom); 0: perspective"),
                     {{"Meters", 10.0f}}));
    const auto cameraRay = [](ScriptContext& c, Entity camera, glm::vec2 pixel, glm::vec3& origin, glm::vec3& dir) {
        const CameraComponent* cam = Alive(c, camera) ? c.GetScene().GetRegistry().TryGet<CameraComponent>(camera) : nullptr;
        if (!cam)
            return false;
        const ScriptViewport vp  = c.Viewport();
        const ViewRay        ray = RayThrough(
            CameraFromWorld(World(c, camera), *cam, vp.size.x / std::max(vp.size.y, 1.0f)),
            {pixel.x / std::max(vp.size.x, 1.0f) * 2.0f - 1.0f, 1.0f - pixel.y / std::max(vp.size.y, 1.0f) * 2.0f});
        origin = ray.origin;
        dir    = ray.direction;
        return true;
    };
    add(Pure("Camera.ScreenToWorld", "Screen to World Ray", "Camera",
             {In("Screen Position", P::Vec3), In("Camera", P::Entity), Out("Origin", P::Vec3), Out("Direction", P::Vec3),
              Out("Valid", P::Bool)},
             [cameraRay](ScriptContext& c) {
                 glm::vec3  origin(0.0f), dir(0.0f, 0.0f, -1.0f);
                 const bool ok = cameraRay(c, CameraOf(c, 1), glm::vec2(c.InVec3(0)), origin, dir);
                 c.Out(2, origin);
                 c.Out(3, dir);
                 c.Out(4, ok);
             }, "Ray through a game-view pixel (e.g. the mouse) for a Raycast"));
    add(Pure("Camera.WorldToScreen", "World to Screen", "Camera",
             {In("Location", P::Vec3), In("Camera", P::Entity), Out("Screen Position", P::Vec3), Out("On Screen", P::Bool)},
             [](ScriptContext& c) {
                 const Entity           camera = CameraOf(c, 1);
                 const CameraComponent* cam    = Alive(c, camera) ? c.GetScene().GetRegistry().TryGet<CameraComponent>(camera) : nullptr;
                 if (!cam) {
                     c.Out(2, glm::vec3(0.0f));
                     c.Out(3, false);
                     return;
                 }
                 const ScriptViewport vp   = c.Viewport();
                 const CameraData     view = CameraFromWorld(World(c, camera), *cam, vp.size.x / std::max(vp.size.y, 1.0f));
                 const glm::vec4      local = view.view * glm::vec4(c.InVec3(0), 1.0f);
                 if (local.z >= -1e-4f) { // behind the camera
                     c.Out(2, glm::vec3(-1.0f));
                     c.Out(3, false);
                     return;
                 }
                 const glm::vec4 clip = view.projection * local;
                 const glm::vec2 ndc  = glm::vec2(clip) / clip.w;
                 const glm::vec2 px((ndc.x * 0.5f + 0.5f) * vp.size.x, (0.5f - ndc.y * 0.5f) * vp.size.y);
                 c.Out(2, glm::vec3(px, 0.0f));
                 c.Out(3, std::abs(ndc.x) <= 1.0f && std::abs(ndc.y) <= 1.0f);
             }, "Game-view pixel of a world location"));

    // --- Sprites ---
    const auto spriteOf = [](ScriptContext& c, int pin) -> Sprite* {
        const auto e      = Target(c, pin);
        Sprite*    sprite = e ? c.GetScene().GetRegistry().TryGet<Sprite>(*e) : nullptr;
        if (e && !sprite)
            c.Error("Target has no Sprite");
        return sprite;
    };
    add(WithDefaults(Action("Sprite.Play", "Play Sprite Animation", "Sprite",
                            {In("Target", P::Entity), In("Name", P::String), In("Restart", P::Bool)},
                            [](ScriptContext& c) {
                                const auto      e        = Target(c, 2);
                                SpriteAnimator* animator = e ? c.GetScene().GetRegistry().TryGet<SpriteAnimator>(*e) : nullptr;
                                if (!animator) {
                                    if (e)
                                        c.Error("Target has no Sprite Animator");
                                    return;
                                }
                                if (PlaySpriteClip(*animator, c.InString(3), c.InBool(4)))
                                    animator->automatic = false; // (else it picks another one at once)
                                else
                                    c.Error("There is no sprite animation '" + c.InString(3) + "'");
                            }, "Plays one of the Sprite Animator's animations (and switches \"by movement\" off)"),
                     {{"Name", std::string("Idle")}}));
    add(Action("Sprite.SetAutomatic", "Animate Sprite by Movement", "Sprite", {In("Target", P::Entity), In("Enabled", P::Bool)},
               [](ScriptContext& c) {
                   const auto e = Target(c, 2);
                   if (SpriteAnimator* animator = e ? c.GetScene().GetRegistry().TryGet<SpriteAnimator>(*e) : nullptr)
                       animator->automatic = c.InBool(3);
                   else if (e)
                       c.Error("Target has no Sprite Animator");
               }, "Idle, Walk, Run, Jump, Fall by what the character does"));
    add(Pure("Sprite.Current", "Get Sprite Animation", "Sprite", {In("Target", P::Entity), Out("Name", P::String), Out("Finished", P::Bool)},
             [](ScriptContext& c) {
                 const Entity          e        = c.InEntity(0);
                 const SpriteAnimator* animator = Alive(c, e) ? c.GetScene().GetRegistry().TryGet<SpriteAnimator>(e) : nullptr;
                 c.Out(1, animator ? animator->clip : std::string());
                 c.Out(2, animator && animator->finished);
             }, "The animation that plays; Finished: one without repetition has reached its last picture"));
    add(Action("Sprite.SetFrame", "Set Sprite Picture", "Sprite", {In("Target", P::Entity), In("Picture", P::Int)},
               [spriteOf](ScriptContext& c) {
                   if (Sprite* sprite = spriteOf(c, 2))
                       sprite->frame = std::max(c.InInt(3), 0);
               }, "Which picture of the sheet shows (from 0)"));
    add(Action("Sprite.SetImage", "Set Sprite Image", "Sprite", {In("Target", P::Entity), In("Image", P::String)},
               [spriteOf](ScriptContext& c) {
                   if (Sprite* sprite = spriteOf(c, 2))
                       sprite->image = c.InString(3);
               }, "Another image file"));
    add(WithDefaults(Action("Sprite.SetColor", "Set Sprite Color", "Sprite",
                            {In("Target", P::Entity), In("Color", P::Vec3), In("Opacity", P::Float)},
                            [spriteOf](ScriptContext& c) {
                                if (Sprite* sprite = spriteOf(c, 2); sprite && FiniteInput(c, c.InVec3(3)) && std::isfinite(c.InFloat(4)))
                                    sprite->color = glm::clamp(glm::vec4(c.InVec3(3), c.InFloat(4)), glm::vec4(0.0f),
                                                               glm::vec4(1000.0f, 1000.0f, 1000.0f, 1.0f));
                            }, "Tint and opacity (0 invisible .. 1)"),
                     {{"Color", glm::vec3(1.0f)}, {"Opacity", 1.0f}}));
    add(Action("Sprite.Flip", "Flip Sprite", "Sprite", {In("Target", P::Entity), In("Left Right", P::Bool), In("Upside Down", P::Bool)},
               [spriteOf](ScriptContext& c) {
                   if (Sprite* sprite = spriteOf(c, 2)) {
                       sprite->flipX = c.InBool(3);
                       sprite->flipY = c.InBool(4);
                   }
               }, "Mirrors the picture"));

    // --- Tile maps ---
    const auto tileMapOf = [](ScriptContext& c, int pin) -> TileMap* {
        const auto e   = Target(c, pin);
        TileMap*   map = e ? c.GetScene().GetRegistry().TryGet<TileMap>(*e) : nullptr;
        if (e && !map)
            c.Error("Target has no Tile Map");
        return map;
    };
    const auto cellAt = [](ScriptContext& c, const TileMap& map, int target, const glm::vec3& location) {
        return TileCellAt(map, glm::vec3(glm::inverse(World(c, *Target(c, target))) * glm::vec4(location, 1.0f)));
    };
    add(Pure("TileMap.GetTile", "Get Tile", "Tile Map",
             {In("Target", P::Entity), In("Location", P::Vec3), Out("Tile", P::Int), Out("Solid", P::Bool), Out("Center", P::Vec3)},
             [tileMapOf, cellAt](ScriptContext& c) {
                 const TileMap* map = tileMapOf(c, 0);
                 if (!map)
                     return;
                 const glm::ivec2    cell = cellAt(c, *map, 0, c.InVec3(1));
                 const std::uint16_t tile = map->tiles.Get(cell);
                 c.Out(2, static_cast<std::int32_t>(tile));
                 c.Out(3, TileSolid(*map, tile));
                 c.Out(4, glm::vec3(World(c, *Target(c, 0)) * glm::vec4(TileCenter(*map, cell), 1.0f)));
             }, "The tile at a location of the world: its number in the image (0: empty), whether it blocks, and its middle"));
    add(Action("TileMap.SetTile", "Set Tile", "Tile Map", {In("Target", P::Entity), In("Location", P::Vec3), In("Tile", P::Int)},
               [tileMapOf, cellAt](ScriptContext& c) {
                   TileMap* map = tileMapOf(c, 2);
                   if (!map || !FiniteInput(c, c.InVec3(3)))
                       return;
                   (void)map->tiles.Set(cellAt(c, *map, 2, c.InVec3(3)), static_cast<std::uint16_t>(std::clamp(c.InInt(4), 0, static_cast<int>(kMaxTileNumber))));
               }, "Changes the tile at a location of the world (0: takes it away). Solid ones block at once"));

    // Tags, names, hierarchy, components.
    add(Pure("Entity.HasTag", "Has Tag", "Entity", {In("Target", P::Entity), In("Tag", P::String), Out("Result", P::Bool)},
             [](ScriptContext& c) {
                 const Entity e    = c.InEntity(0);
                 const Tags*  tags = Alive(c, e) ? c.GetScene().GetRegistry().TryGet<Tags>(e) : nullptr;
                 c.Out(2, tags && tags->Has(c.InString(1)));
             }));
    add(Action("Entity.AddTag", "Add Tag", "Entity", {In("Target", P::Entity), In("Tag", P::String)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2)) {
            const std::string tag  = c.InString(3);
            Registry&         r    = c.GetScene().GetRegistry();
            Tags&             tags = r.Has<Tags>(*e) ? r.Get<Tags>(*e) : r.Emplace<Tags>(*e);
            if (!tag.empty() && !tags.Has(tag))
                tags.values.push_back(tag);
        }
    }));
    add(Action("Entity.RemoveTag", "Remove Tag", "Entity", {In("Target", P::Entity), In("Tag", P::String)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2))
            if (Tags* tags = c.GetScene().GetRegistry().TryGet<Tags>(*e))
                std::erase(tags->values, c.InString(3));
    }));
    add(Pure("Entity.GetAllWithTag", "Get All Entities with Tag", "Entity", {In("Tag", P::String), Out("Entities", P::EntityArray)},
             [](ScriptContext& c) {
                 const std::string        tag = c.InString(0);
                 std::vector<ScriptValue> found;
                 c.GetScene().GetRegistry().ViewOf<Tags>().Each([&](Entity e, Tags& tags) {
                     if (tags.Has(tag))
                         found.emplace_back(e);
                 });
                 std::ranges::sort(found, {}, [](const ScriptValue& v) { return static_cast<std::uint64_t>(std::get<Entity>(v)); });
                 c.Out(1, MakeArray(P::Entity, std::move(found)));
             }));
    add(Pure("Entity.FindWithTag", "Find Entity with Tag", "Entity",
             {In("Tag", P::String), Out("Entity", P::Entity), Out("Found", P::Bool)}, [](ScriptContext& c) {
                 const std::string tag   = c.InString(0);
                 Entity            found = NullEntity;
                 c.GetScene().GetRegistry().ViewOf<Tags>().Each([&](Entity e, Tags& tags) {
                     if (tags.Has(tag) && (found == NullEntity || static_cast<std::uint64_t>(e) < static_cast<std::uint64_t>(found)))
                         found = e;
                 });
                 c.Out(1, found);
                 c.Out(2, found != NullEntity);
             }));
    add(Action("Entity.SetName", "Set Name", "Entity", {In("Target", P::Entity), In("Name", P::String)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 2))
            c.GetScene().GetRegistry().Get<Name>(*e).value = c.InString(3);
    }));
    add(Pure("Entity.GetParent", "Get Parent", "Entity", {In("Target", P::Entity), Out("Parent", P::Entity), Out("Has Parent", P::Bool)},
             [](ScriptContext& c) {
                 const Entity e      = c.InEntity(0);
                 const Entity parent = Alive(c, e) ? c.GetScene().GetRegistry().Get<Hierarchy>(e).parent : NullEntity;
                 c.Out(1, parent);
                 c.Out(2, parent != NullEntity);
             }));
    add(Pure("Entity.GetChildren", "Get Children", "Entity", {In("Target", P::Entity), Out("Children", P::EntityArray)},
             [](ScriptContext& c) {
                 const Entity             e = c.InEntity(0);
                 std::vector<ScriptValue> children;
                 if (Alive(c, e))
                     for (Entity child : c.GetScene().GetRegistry().Get<Hierarchy>(e).children)
                         children.emplace_back(child);
                 c.Out(1, MakeArray(P::Entity, std::move(children)));
             }));
    add(WithParam(Pure("Entity.HasComponent", "Has Component", "Entity", {In("Target", P::Entity), Out("Result", P::Bool)},
                       [](ScriptContext& c) {
                           const Entity    e = c.InEntity(0);
                           const Registry& r = c.GetScene().GetRegistry();
                           bool            has = false;
                           if (Alive(c, e)) {
                               const std::string& kind = c.Param();
                               has = kind == "Mesh"        ? r.Has<MeshRenderer>(e)
                                     : kind == "Light"     ? r.Has<Light>(e)
                                     : kind == "RigidBody" ? r.Has<RigidBody>(e)
                                     : kind == "Collider"  ? r.Has<Collider>(e)
                                     : kind == "Character" ? r.Has<CharacterController>(e)
                                     : kind == "Camera"    ? r.Has<CameraComponent>(e)
                                     : kind == "AudioSource" ? r.Has<AudioSource>(e)
                                     : kind == "Script"    ? r.Has<ScriptComponent>(e)
                                     : kind == "Tags"      ? r.Has<Tags>(e)
                                     : kind == "NavAgent"  ? r.Has<NavAgent>(e)
                                     : kind == "AnimationController" ? r.Has<AnimationController>(e)
                                     : kind == "Decal"     ? r.Has<Decal>(e)
                                     : kind == "Sprite"    ? r.Has<Sprite>(e)
                                     : kind == "TileMap"   ? r.Has<TileMap>(e)
                                     : kind == "FogVolume" ? r.Has<FogVolume>(e)
                                     : kind == "Terrain"   ? r.Has<Terrain>(e)
                                     : kind == "MaterialOverrides" ? r.Has<MaterialOverrides>(e)
                                                           : false;
                           }
                           c.Out(1, has);
                       }),
                  ParamKind::Choice, "Component", "Mesh",
                  {"Mesh", "Light", "RigidBody", "Collider", "Character", "Camera", "AudioSource", "Script", "Tags", "NavAgent",
                   "AnimationController", "Decal", "Sprite", "TileMap", "FogVolume", "Terrain", "MaterialOverrides"}));
    add(Pure("Entity.GetRight", "Get Right Vector", "Transform", {In("Target", P::Entity), Out("Right", P::Vec3)},
             [](ScriptContext& c) {
                 if (const auto e = Target(c, 0))
                     c.Out(1, glm::normalize(glm::vec3(World(c, *e)[0])));
             }, "World +X of the entity"));
    add(Pure("Entity.GetUp", "Get Up Vector", "Transform", {In("Target", P::Entity), Out("Up", P::Vec3)}, [](ScriptContext& c) {
        if (const auto e = Target(c, 0))
            c.Out(1, glm::normalize(glm::vec3(World(c, *e)[1])));
    }, "World +Y of the entity"));

    // Other entities' scripts (variables by name, custom events).
    {
        NodeDesc get = Pure("Script.GetVariable", "Get Script Variable", "Script",  {}, [](ScriptContext& c) {
            const PinType      t = ValueParam(c.Param());
            const ScriptValue* v = c.InstanceVariable(c.InEntity(0), c.InString(1));
            c.Out(2, v && CanConvert(TypeOf(*v), t) ? Convert(*v, t) : DefaultValue(t));
            c.Out(3, v != nullptr);
        }, "A variable of another entity's script (by name)");
        get.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{In("Target", P::Entity), In("Name", P::String), Out("Value", ValueParam(n.param)),
                                        Out("Found", P::Bool)};
        };
        add(WithParam(std::move(get), ParamKind::PinType, "Type", "float"));
        NodeDesc set = Flow("Script.SetVariable", "Set Script Variable", {}, [](ScriptContext& c, int) {
            ScriptValue* v = c.InstanceVariable(c.InEntity(2), c.InString(3));
            const bool   ok = v && CanConvert(ValueParam(c.Param()), TypeOf(*v));
            if (ok)
                *v = Convert(c.In(4), TypeOf(*v));
            c.Out(5, ok);
            return 1;
        }, "Sets a variable of another entity's script (by name)");
        set.category    = "Script";
        set.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{ExecIn(), ExecOut(), In("Target", P::Entity), In("Name", P::String),
                                        In("Value", ValueParam(n.param)), Out("Success", P::Bool)};
        };
        add(WithParam(std::move(set), ParamKind::PinType, "Type", "float"));
    }
    add(WithDefaults(Action("Script.CallEvent", "Call Event on Entity", "Script",
                            {In("Target", P::Entity), In("Event", P::String), Out("Called", P::Bool)},
                            [](ScriptContext& c) { c.Out(4, c.CallEventOn(c.InEntity(2), c.InString(3))); },
                            "Runs the Custom Event of another entity's script now"),
                     {{"Event", std::string("MyEvent")}}));

    // Structs (ScriptRegistry definitions).
    {
        NodeDesc d = Pure("Struct.Make", "Make Struct", "Struct", {}, [](ScriptContext& c) {
            const std::string&     name  = c.Param();
            ScriptValue            value = MakeStruct(name);
            const ScriptStructDef* def   = ScriptRegistry::FindStruct(name);
            const std::size_t      count = def ? def->fields.size() : 0;
            for (std::size_t i = 0; i < count; ++i)
                SetStructField(value, name, def->fields[i].name, c.In(static_cast<int>(i)));
            c.Out(static_cast<int>(count), std::move(value));
        }, "A struct from its field values");
        d.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            std::vector<PinInfo> pins;
            if (const ScriptStructDef* def = ScriptRegistry::FindStruct(n.param))
                for (const ScriptStructField& f : def->fields)
                    pins.push_back(In(f.name, f.type));
            pins.push_back(Out("Struct", PinType::Struct(n.param)));
            return pins;
        };
        d.pinDefault = [](const ScriptNode& n, const PinInfo& pin) -> std::optional<ScriptValue> {
            if (const ScriptStructDef* def = ScriptRegistry::FindStruct(n.param))
                for (const ScriptStructField& f : def->fields)
                    if (f.name == pin.name)
                        return f.value;
            return std::nullopt;
        };
        d.inference = ParamInference::UserType;
        add(WithParam(std::move(d), ParamKind::StructType, "Struct", ""));

        NodeDesc b = Pure("Struct.Break", "Break Struct", "Struct", {}, [](ScriptContext& c) {
            const ScriptValue      value = c.In(0);
            const ScriptStructDef* def   = ScriptRegistry::FindStruct(c.Param());
            for (std::size_t i = 0; def && i < def->fields.size(); ++i) {
                const ScriptValue* field = StructField(value, def->fields[i].name);
                c.Out(static_cast<int>(i) + 1, field ? Convert(*field, def->fields[i].type) : def->fields[i].value);
            }
        }, "The field values of a struct");
        b.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            std::vector<PinInfo> pins{In("Struct", PinType::Struct(n.param))};
            if (const ScriptStructDef* def = ScriptRegistry::FindStruct(n.param))
                for (const ScriptStructField& f : def->fields)
                    pins.push_back(Out(f.name, f.type));
            return pins;
        };
        b.inference = ParamInference::UserType;
        add(WithParam(std::move(b), ParamKind::StructType, "Struct", ""));

        NodeDesc f = Pure("Struct.SetField", "Set Struct Field", "Struct", {}, [](ScriptContext& c) {
            const auto [name, field] = SplitDotted(c.Param());
            ScriptValue value        = c.In(0);
            SetStructField(value, name, field, c.In(1));
            c.Out(2, std::move(value));
        }, "A copy of the struct with one field changed");
        f.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const auto [name, field] = SplitDotted(n.param);
            PinType type             = PinType::Float;
            if (const ScriptStructDef* def = ScriptRegistry::FindStruct(name))
                for (const ScriptStructField& x : def->fields)
                    if (x.name == field)
                        type = x.type;
            return std::vector<PinInfo>{In("Struct", PinType::Struct(name)), In("Value", type), Out("Struct", PinType::Struct(name))};
        };
        add(WithParam(std::move(f), ParamKind::StructField, "Field", ""));
    }

    // Enums.
    {
        NodeDesc lit = Pure("Enum.Literal", "Enum Value", "Enum", {}, [](ScriptContext& c) {
            const auto [name, value] = SplitDotted(c.Param());
            c.Out(0, std::max(ScriptRegistry::EnumValueIndex(name, value), 0));
        }, "A constant enum value");
        lit.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{Out("Value", PinType::Enum(SplitDotted(n.param).first))};
        };
        add(WithParam(std::move(lit), ParamKind::EnumValue, "Value", ""));

        NodeDesc sw = Flow("Enum.Switch", "Switch on Enum", {}, [](ScriptContext& c, int) {
            const ScriptEnum*  e     = ScriptRegistry::FindEnum(c.Param());
            const std::int32_t value = c.InInt(1);
            const std::int32_t count = e ? static_cast<std::int32_t>(e->values.size()) : 0;
            return 2 + (value >= 0 && value < count ? value : count);
        }, "Continues at the output of the value (Default for unknown values)");
        sw.category    = "Enum";
        sw.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), In("Selection", PinType::Enum(n.param))};
            if (const ScriptEnum* e = ScriptRegistry::FindEnum(n.param))
                for (const std::string& v : e->values)
                    pins.push_back(ExecOut(v));
            pins.push_back(ExecOut("Default"));
            return pins;
        };
        sw.inference = ParamInference::UserType;
        add(WithParam(std::move(sw), ParamKind::EnumType, "Enum", ""));

        NodeDesc name = Pure("Enum.ToName", "Enum to Name", "Enum", {}, [](ScriptContext& c) {
            c.Out(1, ScriptRegistry::EnumValueName(c.Param(), c.InInt(0)));
        });
        name.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{In("Value", PinType::Enum(n.param)), Out("Name", P::String)};
        };
        name.inference = ParamInference::UserType;
        add(WithParam(std::move(name), ParamKind::EnumType, "Enum", ""));

        NodeDesc from = Pure("Enum.FromName", "Name to Enum", "Enum", {}, [](ScriptContext& c) {
            const std::int32_t index = ScriptRegistry::EnumValueIndex(c.Param(), c.InString(0));
            c.Out(1, std::max(index, 0));
            c.Out(2, index >= 0);
        });
        from.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{In("Name", P::String), Out("Value", PinType::Enum(n.param)), Out("Found", P::Bool)};
        };
        add(WithParam(std::move(from), ParamKind::EnumType, "Enum", ""));

        NodeDesc count = Pure("Enum.Count", "Enum Value Count", "Enum", {Out("Count", P::Int)}, [](ScriptContext& c) {
            const ScriptEnum* e = ScriptRegistry::FindEnum(c.Param());
            c.Out(0, e ? static_cast<std::int32_t>(e->values.size()) : 0);
        });
        add(WithParam(std::move(count), ParamKind::EnumType, "Enum", ""));
    }

    // Maps.
    const auto mapRead = [&](const char* type, const char* title, auto pins, auto eval, const char* tooltip = "") {
        NodeDesc d = Pure(type, title, "Map", {}, [eval](ScriptContext& c) {
            const PinType     t     = MapParam(c.Param());
            const ScriptValue value = c.In(0);
            eval(c, MapOf(value), t);
        }, tooltip);
        d.resolvePins = [pins](const ScriptGraph&, const ScriptNode& n) { return pins(MapParam(n.param)); };
        d.inference   = ParamInference::MapType;
        add(WithParam(std::move(d), ParamKind::PinType, "Map type", "map:string:int"));
    };
    mapRead("Map.Find", "Find",
            [](PinType t) {
                return std::vector<PinInfo>{In("Map", t), In("Key", KeyType(t)), Out("Value", ElementType(t)), Out("Found", P::Bool)};
            },
            [](ScriptContext& c, const ScriptMap& m, PinType t) {
                const auto it = m.items.find(c.In(1));
                c.Out(2, it != m.items.end() ? it->second : DefaultValue(ElementType(t)));
                c.Out(3, it != m.items.end());
            }, "The value stored for Key");
    mapRead("Map.Contains", "Contains Key",
            [](PinType t) { return std::vector<PinInfo>{In("Map", t), In("Key", KeyType(t)), Out("Result", P::Bool)}; },
            [](ScriptContext& c, const ScriptMap& m, PinType) { c.Out(2, m.items.contains(c.In(1))); });
    mapRead("Map.Length", "Length (map)", [](PinType t) { return std::vector<PinInfo>{In("Map", t), Out("Length", P::Int)}; },
            [](ScriptContext& c, const ScriptMap& m, PinType) { c.Out(1, static_cast<std::int32_t>(m.items.size())); });
    mapRead("Map.Keys", "Keys", [](PinType t) { return std::vector<PinInfo>{In("Map", t), Out("Keys", ArrayOf(KeyType(t)))}; },
            [](ScriptContext& c, const ScriptMap& m, PinType t) {
                std::vector<ScriptValue> keys;
                for (const auto& [k, v] : m.items)
                    keys.push_back(k);
                c.Out(1, MakeArray(KeyType(t), std::move(keys)));
            }, "All keys (sorted)");
    mapRead("Map.Values", "Values", [](PinType t) { return std::vector<PinInfo>{In("Map", t), Out("Values", ArrayOf(ElementType(t)))}; },
            [](ScriptContext& c, const ScriptMap& m, PinType t) {
                std::vector<ScriptValue> values;
                for (const auto& [k, v] : m.items)
                    values.push_back(v);
                c.Out(1, MakeArray(ElementType(t), std::move(values)));
            }, "All values (in key order)");
    const auto mapWrite = [&](const char* type, const char* title, auto data, auto run, const char* tooltip = "") {
        NodeDesc d = Flow(type, title, {}, [run](ScriptContext& c, int) {
            ScriptValue* v = c.Variable(c.Param());
            if (!v || !IsMap(TypeOf(*v))) {
                c.Error("'" + c.Param() + "' is not a map variable");
                return 1;
            }
            run(c, *v, TypeOf(*v)); // reads its inputs before changing the map
            return 1;
        }, tooltip);
        d.category    = "Map";
        d.mapVariable = true;
        d.resolvePins = [data](const ScriptGraph& g, const ScriptNode& n) {
            const PinType        t = VariableType(g, n);
            std::vector<PinInfo> pins{ExecIn(), ExecOut()};
            const std::vector<PinInfo> extra = data(IsMap(t) ? t : PinType::Map(PinType::String, PinType::Int));
            pins.insert(pins.end(), extra.begin(), extra.end());
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Variable, "Map", ""));
    };
    mapWrite("Map.Add", "Add (map)", [](PinType t) { return std::vector<PinInfo>{In("Key", KeyType(t)), In("Value", ElementType(t))}; },
             [](ScriptContext& c, ScriptValue& v, PinType t) {
                 ScriptValue key = c.In(2), value = c.In(3);
                 MutableMap(v, KeyType(t), ElementType(t)).items[std::move(key)] = std::move(value);
             }, "Stores Value for Key (replaces an existing one)");
    mapWrite("Map.Remove", "Remove (map)", [](PinType t) { return std::vector<PinInfo>{In("Key", KeyType(t)), Out("Removed", P::Bool)}; },
             [](ScriptContext& c, ScriptValue& v, PinType t) {
                 const ScriptValue key = c.In(2);
                 c.Out(3, MutableMap(v, KeyType(t), ElementType(t)).items.erase(key) > 0);
             });
    mapWrite("Map.Clear", "Clear (map)", [](PinType) { return std::vector<PinInfo>{}; },
             [](ScriptContext&, ScriptValue& v, PinType t) { MutableMap(v, KeyType(t), ElementType(t)).items.clear(); });

    // Switches, select, multi gate, retriggerable delay.
    for (const bool strings : {false, true}) {
        NodeDesc d = Flow(strings ? "Flow.SwitchString" : "Flow.SwitchInt", strings ? "Switch on String" : "Switch on Int", {},
                          [strings](ScriptContext& c, int) {
                              const std::vector<std::string> cases = SplitCases(c.Param());
                              for (std::size_t i = 0; i < cases.size(); ++i)
                                  if (strings ? c.InString(1) == cases[i] : c.InInt(1) == std::atoi(cases[i].c_str()))
                                      return 2 + static_cast<int>(i);
                              return 2 + static_cast<int>(cases.size()); // Default
                          },
                          "Continues at the matching case, else at Default");
        d.resolvePins = [strings](const ScriptGraph&, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn(), In("Selection", strings ? P::String : P::Int)};
            for (const std::string& c : SplitCases(n.param))
                pins.push_back(ExecOut(c));
            pins.push_back(ExecOut("Default"));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Cases, "Cases", strings ? "A, B, C" : "0, 1, 2"));
    }
    {
        const auto count = [](const std::string& param) { return std::clamp(SplitTypeAndCount(param, 2).second, 2, 16); };
        NodeDesc   d     = Pure("Utility.Select", "Select", "Utility", {}, [count](ScriptContext& c) {
            const int n     = count(c.Param());
            const int index = c.InInt(0);
            c.Out(n + 1, index >= 0 && index < n ? c.In(1 + index) : DefaultValue(ElementParam(c.Param())));
        }, "The option at Index (only that one is evaluated; bools pick 0 / 1)");
        d.resolvePins = [count](const ScriptGraph&, const ScriptNode& n) {
            const PinType        t = ElementParam(n.param);
            std::vector<PinInfo> pins{In("Index", P::Int)};
            for (int i = 0, c = count(n.param); i < c; ++i)
                pins.push_back(In("Option " + std::to_string(i), t));
            pins.push_back(Out("Result", t));
            return pins;
        };
        d.inference = ParamInference::PinType;
        d.infers    = [](std::string_view pin) { return pin != "Index"; };
        add(WithParam(std::move(d), ParamKind::TypeAndCount, "Type : options", "float:2"));
    }
    {
        NodeDesc d = Flow("Flow.MultiGate", "Multi Gate", {}, [](ScriptContext& c, int entry) {
            ScriptContext::NodeState& s = c.State();
            const int                 n = static_cast<int>(CountParam(c.Param(), 2, 16));
            if (entry == 1) { // Reset
                s.counter = 0;
                s.flag2   = false;
                return kScriptStop;
            }
            const std::int32_t all = (1 << n) - 1;
            if ((s.counter & all) == all) {
                if (!c.InBool(3)) // done until Reset
                    return kScriptStop;
                s.counter = 0;
            }
            if (!s.flag2) { // first run: the start index
                s.flag2 = true;
                s.value = std::clamp(c.InInt(4), 0, n - 1);
            }
            int pick = -1;
            if (c.InBool(2)) { // random among the unused outputs
                std::vector<int> unused;
                for (int i = 0; i < n; ++i)
                    if (!(s.counter & (1 << i)))
                        unused.push_back(i);
                pick = unused[std::uniform_int_distribution<std::size_t>(0, unused.size() - 1)(Rng())];
            } else {
                const int start = std::get<std::int32_t>(Convert(s.value, P::Int));
                for (int k = 0; k < n && pick < 0; ++k)
                    if (!(s.counter & (1 << ((start + k) % n))))
                        pick = (start + k) % n;
                s.value = (pick + 1) % n;
            }
            s.counter |= 1 << pick;
            return 5 + pick;
        }, "Each run fires the next unused output (or a random one); Loop starts over when all were used");
        d.resolvePins = [](const ScriptGraph&, const ScriptNode& node) {
            std::vector<PinInfo> pins{ExecIn(), ExecIn("Reset"), In("Is Random", P::Bool), In("Loop", P::Bool), In("Start Index", P::Int)};
            for (std::uint32_t i = 0, n = CountParam(node.param, 2, 16); i < n; ++i)
                pins.push_back(ExecOut("Out " + std::to_string(i)));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Count, "Outputs", "3"));
    }
    add(WithDefaults(Flow("Flow.RetriggerableDelay", "Retriggerable Delay",
                          {ExecIn(), In("Duration", P::Float), ExecOut("Completed")},
                          [](ScriptContext& c, int entry) {
                              ScriptContext::NodeState& s = c.State();
                              if (entry == kScriptResume) // only the latest trigger completes
                                  return c.ResumeData() == s.counter ? 2 : kScriptStop;
                              ++s.counter;
                              c.Suspend(std::max(c.InFloat(1), 0.0f), s.counter);
                              return kScriptStop;
                          },
                          "Continues Duration seconds after the last trigger (each trigger restarts the countdown)"),
                     {{"Duration", 1.0f}}));
    r.back().latent = true;

    // Libraries: functions of library graphs (copied into the program when compiled).
    {
        NodeDesc call = Flow("Library.Call", "Call Library Function", {}, [](ScriptContext&, int) { return 1; });
        call.category    = "Libraries";
        call.hidden      = true;
        call.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const ScriptFunction* f = ScriptRegistry::FindLibraryFunction(n.param);
            return f ? SignaturePins({ExecIn(), ExecOut()}, f->inputs, f->outputs) : std::vector<PinInfo>{ExecIn(), ExecOut()};
        };
        add(WithParam(std::move(call), ParamKind::LibraryFunction, "Function", ""));
        NodeDesc pure    = Pure("Library.CallPure", "Call Pure Library Function", "Libraries", {}, [](ScriptContext&) {});
        pure.hidden      = true;
        pure.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const ScriptFunction* f = ScriptRegistry::FindLibraryFunction(n.param);
            return f ? SignaturePins({}, f->inputs, f->outputs) : std::vector<PinInfo>{};
        };
        add(WithParam(std::move(pure), ParamKind::LibraryFunction, "Function", ""));
    }

    // Macros: Use nodes are replaced by a copy of the macro's nodes when the graph is compiled; the
    // Inputs / Outputs nodes are the tunnels inside the macro.
    {
        NodeDesc inputs;
        inputs.type        = "Macro.Inputs";
        inputs.title       = "Inputs";
        inputs.category    = "Macros";
        inputs.kind        = NodeKind::Event;
        inputs.hidden      = true;
        inputs.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            const ScriptMacro* m = g.FindMacro(n.param);
            return m ? SignaturePins({}, {}, m->inputs) : std::vector<PinInfo>{};
        };
        add(WithParam(std::move(inputs), ParamKind::Macro, "Macro", ""));
        NodeDesc outputs    = Flow("Macro.Outputs", "Outputs", {}, [](ScriptContext&, int) { return kScriptStop; });
        outputs.category    = "Macros";
        outputs.hidden      = true;
        outputs.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            const ScriptMacro* m = g.FindMacro(n.param);
            return m ? SignaturePins({}, m->outputs, {}) : std::vector<PinInfo>{};
        };
        add(WithParam(std::move(outputs), ParamKind::Macro, "Macro", ""));
        NodeDesc use    = Flow("Macro.Use", "Macro", {}, [](ScriptContext&, int) { return kScriptStop; });
        use.category    = "Macros";
        use.hidden      = true;
        use.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            const ScriptMacro* m = FindMacroRef(g, n.param);
            return m ? SignaturePins({}, m->inputs, m->outputs) : std::vector<PinInfo>{};
        };
        add(WithParam(std::move(use), ParamKind::Macro, "Macro", ""));
    }

    // Interfaces: functions any script can implement; calls go to the target's implementation.
    {
        NodeDesc call = Flow("Interface.Call", "Call Interface Function", {}, [](ScriptContext& c, int) {
            const ScriptInterfaceFunction* f = ScriptRegistry::FindInterfaceFunction(c.Param());
            if (!f) {
                c.Error("Unknown interface function '" + c.Param() + "'");
                return 1;
            }
            const int                firstOut = 3 + static_cast<int>(f->inputs.size());
            std::vector<ScriptValue> results;
            const Entity             target = c.InEntity(2);
            const bool called = c.Implements(target, SplitDotted(c.Param()).first) &&
                                c.CallFunctionOn(target, f->name, DataInputs(c, 3), results);
            for (std::size_t i = 0; i < f->outputs.size(); ++i)
                c.Out(firstOut + static_cast<int>(i), called && i < results.size() ? results[i] : DefaultValue(f->outputs[i].type));
            c.Out(firstOut + static_cast<int>(f->outputs.size()), called);
            return 1;
        }, "Runs the function on the target's script if it implements the interface; Implemented tells whether it "
           "did (else the outputs are defaults)");
        call.category    = "Interfaces";
        call.hidden      = true;
        call.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            const ScriptInterfaceFunction* f = ScriptRegistry::FindInterfaceFunction(n.param);
            std::vector<PinInfo>           pins{ExecIn(), ExecOut(), In("Target", P::Entity)};
            if (!f)
                return pins;
            pins = SignaturePins(std::move(pins), f->inputs, f->outputs);
            pins.push_back(Out("Implemented", P::Bool));
            return pins;
        };
        add(WithParam(std::move(call), ParamKind::InterfaceFunction, "Function", ""));
        add(WithParam(Pure("Interface.Implements", "Implements Interface", "Interfaces",
                           {In("Target", P::Entity), Out("Result", P::Bool)},
                           [](ScriptContext& c) { c.Out(1, c.Implements(c.InEntity(0), c.Param())); },
                           "Does the target's script implement the interface?"),
                      ParamKind::Interface, "Interface", ""));
    }

    // Event dispatchers: other scripts bind their custom events, Call runs all of them.
    {
        NodeDesc call = Flow("Dispatcher.Call", "Call Dispatcher", {ExecIn(), ExecOut()}, [](ScriptContext& c, int) {
            c.CallDispatcher(c.Param(), DataInputs(c, 2));
            return 1;
        }, "Runs every custom event bound to this dispatcher, with these arguments");
        call.category    = "Dispatchers";
        call.hidden      = true;
        call.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            const ScriptEventDecl* d = g.FindDispatcher(n.param);
            return SignaturePins({ExecIn(), ExecOut()}, d ? d->params : std::vector<ScriptParam>{}, {});
        };
        add(WithParam(std::move(call), ParamKind::Dispatcher, "Dispatcher", ""));
        const auto bind = [&](const char* type, const char* title, bool binding, const char* tooltip) {
            add(WithParam(Action(type, title, "Dispatchers", {In("Target", P::Entity), In("Event", P::String)},
                                 [binding](ScriptContext& c) {
                                     if (!c.BindDispatcher(c.InEntity(2), c.Param(), c.InString(3), binding))
                                         c.Error("Target has no script with the dispatcher '" + c.Param() + "'");
                                 }, tooltip),
                          ParamKind::Text, "Dispatcher", "OnChanged"));
        };
        bind("Dispatcher.Bind", "Bind Event to Dispatcher", true,
             "The custom event Event of this script runs whenever the target's dispatcher is called");
        bind("Dispatcher.Unbind", "Unbind Event from Dispatcher", false, "Removes a binding made by Bind");
        add(WithParam(Action("Dispatcher.UnbindAll", "Unbind All from Dispatcher", "Dispatchers", {In("Target", P::Entity)},
                             [](ScriptContext& c) {
                                 if (!c.UnbindAll(c.InEntity(2), c.Param()))
                                     c.Error("Target has no script with the dispatcher '" + c.Param() + "'");
                             }, "Removes every binding of the target's dispatcher"),
                      ParamKind::Text, "Dispatcher", "OnChanged"));
    }

    // Timelines (ScriptGraph::timelines; their nodes come from the editor's timeline list).
    {
        NodeDesc d    = Flow("Timeline.Play", "Timeline", {}, RunTimeline,
                             "Plays a timeline: Update fires every frame with the track values (latent)");
        d.category    = "Timeline";
        d.hidden      = true;
        d.latent      = true;
        d.repeats     = true;
        d.resolvePins = [](const ScriptGraph& g, const ScriptNode& n) {
            std::vector<PinInfo> pins{ExecIn("Play"),         ExecIn("Play from Start"), ExecIn("Stop"),
                                      ExecIn("Reverse"),      ExecIn("Reverse from End"), ExecIn("Set New Time"),
                                      In("New Time", P::Float), ExecOut("Update"),        ExecOut("Finished"),
                                      Out("Reversed", P::Bool), Out("Time", P::Float)};
            if (const ScriptTimeline* t = g.FindTimeline(n.param))
                for (const ScriptTimelineTrack& track : t->tracks)
                    pins.push_back(track.kind == ScriptTrackKind::Event ? ExecOut(track.name)
                                                                        : Out(track.name, track.kind == ScriptTrackKind::Vector ? P::Vec3 : P::Float));
            return pins;
        };
        add(WithParam(std::move(d), ParamKind::Timeline, "Timeline", ""));
    }

    // Tweens: latent changes over Duration seconds along an easing curve.
    {
        std::vector<std::string> eases(ScriptEaseNames().begin(), ScriptEaseNames().end());
        const auto tween = [&](const char* type, const char* title, PinInfo value, ScriptValue def,
                               std::function<ScriptValue(ScriptContext&, Entity)> current,
                               std::function<void(ScriptContext&, Entity, const ScriptValue&, const ScriptValue&, float)> apply,
                               const char* tooltip) {
            NodeDesc d = Flow(type, title, {ExecIn(), In("Target", P::Entity), value, In("Duration", P::Float), ExecOut("Completed")},
                              [current, apply](ScriptContext& c, int entry) { return RunTween(c, entry, current, apply); }, tooltip);
            d.category = "Tween";
            d.latent   = true;
            add(WithParam(WithDefaults(std::move(d), {{value.name, std::move(def)}, {"Duration", 1.0f}}), ParamKind::Choice,
                          "Ease", "Sine In Out", eases));
        };
        tween("Tween.MoveTo", "Move To", In("Location", P::Vec3), glm::vec3(0.0f),
              [](ScriptContext& c, Entity e) { return ScriptValue(glm::vec3(World(c, e)[3])); },
              [](ScriptContext& c, Entity e, const ScriptValue& a, const ScriptValue& b, float t) {
                  SetWorldPosition(c, e, glm::mix(std::get<glm::vec3>(a), std::get<glm::vec3>(Convert(b, P::Vec3)), t));
              },
              "Moves the target to a world location over Duration seconds; Completed fires at the end");
        tween("Tween.RotateTo", "Rotate To", In("Rotation", P::Vec3), glm::vec3(0.0f),
              [](ScriptContext& c, Entity e) { return ScriptValue(ToEulerDegrees(RotationOf(World(c, e)))); },
              [](ScriptContext& c, Entity e, const ScriptValue& a, const ScriptValue& b, float t) {
                  SetWorldRotation(c, e, glm::slerp(FromEulerDegrees(std::get<glm::vec3>(a)),
                                                    FromEulerDegrees(std::get<glm::vec3>(Convert(b, P::Vec3))), t));
              },
              "Turns the target to a world rotation (degrees) over Duration seconds");
        tween("Tween.ScaleTo", "Scale To", In("Scale", P::Vec3), glm::vec3(1.0f),
              [](ScriptContext& c, Entity e) { return ScriptValue(c.GetScene().GetRegistry().Get<Transform>(e).scale); },
              [](ScriptContext& c, Entity e, const ScriptValue& a, const ScriptValue& b, float t) {
                  SetLocalScale(c, e, glm::mix(std::get<glm::vec3>(a), std::get<glm::vec3>(Convert(b, P::Vec3)), t));
              },
              "Scales the target (local scale) over Duration seconds");
        NodeDesc f = Flow("Tween.Float", "Tween Float",
                          {ExecIn(), In("From", P::Float), In("To", P::Float), In("Duration", P::Float), ExecOut("Update"),
                           Out("Value", P::Float), ExecOut("Completed")},
                          [](ScriptContext& c, int entry) {
                              ScriptContext::NodeState& s = c.State();
                              if (entry == kScriptResume)
                                  return c.ResumeData();
                              if (entry == 0) {
                                  s.values = {c.InFloat(1), c.InFloat(2), c.InFloat(3)};
                                  s.time   = 0.0;
                                  c.Out(5, s.values[0]);
                                  c.SetTicking(true);
                                  return kScriptStop;
                              }
                              if (entry != kScriptTick || s.values.size() != 3)
                                  return kScriptStop;
                              s.time += c.DeltaTime();
                              const float duration = std::get<float>(s.values[2]);
                              const float alpha = duration > 0.0f ? std::min(static_cast<float>(s.time) / duration, 1.0f) : 1.0f;
                              const float from = std::get<float>(s.values[0]), to = std::get<float>(s.values[1]);
                              c.Out(5, from + (to - from) * ScriptEase(c.Param(), alpha));
                              if (alpha >= 1.0f) {
                                  c.SetTicking(false);
                                  c.PushContinuation(6);
                              }
                              return 4; // Update (then Completed)
                          },
                          "Animates Value from From to To over Duration seconds: Update every frame, then Completed");
        f.category = "Tween";
        f.latent   = true;
        f.repeats  = true;
        add(WithParam(WithDefaults(std::move(f), {{"To", 1.0f}, {"Duration", 1.0f}}), ParamKind::Choice, "Ease", "Linear", eases));
        add(WithParam(Pure("Math.Ease", "Ease", "Math|Float", {In("Alpha", P::Float), Out("Result", P::Float)},
                           [](ScriptContext& c) { c.Out(1, ScriptEase(c.Param(), c.InFloat(0))); },
                           "Easing curve: 0..1 -> 0..1 (overshoots for Back / Elastic)"),
                      ParamKind::Choice, "Ease", "Sine In Out", eases));
    }

    // Input actions / axes of the project (Project Settings -> Input).
    add(WithParam(Event("Event.InputActionPressed", "On Input Action Pressed", {}, "A key bound to the action went down"),
                  ParamKind::InputAction, "Action", "Jump"));
    add(WithParam(Event("Event.InputActionReleased", "On Input Action Released", {},
                        "The last held key bound to the action went up"),
                  ParamKind::InputAction, "Action", "Jump"));
    add(WithParam(Pure("Input.IsActionDown", "Is Action Down", "Input", {Out("Down", P::Bool)},
                       [](ScriptContext& c) {
                           const InputActionBinding* a = c.Inputs().FindAction(c.Param());
                           if (!a)
                               c.Error("Unknown input action '" + c.Param() + "'");
                           const Input* in = c.GetInput();
                           c.Out(0, in && a && std::ranges::any_of(a->keys, [&](const std::string& k) { return QueryKey(*in, k, KeyQuery::Down); }));
                       }, "Is a key bound to the action held?"),
                  ParamKind::InputAction, "Action", "Jump"));
    add(WithParam(Pure("Input.GetAxis", "Get Axis Value", "Input", {Out("Value", P::Float)},
                       [](ScriptContext& c) {
                           const InputAxisBinding* a = c.Inputs().FindAxis(c.Param());
                           if (!a)
                               c.Error("Unknown input axis '" + c.Param() + "'");
                           float value = 0.0f;
                           if (const Input* in = c.GetInput(); in && a)
                               for (const InputAxisKey& k : a->keys)
                                   value += k.scale * KeyStrength(*in, k.key);
                           c.Out(0, std::clamp(value, -1.0f, 1.0f));
                       }, "Sum of the scales of the held keys of the axis, -1..1; gamepad sticks and triggers count as far as they are pushed"),
                  ParamKind::InputAxis, "Axis", "MoveForward"));

    // Save games: slots (files) of key -> value pairs.
    {
        NodeDesc set = Action("SaveGame.SetValue", "Set Save Value", "Save Game",
                              {In("Slot", P::String), In("Key", P::String), In("Value", P::Float)}, [](ScriptContext& c) {
                                  c.SaveSet(c.InString(2), c.InString(3), c.In(4), ValueParam(c.Param()));
                              }, "Stores a value in the slot (in memory until Save Game)");
        set.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{ExecIn(), ExecOut(), In("Slot", P::String), In("Key", P::String), In("Value", ValueParam(n.param))};
        };
        set.inference = ParamInference::PinType;
        set.infers    = [](std::string_view pin) { return pin == "Value"; };
        add(WithParam(WithDefaults(std::move(set), {{"Slot", std::string("Save1")}}), ParamKind::PinType, "Type", "float"));
        NodeDesc get = Pure("SaveGame.GetValue", "Get Save Value", "Save Game", {}, [](ScriptContext& c) {
            const PinType type  = ValueParam(c.Param());
            const auto    value = c.SaveGet(c.InString(0), c.InString(1), type);
            c.Out(2, value ? *value : DefaultValue(type));
            c.Out(3, value.has_value());
        }, "A value of the slot (loads the slot file the first time)");
        get.resolvePins = [](const ScriptGraph&, const ScriptNode& n) {
            return std::vector<PinInfo>{In("Slot", P::String), In("Key", P::String), Out("Value", ValueParam(n.param)), Out("Found", P::Bool)};
        };
        get.inference = ParamInference::PinType;
        get.infers    = [](std::string_view pin) { return pin == "Value"; };
        add(WithParam(WithDefaults(std::move(get), {{"Slot", std::string("Save1")}}), ParamKind::PinType, "Type", "float"));
        const auto slotAction = [&](const char* type, const char* title, std::function<bool(ScriptContext&, const std::string&)> run,
                                    const char* tooltip) {
            add(WithDefaults(Action(type, title, "Save Game", {In("Slot", P::String), Out("Success", P::Bool)},
                                    [run](ScriptContext& c) { c.Out(3, run(c, c.InString(2))); }, tooltip),
                             {{"Slot", std::string("Save1")}}));
        };
        slotAction("SaveGame.Save", "Save Game to Slot", [](ScriptContext& c, const std::string& slot) { return c.SaveWrite(slot); },
                   "Writes the slot's values to its file");
        slotAction("SaveGame.Load", "Load Game from Slot", [](ScriptContext& c, const std::string& slot) { return c.SaveRead(slot); },
                   "Reads the slot's file (replacing values set since)");
        slotAction("SaveGame.Delete", "Delete Save Slot", [](ScriptContext& c, const std::string& slot) { return c.SaveDelete(slot); },
                   "Removes the slot's file and values");
        add(Pure("SaveGame.ListSlots", "Get Save Slots", "Save Game", {Out("Slots", P::StringArray)},
                 [](ScriptContext& c) {
                     std::vector<ScriptValue> names;
                     for (std::string& n : c.SaveSlots())
                         names.emplace_back(std::move(n));
                     c.Out(0, MakeArray(P::String, std::move(names)));
                 }, "The slots that have a save file (load menus)"));
        add(WithDefaults(Pure("SaveGame.Exists", "Does Save Slot Exist", "Save Game", {In("Slot", P::String), Out("Exists", P::Bool)},
                              [](ScriptContext& c) { c.Out(1, c.SaveExists(c.InString(0))); }, "Is there a file for the slot?"),
                         {{"Slot", std::string("Save1")}}));
        add(WithDefaults(Pure("SaveGame.SlotVersion", "Get Save Slot Version", "Save Game",
                              {In("Slot", P::String), Out("Version", P::Int), Out("Exists", P::Bool), Out("Compatible", P::Bool)},
                              [](ScriptContext& c) {
                                  const std::optional<std::uint32_t> v = c.SaveSlotVersion(c.InString(0));
                                  c.Out(1, static_cast<std::int32_t>(v.value_or(0)));
                                  c.Out(2, v.has_value());
                                  c.Out(3, v.has_value() && *v <= c.SaveVersion());
                              }, "The save version the slot was written with; Compatible: this game can load it "
                                 "(older slots are migrated)"),
                         {{"Slot", std::string("Save1")}}));
        add(Pure("SaveGame.GameVersion", "Get Save Game Version", "Save Game", {Out("Version", P::Int)},
                 [](ScriptContext& c) { c.Out(0, static_cast<std::int32_t>(c.SaveVersion())); },
                 "The game's current save version (project settings)"));
        const auto variables = [&](const char* type, const char* title, bool save, const char* tooltip) {
            add(WithDefaults(Action(type, title, "Save Game", {In("Slot", P::String), In("Prefix", P::String), Out("Success", P::Bool)},
                                    [save](ScriptContext& c) {
                                        const std::string slot = c.InString(2), prefix = c.InString(3);
                                        bool ok = save || c.SaveRead(slot);
                                        for (const ScriptVariable& v : c.Graph().variables) {
                                            ScriptValue* value = c.Variable(v.name); // entities: by UUID
                                            if (!value)
                                                continue;
                                            if (save)
                                                c.SaveSet(slot, prefix + v.name, *value, v.type);
                                            else if (const auto stored = c.SaveGet(slot, prefix + v.name, v.type))
                                                *value = *stored;
                                        }
                                        if (save)
                                            ok = c.SaveWrite(slot);
                                        c.Out(4, ok);
                                    }, tooltip),
                             {{"Slot", std::string("Save1")}}));
        };
        variables("SaveGame.SaveVariables", "Save Variables", true,
                  "Stores all variables of this script (keys Prefix + name; entities by UUID) and writes the slot");
        variables("SaveGame.LoadVariables", "Load Variables", false,
                  "Reads the slot and sets this script's variables stored by Save Variables");
    }

    // Options: the player's own settings (stored per user; the player's Options menu shows the same).
    {
        const auto options = [](ScriptContext& c) -> GameOptions* {
            GameOptions* o = c.Options();
            if (!o)
                c.Error("No game options here (only in the player and while playing in the editor)");
            return o;
        };
        const auto setter = [&](const char* type, const char* title, PinInfo value, auto apply, const char* tooltip) {
            add(Action(type, title, "Options", {std::move(value)}, [options, apply](ScriptContext& c) {
                if (GameOptions* o = options(c)) {
                    apply(c, o->Edit());
                    o->Changed();
                }
            }, tooltip));
        };
        setter("Options.SetFullscreen", "Set Fullscreen", In("Fullscreen", P::Bool),
               [](ScriptContext& c, UserSettings& u) { u.fullscreen = c.InBool(2); }, "Fullscreen or windowed");
        setter("Options.SetVSync", "Set VSync", In("VSync", P::Bool),
               [](ScriptContext& c, UserSettings& u) { u.vsync = c.InBool(2); }, "Wait for the display (no tearing)");
        setter("Options.SetGraphicsQuality", "Set Graphics Quality", In("Quality", P::Int),
               [](ScriptContext& c, UserSettings& u) { u.graphicsQuality = static_cast<std::uint32_t>(std::clamp(c.InInt(2), 0, 2)); },
               "0 low (integrated GPUs), 1 medium, 2 high (the level's settings)");
        setter("Options.SetDynamicResolution", "Set Dynamic Resolution", In("Target FPS", P::Int),
               [](ScriptContext& c, UserSettings& u) { u.dynamicFps = static_cast<std::uint32_t>(std::clamp(c.InInt(2), 0, 1000)); },
               "Lowers the render resolution when the GPU cannot keep this frame rate (needs TAA); 0 turns it off");
        setter("Options.SetShadowQuality", "Set Shadow Quality", In("Quality", P::Int),
               [](ScriptContext& c, UserSettings& u) { u.shadowQuality = static_cast<std::uint32_t>(std::clamp(c.InInt(2), 0, 3)); },
               "0 off, 1 low, 2 medium, 3 high");
        setter("Options.SetAmbientOcclusion", "Set Ambient Occlusion", In("Enabled", P::Bool),
               [](ScriptContext& c, UserSettings& u) { u.ambientOcclusion = c.InBool(2); }, "Screen-space ambient occlusion");
        setter("Options.SetBloom", "Set Bloom", In("Enabled", P::Bool),
               [](ScriptContext& c, UserSettings& u) { u.bloom = c.InBool(2); }, "Glow around bright areas");
        // Levels as in Set Shadow Quality, -1: as Set Graphics Quality has it.
        const auto topicParam = [](NodeDesc desc) {
            std::vector<std::string> topics;
            for (std::size_t i = 0; i < kGraphicsTopicCount; ++i)
                topics.emplace_back(ToString(static_cast<GraphicsTopic>(i)));
            return WithParam(std::move(desc), ParamKind::Choice, "Topic", "shadows", std::move(topics));
        };
        add(topicParam(WithDefaults(Action("Options.SetDetail", "Set Graphics Detail", "Options", {In("Level", P::Int)},
                                           [options](ScriptContext& c) {
                                               const auto topic = GraphicsTopicFromString(c.Param());
                                               if (!topic)
                                                   return c.Error("Unknown graphics topic '" + c.Param() + "'");
                                               if (GameOptions* o = options(c)) {
                                                   o->Edit().details[*topic] = Sanitized(*topic, static_cast<DetailLevel>(std::clamp(c.InInt(2), -1, 3) + 1));
                                                   o->Changed();
                                               }
                                           }, "One topic of the graphics: -1 as the quality level, 0 off, 1 low, 2 medium, 3 high (the level's "
                                              "settings). Fog and antiAliasing are only off or on, meshDetail has no off"),
                                    {{"Level", -1}})));
        add(topicParam(Pure("Options.GetDetail", "Get Graphics Detail", "Options", {Out("Level", P::Int), Out("Shown Level", P::Int)},
                            [options](ScriptContext& c) {
                                const UserSettings u     = options(c) ? c.Options()->Values() : UserSettings{};
                                const auto         topic = GraphicsTopicFromString(c.Param()).value_or(GraphicsTopic::Shadows);
                                const DetailLevel  level = u.details[topic];
                                const DetailLevel  shown = level == DetailLevel::Auto ? LevelOf(topic, static_cast<GraphicsQuality>(u.graphicsQuality)) : level;
                                c.Out(0, static_cast<std::int32_t>(level) - 1);
                                c.Out(1, static_cast<std::int32_t>(shown) - 1);
                            }, "The chosen level of a graphics topic (-1: as the quality level) and the one that results from it")));
        add(Pure("Options.GetGraphics", "Get Graphics Options", "Options",
                 {Out("Fullscreen", P::Bool), Out("VSync", P::Bool), Out("Shadow Quality", P::Int), Out("Ambient Occlusion", P::Bool),
                  Out("Bloom", P::Bool), Out("Quality", P::Int), Out("Dynamic Resolution FPS", P::Int)},
                 [options](ScriptContext& c) {
                     const UserSettings u = options(c) ? c.Options()->Values() : UserSettings{};
                     c.Out(0, u.fullscreen);
                     c.Out(1, u.vsync);
                     c.Out(2, static_cast<std::int32_t>(u.shadowQuality));
                     c.Out(3, u.ambientOcclusion);
                     c.Out(4, u.bloom);
                     c.Out(5, static_cast<std::int32_t>(u.graphicsQuality));
                     c.Out(6, static_cast<std::int32_t>(u.dynamicFps));
                 }, "The current graphics options"));
        add(busParam(WithDefaults(Action("Options.SetVolume", "Set Volume Option", "Options", {In("Volume", P::Float)},
                                         [options, bus](ScriptContext& c) {
                                             if (GameOptions* o = options(c)) {
                                                 o->Edit().audio.volume[static_cast<std::size_t>(bus(c, AudioBus::Music))] =
                                                     std::clamp(c.InFloat(2), 0.0f, 4.0f);
                                                 o->Changed();
                                             }
                                         }, "A mixer bus volume the player chose (kept by Save Options)"),
                                  {{"Volume", 1.0f}}),
                     "music"));
        add(busParam(Pure("Options.GetVolume", "Get Volume Option", "Options", {Out("Volume", P::Float)},
                          [options, bus](ScriptContext& c) {
                              c.Out(0, options(c) ? c.Options()->Values().audio.volume[static_cast<std::size_t>(bus(c, AudioBus::Music))]
                                                  : 1.0f);
                          }, "A mixer bus volume of the options"),
                     "music"));
        add(Action("Options.Save", "Save Options", "Options", {Out("Success", P::Bool)},
                   [options](ScriptContext& c) { c.Out(2, options(c) && c.Options()->Save()); },
                   "Writes the options (they are loaded again at the next start)"));
        add(Action("Options.Reset", "Reset Options", "Options", {}, [options](ScriptContext& c) {
            if (GameOptions* o = options(c)) {
                o->ResetToDefaults();
                o->Changed();
            }
        }, "Back to the project's defaults (including key bindings)"));

        // Key remapping (input actions of the project settings).
        add(WithParam(WithDefaults(Action("Input.RemapAction", "Remap Input Action", "Input",
                                          {In("Index", P::Int), In("Key", P::String), Out("Success", P::Bool),
                                           Out("Conflicts", P::StringArray)},
                                          [options](ScriptContext& c) {
                                              GameOptions*      o   = options(c);
                                              const std::string key = c.InString(3);
                                              const bool known = key.empty() || std::ranges::find(BindableKeyNames(), key) != BindableKeyNames().end();
                                              if (o && !known)
                                                  c.Error("Unknown key '" + key + "'");
                                              const bool ok = o && known && o->RemapAction(c.Param(), static_cast<std::size_t>(std::max(c.InInt(2), 0)), key);
                                              if (ok)
                                                  o->Changed();
                                              std::vector<ScriptValue> conflicts;
                                              bool figure = false; // the game shows one: its keys count, too
                                              c.GetScene().GetRegistry().ViewOf<PlayerController>().Each([&](Entity, const PlayerController&) { figure = true; });
                                              if (ok)
                                                  for (std::string& n : o->Conflicts(key, c.Param(), figure))
                                                      conflicts.emplace_back(std::move(n));
                                              c.Out(4, ok);
                                              c.Out(5, MakeArray(P::String, std::move(conflicts)));
                                          }, "Binds key Index of the action (Index = key count: adds one; empty Key: removes it); "
                                             "Conflicts: other actions / axes using the key. The ready-made figure's actions: Figure Forward / Back / "
                                             "Left / Right / Jump / Run / Crouch"),
                                   {{"Key", std::string("Space")}}),
                      ParamKind::InputAction, "Action", "Jump"));
        add(WithParam(Pure("Input.GetActionKeys", "Get Action Keys", "Input", {Out("Keys", P::StringArray)},
                           [options](ScriptContext& c) {
                               std::vector<ScriptValue> keys;
                               const InputMap map = c.Options() ? c.Options()->Input() : WithFigureActions(c.Inputs());
                               if (const InputActionBinding* a = map.FindAction(c.Param()))
                                   for (const std::string& k : a->keys)
                                       keys.emplace_back(k);
                               c.Out(0, MakeArray(P::String, std::move(keys)));
                               (void)options;
                           }, "The keys bound to the action (with the player's remapping)"),
                      ParamKind::InputAction, "Action", "Jump"));
        add(Action("Input.ResetBindings", "Reset Key Bindings", "Input", {}, [options](ScriptContext& c) {
            if (GameOptions* o = options(c)) {
                o->ResetInput();
                o->Changed();
            }
        }, "Back to the project's key bindings"));
        add(Pure("Input.AnyKeyPressed", "Get Pressed Key", "Input", {Out("Key", P::String), Out("Pressed", P::Bool)},
                 [](ScriptContext& c) {
                     std::string key;
                     if (const Input* in = c.GetInput())
                         for (const std::string& name : BindableKeyNames())
                             if (QueryKey(*in, name, KeyQuery::Pressed)) {
                                 key = name;
                                 break;
                             }
                     c.Out(0, key);
                     c.Out(1, !key.empty());
                 }, "A key (or mouse or gamepad button) that went down this frame: for \"press a key\" remapping screens"));
    }

    // Levels.
    add(WithDefaults(Action("Game.OpenLevel", "Open Level", "Game", {In("Scene", P::String)},
                            [](ScriptContext& c) { c.RequestLevel(c.InString(2), false); },
                            "Loads a scene file (relative to the project) after this frame; scripts restart"),
                     {{"Scene", std::string("Content/Scenes/Main.scene.json")}}));
    add(Action("Game.Quit", "Quit Game", "Game", {}, [](ScriptContext& c) { c.RequestLevel({}, true); },
               "Ends the game after this frame (in the editor: stops playing)"));
    add(Pure("Game.CurrentLevel", "Get Current Level", "Game", {Out("Scene", P::String)},
             [](ScriptContext& c) { c.Out(0, c.CurrentLevel()); }, "The scene file being played"));
    add(Pure("Game.IsDlcInstalled", "Is DLC Installed", "Game", {In("Name", P::String), Out("Installed", P::Bool)},
             [](ScriptContext& c) {
                 // Content/DLC/<name>/ holds files: from its pak, or the folder itself during development.
                 const std::string name = c.InString(0);
                 c.Out(0, IsValidProjectName(name) &&
                              !Vfs::ListFiles(std::filesystem::path("Content/DLC") / PathFromUtf8(name), true).empty());
             },
             "Whether the player has the DLC (Content/DLC/<name>, packaged as DLC_<name>.upak). Ask before opening its levels; "
             "keep the answer in a variable instead of asking every frame"));

    // Level streaming: sub-levels added to / removed from the running scene (LevelStreamer).
    // Latent: they wait (re-checked every update) until the level is in / out of the scene.
    for (const bool load : {true, false}) {
        NodeDesc d = Flow(load ? "Level.LoadStream" : "Level.UnloadStream", load ? "Load Stream Level" : "Unload Stream Level",
                          {ExecIn(), In("Level", P::String), ExecOut("Completed")},
                          [load](ScriptContext& c, int entry) {
                              ScriptContext::NodeState& s        = c.State();
                              LevelStreamer*            streamer = c.Streaming();
                              if (!streamer) {
                                  s.flag = false;
                                  c.Error("Level streaming is not available here");
                                  return kScriptStop;
                              }
                              const std::string level = c.InString(1);
                              if (level.empty()) {
                                  s.flag = false;
                                  c.Error("No level given");
                                  return kScriptStop;
                              }
                              if (entry != kScriptResume) {
                                  if (s.flag) // already waiting: ignored (like Delay)
                                      return kScriptStop;
                                  if (load)
                                      streamer->Load(PathFromUtf8(level));
                                  else
                                      streamer->Unload(PathFromUtf8(level));
                              }
                              const LevelState state = streamer->State(PathFromUtf8(level));
                              const bool done = load ? state == LevelState::Loaded
                                                     : state == LevelState::Unloaded || state == LevelState::Failed;
                              if (done) {
                                  s.flag = false;
                                  return 2;
                              }
                              if (load && state == LevelState::Failed && entry == kScriptResume) { // a new try failed
                                  s.flag = false;
                                  c.Error("Stream level failed to load: " + level);
                                  return kScriptStop;
                              }
                              s.flag = true;
                              c.Suspend(0.0f, 0); // checked again on the next update
                              return kScriptStop;
                          },
                          load ? "Adds a scene file (relative to the project) to the running scene and continues once it is there"
                               : "Removes a streamed level again (unless a streaming volume still wants it) and continues once it is gone");
        d.category = "Level";
        add(WithDefaults(std::move(d), {{"Level", std::string("Content/Scenes/Sub.scene.json")}}));
        r.back().latent = true;
    }
    add(WithDefaults(Pure("Level.IsLoaded", "Is Level Loaded", "Level", {In("Level", P::String), Out("Loaded", P::Bool)},
                          [](ScriptContext& c) {
                              LevelStreamer* streamer = c.Streaming();
                              c.Out(1, streamer && streamer->IsLoaded(PathFromUtf8(c.InString(0))));
                          },
                          "The streamed level is in the scene"),
                     {{"Level", std::string("Content/Scenes/Sub.scene.json")}}));
    // --- Utilities (Phase 36) ------------------------------------------------------------------
    // Math: float.
    const auto unary = [&](const char* type, const char* title, float (*fn)(float), const char* tooltip = "") {
        add(Pure(type, title, "Math|Float", {In("Value", P::Float), Out("Result", P::Float)},
                 [fn](ScriptContext& c) { c.Out(1, fn(c.InFloat(0))); }, tooltip));
    };
    unary("Math.Ceil", "Ceil", [](float x) { return std::ceil(x); });
    unary("Math.Frac", "Frac", [](float x) { return x - std::floor(x); }, "The fractional part (x - floor(x))");
    unary("Math.Sign", "Sign", [](float x) { return x > 0.0f ? 1.0f : x < 0.0f ? -1.0f : 0.0f; });
    unary("Math.Tan", "Tan (radians)", [](float x) { return std::tan(x); });
    unary("Math.Exp", "Exp", [](float x) { return std::exp(x); });
    unary("Math.Log", "Log (natural)", [](float x) { return x > 0.0f ? std::log(x) : 0.0f; }, "0 for x <= 0");
    unary("Math.DegToRad", "Degrees to Radians", [](float x) { return glm::radians(x); });
    unary("Math.RadToDeg", "Radians to Degrees", [](float x) { return glm::degrees(x); });
    add(Pure("Math.Atan2", "Atan2 (radians)", "Math|Float", {In("Y", P::Float), In("X", P::Float), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(2, std::atan2(c.InFloat(0), c.InFloat(1))); }));
    add(WithDefaults(Pure("Math.MapRange", "Map Range", "Math|Float",
                          {In("Value", P::Float), In("In Min", P::Float), In("In Max", P::Float), In("Out Min", P::Float),
                           In("Out Max", P::Float), In("Clamped", P::Bool), Out("Result", P::Float)},
                          [](ScriptContext& c) {
                              const float span = c.InFloat(2) - c.InFloat(1);
                              float       t    = span != 0.0f ? (c.InFloat(0) - c.InFloat(1)) / span : 0.0f;
                              if (c.InBool(5))
                                  t = std::clamp(t, 0.0f, 1.0f);
                              c.Out(6, c.InFloat(3) + (c.InFloat(4) - c.InFloat(3)) * t);
                          }, "Value from [In Min, In Max] to [Out Min, Out Max] (clamped to the output range if asked)"),
                     {{"In Max", 1.0f}, {"Out Max", 1.0f}, {"Clamped", true}}));
    add(WithDefaults(Pure("Math.Wrap", "Wrap", "Math|Float", {In("Value", P::Float), In("Min", P::Float), In("Max", P::Float), Out("Result", P::Float)},
                          [](ScriptContext& c) {
                              const float lo = c.InFloat(1), range = c.InFloat(2) - lo;
                              c.Out(3, range > 0.0f ? lo + (c.InFloat(0) - lo - range * std::floor((c.InFloat(0) - lo) / range)) : lo);
                          }, "Value wrapped into [Min, Max) (angles: 0, 360)"),
                     {{"Max", 360.0f}}));
    add(WithDefaults(Pure("Math.Snap", "Snap to Grid", "Math|Float", {In("Value", P::Float), In("Grid", P::Float), Out("Result", P::Float)},
                          [](ScriptContext& c) {
                              const float g = c.InFloat(1);
                              c.Out(2, g > 0.0f ? std::round(c.InFloat(0) / g) * g : c.InFloat(0));
                          }),
                     {{"Grid", 1.0f}}));
    add(WithDefaults(Pure("Math.InterpTo", "Interp To (float)", "Math|Float",
                          {In("Current", P::Float), In("Target", P::Float), In("Delta Seconds", P::Float), In("Speed", P::Float),
                           Out("Result", P::Float)},
                          [](ScriptContext& c) {
                              const float cur = c.InFloat(0), target = c.InFloat(1), speed = c.InFloat(3);
                              c.Out(4, speed <= 0.0f ? target : cur + (target - cur) * std::clamp(c.InFloat(2) * speed, 0.0f, 1.0f));
                          }, "Moves Current towards Target, faster when far away (Speed 0: jumps)"),
                     {{"Speed", 5.0f}}));
    add(WithDefaults(Pure("Math.NearlyEqual", "Nearly Equal (float)", "Logic",
                          {In("A", P::Float), In("B", P::Float), In("Tolerance", P::Float), Out("Result", P::Bool)},
                          [](ScriptContext& c) { c.Out(3, std::abs(c.InFloat(0) - c.InFloat(1)) <= std::abs(c.InFloat(2))); }),
                     {{"Tolerance", 1e-4f}}));
    add(WithDefaults(Pure("Math.InRange", "In Range (float)", "Logic",
                          {In("Value", P::Float), In("Min", P::Float), In("Max", P::Float), Out("Result", P::Bool)},
                          [](ScriptContext& c) { c.Out(3, c.InFloat(0) >= c.InFloat(1) && c.InFloat(0) <= c.InFloat(2)); },
                          "Min <= Value <= Max"),
                     {{"Max", 1.0f}}));
    // Math: int.
    add(Pure("Math.MinInt", "Min (int)", "Math|Int", {In("A", P::Int), In("B", P::Int), Out("Result", P::Int)},
             [](ScriptContext& c) { c.Out(2, std::min(c.InInt(0), c.InInt(1))); }));
    add(Pure("Math.MaxInt", "Max (int)", "Math|Int", {In("A", P::Int), In("B", P::Int), Out("Result", P::Int)},
             [](ScriptContext& c) { c.Out(2, std::max(c.InInt(0), c.InInt(1))); }));
    add(Pure("Math.AbsInt", "Abs (int)", "Math|Int", {In("Value", P::Int), Out("Result", P::Int)}, [](ScriptContext& c) {
        const std::int32_t v = c.InInt(0);
        c.Out(1, v == std::numeric_limits<std::int32_t>::min() ? std::numeric_limits<std::int32_t>::max() : std::abs(v));
    }));
    add(Pure("Math.ClampInt", "Clamp (int)", "Math|Int", {In("Value", P::Int), In("Min", P::Int), In("Max", P::Int), Out("Result", P::Int)},
             [](ScriptContext& c) { c.Out(3, std::clamp(c.InInt(0), c.InInt(1), std::max(c.InInt(1), c.InInt(2)))); }));
    // Comparisons.
    add(Pure("Compare.NotEqualInt", "!= (int)", "Logic", {In("A", P::Int), In("B", P::Int), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InInt(0) != c.InInt(1)); }));
    add(Pure("Compare.LessEqualInt", "<= (int)", "Logic", {In("A", P::Int), In("B", P::Int), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InInt(0) <= c.InInt(1)); }));
    add(Pure("Compare.GreaterEqualInt", ">= (int)", "Logic", {In("A", P::Int), In("B", P::Int), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InInt(0) >= c.InInt(1)); }));
    add(Pure("Compare.NotEqualFloat", "!= (float)", "Logic", {In("A", P::Float), In("B", P::Float), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, std::abs(c.InFloat(0) - c.InFloat(1)) > 1e-4f); }));
    add(Pure("Compare.EqualBool", "== (bool)", "Logic", {In("A", P::Bool), In("B", P::Bool), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InBool(0) == c.InBool(1)); }));
    const auto lower = [](std::string text) {
        std::ranges::transform(text, text.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return text;
    };
    add(Pure("Compare.EqualString", "== (string)", "Logic",
             {In("A", P::String), In("B", P::String), In("Ignore Case", P::Bool), Out("Result", P::Bool)},
             [lower](ScriptContext& c) {
                 c.Out(3, c.InBool(2) ? lower(c.InString(0)) == lower(c.InString(1)) : c.InString(0) == c.InString(1));
             }));

    // Vectors.
    add(Pure("Vector.Negate", "Negate (vector)", "Math|Vector", {In("Vector", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) { c.Out(1, -c.InVec3(0)); }));
    add(Pure("Vector.Multiply", "* (vector, per component)", "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) { c.Out(2, c.InVec3(0) * c.InVec3(1)); }));
    add(Pure("Vector.Divide", "/ (vector, per component)", "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) {
                 const glm::vec3 a = c.InVec3(0), b = c.InVec3(1);
                 c.Out(2, glm::vec3(b.x != 0.0f ? a.x / b.x : 0.0f, b.y != 0.0f ? a.y / b.y : 0.0f, b.z != 0.0f ? a.z / b.z : 0.0f));
             }, "0 where B is 0"));
    add(Pure("Vector.LengthSquared", "Vector Length Squared", "Math|Vector", {In("Vector", P::Vec3), Out("Result", P::Float)},
             [](ScriptContext& c) { c.Out(1, glm::dot(c.InVec3(0), c.InVec3(0))); }));
    add(Pure("Vector.Reflect", "Reflect", "Math|Vector", {In("Direction", P::Vec3), In("Normal", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) {
                 const glm::vec3 n = c.InVec3(1);
                 const float     l = glm::length(n);
                 c.Out(2, l > 1e-8f ? glm::reflect(c.InVec3(0), n / l) : c.InVec3(0));
             }, "Direction mirrored at the surface with this normal"));
    add(Pure("Vector.Project", "Project onto", "Math|Vector", {In("Vector", P::Vec3), In("Target", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) {
                 const glm::vec3 t = c.InVec3(1);
                 const float     d = glm::dot(t, t);
                 c.Out(2, d > 1e-12f ? t * (glm::dot(c.InVec3(0), t) / d) : glm::vec3(0.0f));
             }));
    add(Pure("Vector.Angle", "Angle Between (degrees)", "Math|Vector", {In("A", P::Vec3), In("B", P::Vec3), Out("Degrees", P::Float)},
             [](ScriptContext& c) {
                 const float la = glm::length(c.InVec3(0)), lb = glm::length(c.InVec3(1));
                 const float cosine = la > 1e-8f && lb > 1e-8f ? glm::dot(c.InVec3(0), c.InVec3(1)) / (la * lb) : 1.0f;
                 c.Out(2, glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))));
             }));
    add(Pure("Vector.Rotate", "Rotate Vector", "Math|Vector", {In("Vector", P::Vec3), In("Rotation", P::Vec3), Out("Result", P::Vec3)},
             [](ScriptContext& c) { c.Out(2, FromEulerDegrees(c.InVec3(1)) * c.InVec3(0)); }, "Rotation in Euler degrees"));
    add(Pure("Vector.Direction", "Direction (From -> To)", "Math|Vector", {In("From", P::Vec3), In("To", P::Vec3), Out("Direction", P::Vec3)},
             [](ScriptContext& c) {
                 const glm::vec3 d = c.InVec3(1) - c.InVec3(0);
                 const float     l = glm::length(d);
                 c.Out(2, l > 1e-8f ? d / l : glm::vec3(0.0f));
             }, "Unit vector from From to To (0 when they coincide)"));
    add(WithDefaults(Pure("Vector.InterpTo", "Interp To (vector)", "Math|Vector",
                          {In("Current", P::Vec3), In("Target", P::Vec3), In("Delta Seconds", P::Float), In("Speed", P::Float),
                           Out("Result", P::Vec3)},
                          [](ScriptContext& c) {
                              const float speed = c.InFloat(3);
                              c.Out(4, speed <= 0.0f ? c.InVec3(1)
                                                     : glm::mix(c.InVec3(0), c.InVec3(1), std::clamp(c.InFloat(2) * speed, 0.0f, 1.0f)));
                          }),
                     {{"Speed", 5.0f}}));
    add(Pure("Vector.RandomUnit", "Random Unit Vector", "Math|Vector", {Out("Result", P::Vec3)}, [](ScriptContext& c) {
        std::normal_distribution<float> n;
        glm::vec3                       v(n(Rng()), n(Rng()), n(Rng()));
        const float                     l = glm::length(v);
        c.Out(0, l > 1e-6f ? v / l : glm::vec3(0.0f, 1.0f, 0.0f));
    }));
    add(WithDefaults(Pure("Vector.IsNearlyZero", "Is Nearly Zero (vector)", "Math|Vector",
                          {In("Vector", P::Vec3), In("Tolerance", P::Float), Out("Result", P::Bool)},
                          [](ScriptContext& c) { c.Out(2, glm::length(c.InVec3(0)) <= std::abs(c.InFloat(1))); }),
                     {{"Tolerance", 1e-4f}}));

    // Strings.
    add(Pure("String.Length", "Length (string)", "String", {In("Text", P::String), Out("Length", P::Int)},
             [](ScriptContext& c) { c.Out(1, static_cast<std::int32_t>(c.InString(0).size())); }, "In bytes (UTF-8)"));
    add(Pure("String.Contains", "Contains (string)", "String",
             {In("Text", P::String), In("Part", P::String), In("Ignore Case", P::Bool), Out("Result", P::Bool)},
             [lower](ScriptContext& c) {
                 const std::string t = c.InBool(2) ? lower(c.InString(0)) : c.InString(0);
                 const std::string p = c.InBool(2) ? lower(c.InString(1)) : c.InString(1);
                 c.Out(3, t.find(p) != std::string::npos);
             }));
    add(Pure("String.StartsWith", "Starts With", "String", {In("Text", P::String), In("Prefix", P::String), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InString(0).starts_with(c.InString(1))); }));
    add(Pure("String.EndsWith", "Ends With", "String", {In("Text", P::String), In("Suffix", P::String), Out("Result", P::Bool)},
             [](ScriptContext& c) { c.Out(2, c.InString(0).ends_with(c.InString(1))); }));
    add(Pure("String.Replace", "Replace", "String", {In("Text", P::String), In("From", P::String), In("To", P::String), Out("Result", P::String)},
             [](ScriptContext& c) {
                 std::string       text = c.InString(0);
                 const std::string from = c.InString(1), to = c.InString(2);
                 if (!from.empty())
                     for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
                         text.replace(at, from.size(), to);
                 c.Out(3, std::move(text));
             }, "Every occurrence"));
    add(Pure("String.ToUpper", "To Upper", "String", {In("Text", P::String), Out("Result", P::String)}, [](ScriptContext& c) {
        std::string t = c.InString(0);
        std::ranges::transform(t, t.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        c.Out(1, std::move(t));
    }, "ASCII letters"));
    add(Pure("String.ToLower", "To Lower", "String", {In("Text", P::String), Out("Result", P::String)},
             [lower](ScriptContext& c) { c.Out(1, lower(c.InString(0))); }, "ASCII letters"));
    add(Pure("String.Trim", "Trim", "String", {In("Text", P::String), Out("Result", P::String)}, [](ScriptContext& c) {
        std::string       t     = c.InString(0);
        const std::size_t first = t.find_first_not_of(" \t\r\n");
        t = first == std::string::npos ? std::string() : t.substr(first, t.find_last_not_of(" \t\r\n") - first + 1);
        c.Out(1, std::move(t));
    }));
    add(WithDefaults(Pure("String.Substring", "Substring", "String",
                          {In("Text", P::String), In("Start", P::Int), In("Length", P::Int), Out("Result", P::String)},
                          [](ScriptContext& c) {
                              const std::string t     = c.InString(0);
                              const std::size_t start = static_cast<std::size_t>(std::max(c.InInt(1), 0));
                              const std::int32_t len  = c.InInt(2);
                              c.Out(3, start >= t.size() ? std::string()
                                                         : t.substr(start, len < 0 ? std::string::npos : static_cast<std::size_t>(len)));
                          }, "Length < 0: to the end"),
                     {{"Length", std::int32_t{-1}}}));
    add(WithDefaults(Pure("String.Split", "Split", "String", {In("Text", P::String), In("Separator", P::String), Out("Parts", P::StringArray)},
                          [](ScriptContext& c) {
                              const std::string        t = c.InString(0), sep = c.InString(1);
                              std::vector<ScriptValue> parts;
                              if (sep.empty()) {
                                  parts.push_back(t);
                              } else {
                                  std::size_t start = 0;
                                  for (std::size_t at = t.find(sep); at != std::string::npos; at = t.find(sep, start)) {
                                      parts.push_back(t.substr(start, at - start));
                                      start = at + sep.size();
                                  }
                                  parts.push_back(t.substr(start));
                              }
                              c.Out(2, MakeArray(P::String, std::move(parts)));
                          }),
                     {{"Separator", std::string(",")}}));
    add(WithDefaults(Pure("String.Join", "Join", "String", {In("Parts", P::StringArray), In("Separator", P::String), Out("Result", P::String)},
                          [](ScriptContext& c) {
                              const ScriptValue parts = c.In(0);
                              std::string       out;
                              for (const ScriptValue& p : ArrayItems(parts).items) {
                                  if (&p != ArrayItems(parts).items.data())
                                      out += c.InString(1);
                                  out += ToDisplayString(p);
                              }
                              c.Out(2, std::move(out));
                          }),
                     {{"Separator", std::string(", ")}}));
    add(Pure("String.ToInt", "String to Int", "String", {In("Text", P::String), Out("Value", P::Int), Out("Success", P::Bool)},
             [](ScriptContext& c) {
                 const std::string t     = c.InString(0);
                 std::int32_t      value = 0;
                 const auto [end, ec]    = std::from_chars(t.data(), t.data() + t.size(), value);
                 const bool ok           = ec == std::errc() && end == t.data() + t.size() && !t.empty();
                 c.Out(1, ok ? value : 0);
                 c.Out(2, ok);
             }));
    add(Pure("String.ToFloat", "String to Float", "String", {In("Text", P::String), Out("Value", P::Float), Out("Success", P::Bool)},
             [](ScriptContext& c) {
                 const std::string t = c.InString(0);
                 char*             end = nullptr;
                 const float       v   = t.empty() ? 0.0f : std::strtof(t.c_str(), &end);
                 const bool        ok  = !t.empty() && end == t.c_str() + t.size() && std::isfinite(v);
                 c.Out(1, ok ? v : 0.0f);
                 c.Out(2, ok);
             }));
    add(WithDefaults(Pure("String.Format", "Format Text", "String",
                          {In("Format", P::String), In("0", P::String), In("1", P::String), In("2", P::String), In("3", P::String),
                           Out("Result", P::String)},
                          [](ScriptContext& c) {
                              std::string text = c.InString(0);
                              for (int i = 0; i < 4; ++i) {
                                  const std::string key = "{" + std::to_string(i) + "}", value = c.InString(i + 1);
                                  for (std::size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
                                      text.replace(at, key.size(), value);
                              }
                              c.Out(5, std::move(text));
                          }, "Replaces {0} ... {3} with the inputs (any type converts to text)"),
                     {{"Format", std::string("{0}: {1}")}}));

    // Arrays (copies; the element type adapts when an array is connected).
    arrayRead("Array.Reverse", "Reverse", [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Result", ArrayOf(e))}; },
              [](ScriptContext& c, PinType e) {
                  std::vector<ScriptValue> items = ArrayItems(c.In(0)).items;
                  std::ranges::reverse(items);
                  c.Out(1, MakeArray(e, std::move(items)));
              });
    arrayRead("Array.Slice", "Slice",
              [](PinType e) {
                  return std::vector<PinInfo>{In("Array", ArrayOf(e)), In("Start", P::Int), In("Count", P::Int), Out("Result", ArrayOf(e))};
              },
              [](ScriptContext& c, PinType e) {
                  const ScriptValue  value = c.In(0);
                  const auto&        items = ArrayItems(value).items;
                  const std::size_t  start = std::min(static_cast<std::size_t>(std::max(c.InInt(1), 0)), items.size());
                  const std::int32_t count = c.InInt(2);
                  const std::size_t  end   = count < 0 ? items.size() : std::min(items.size(), start + static_cast<std::size_t>(count));
                  c.Out(3, MakeArray(e, std::vector<ScriptValue>(items.begin() + static_cast<std::ptrdiff_t>(start),
                                                                 items.begin() + static_cast<std::ptrdiff_t>(end))));
              }, "Count items from Start (Count < 0: to the end)");
    arrayRead("Array.Append", "Append (arrays)",
              [](PinType e) { return std::vector<PinInfo>{In("A", ArrayOf(e)), In("B", ArrayOf(e)), Out("Result", ArrayOf(e))}; },
              [](ScriptContext& c, PinType e) {
                  std::vector<ScriptValue> items = ArrayItems(c.In(0)).items;
                  const ScriptValue        b     = c.In(1);
                  items.insert(items.end(), ArrayItems(b).items.begin(), ArrayItems(b).items.end());
                  c.Out(2, MakeArray(e, std::move(items)));
              });
    arrayRead("Array.Shuffle", "Shuffle", [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Result", ArrayOf(e))}; },
              [](ScriptContext& c, PinType e) {
                  std::vector<ScriptValue> items = ArrayItems(c.In(0)).items;
                  std::ranges::shuffle(items, Rng());
                  c.Out(1, MakeArray(e, std::move(items)));
              });
    arrayRead("Array.RandomItem", "Random Item",
              [](PinType e) {
                  return std::vector<PinInfo>{In("Array", ArrayOf(e)), Out("Item", e), Out("Index", P::Int), Out("Valid", P::Bool)};
              },
              [](ScriptContext& c, PinType e) {
                  const ScriptValue value = c.In(0);
                  const auto&       items = ArrayItems(value).items;
                  if (items.empty()) {
                      c.Out(1, DefaultValue(e));
                      c.Out(2, std::int32_t{-1});
                      c.Out(3, false);
                      return;
                  }
                  const std::size_t i = std::uniform_int_distribution<std::size_t>(0, items.size() - 1)(Rng());
                  c.Out(1, items[i]);
                  c.Out(2, static_cast<std::int32_t>(i));
                  c.Out(3, true);
              });
    arrayRead("Array.Sort", "Sort", [](PinType e) { return std::vector<PinInfo>{In("Array", ArrayOf(e)), In("Descending", P::Bool), Out("Result", ArrayOf(e))}; },
              [](ScriptContext& c, PinType e) {
                  std::vector<ScriptValue> items = ArrayItems(c.In(0)).items;
                  if (!IsContainer(e) && (e.kind == PinKind::Int || e.kind == PinKind::Float || e.kind == PinKind::String ||
                                          e.kind == PinKind::Bool || e.kind == PinKind::Enum))
                      std::ranges::stable_sort(items, ScriptKeyLess{});
                  else
                      c.Error("Sort supports numbers, strings, bools and enums");
                  if (c.InBool(1))
                      std::ranges::reverse(items);
                  c.Out(2, MakeArray(e, std::move(items)));
              }, "A sorted copy (numbers, strings, bools, enums)");
    const auto floatStat = [&](const char* type, const char* title, int which) {
        add(Pure(type, title, "Array", {In("Array", P::FloatArray), Out("Value", P::Float), Out("Index", P::Int)},
                 [which](ScriptContext& c) {
                     const ScriptValue value = c.In(0);
                     const auto&       items = ArrayItems(value).items;
                     float             best  = 0.0f;
                     std::int32_t      index = -1;
                     for (std::size_t i = 0; i < items.size(); ++i) {
                         const float v = std::get<float>(Convert(items[i], P::Float));
                         if (which == 0)
                             best += v;
                         else if (index < 0 || (which == 1 ? v < best : v > best)) {
                             best  = v;
                             index = static_cast<std::int32_t>(i);
                         }
                     }
                     c.Out(1, best);
                     c.Out(2, which == 0 ? static_cast<std::int32_t>(items.size()) - 1 : index);
                 }, which == 0 ? "Sum of the items (Index: last index)" : "Index -1 for an empty array"));
    };
    floatStat("Array.SumFloat", "Sum (float array)", 0);
    floatStat("Array.MinFloat", "Min (float array)", 1);
    floatStat("Array.MaxFloat", "Max (float array)", 2);

    // Assets: loading in the background (the model is kept until play ends).
    {
        NodeDesc d = Flow("Asset.LoadModelAsync", "Async Load Model",
                          {ExecIn(), In("File", P::String), ExecOut("Completed"), ExecOut("Failed")},
                          [](ScriptContext& c, int entry) {
                              AssetManager* assets = c.Assets();
                              if (!assets) {
                                  c.Error("No asset manager here");
                                  return 3;
                              }
                              ScriptContext::NodeState& s = c.State();
                              if (entry != kScriptResume) {
                                  const std::string file = c.InString(1);
                                  if (file.empty()) {
                                      c.Error("No model file");
                                      return 3;
                                  }
                                  const ModelHandle h = assets->LoadModel(PathFromUtf8(file));
                                  c.KeepModel(h.index, h.generation);
                                  s.counter = static_cast<std::int32_t>(h.index);
                                  s.value   = static_cast<std::int32_t>(h.generation);
                              }
                              const ModelHandle h{static_cast<std::uint32_t>(s.counter),
                                                  static_cast<std::uint32_t>(std::get<std::int32_t>(Convert(s.value, P::Int)))};
                              switch (assets->State(h)) {
                              case AssetState::Ready: return 2;
                              case AssetState::Failed: return 3;
                              default: c.Suspend(0.0f, 0); return kScriptStop;
                              }
                          },
                          "Loads a model file (relative to the project) in the background and continues when it is ready "
                          "(models spawned from it - prefabs, levels - then appear at once); kept until play ends");
        d.category = "Assets";
        d.latent   = true;
        add(std::move(d));
    }

    return r;
}

} // namespace

std::span<const NodeDesc> ScriptNodeTypes()
{
    static const std::vector<NodeDesc> registry = BuildRegistry();
    return registry;
}

ScriptValue PinDefault(const ScriptNode& node, const NodeDesc* desc, const PinInfo& pin)
{
    if (const auto it = node.defaults.find(pin.name); it != node.defaults.end())
        return Convert(it->second, pin.type);
    if (desc) {
        for (const auto& [name, value] : desc->defaults)
            if (name == pin.name)
                return Convert(value, pin.type);
        if (desc->pinDefault)
            if (auto value = desc->pinDefault(node, pin))
                return Convert(*value, pin.type);
    }
    return DefaultValue(pin.type);
}

const NodeDesc* FindScriptNodeType(std::string_view type)
{
    static const std::unordered_map<std::string_view, const NodeDesc*> index = [] {
        std::unordered_map<std::string_view, const NodeDesc*> map;
        for (const NodeDesc& d : ScriptNodeTypes())
            map.emplace(d.type, &d);
        return map;
    }();
    const auto it = index.find(type);
    return it != index.end() ? it->second : nullptr;
}

std::vector<std::string> ElementTypeNames()
{
    std::vector<std::string> names{"bool", "int", "float", "vec3", "string", "entity"};
    for (const std::string& e : ScriptRegistry::EnumNames())
        names.push_back("enum:" + e);
    for (const std::string& s : ScriptRegistry::StructNames())
        names.push_back("struct:" + s);
    return names;
}

std::pair<std::string, int> SplitTypeAndCount(std::string_view param, int fallback)
{
    const std::size_t colon = param.rfind(':');
    if (colon != std::string_view::npos && colon + 1 < param.size() &&
        std::all_of(param.begin() + static_cast<std::ptrdiff_t>(colon + 1), param.end(),
                    [](char ch) { return ch >= '0' && ch <= '9'; }))
        return {std::string(param.substr(0, colon)), std::atoi(std::string(param.substr(colon + 1)).c_str())};
    return {std::string(param), fallback};
}

namespace {
constexpr std::array<std::pair<const char*, int>, 3>  kMouseKeys{{{"MouseLeft", MouseButton::Left}, {"MouseRight", MouseButton::Right}, {"MouseMiddle", MouseButton::Middle}}};
constexpr std::array<std::pair<const char*, int>, 24> kGamepadKeys{{{"GamepadA", GamepadButton::South},
                                                                    {"GamepadB", GamepadButton::East},
                                                                    {"GamepadX", GamepadButton::West},
                                                                    {"GamepadY", GamepadButton::North},
                                                                    {"GamepadLB", GamepadButton::LeftBumper},
                                                                    {"GamepadRB", GamepadButton::RightBumper},
                                                                    {"GamepadLT", GamepadButton::LeftTrigger},
                                                                    {"GamepadRT", GamepadButton::RightTrigger},
                                                                    {"GamepadBack", GamepadButton::Back},
                                                                    {"GamepadStart", GamepadButton::Start},
                                                                    {"GamepadLeftStick", GamepadButton::LeftStick},
                                                                    {"GamepadRightStick", GamepadButton::RightStick},
                                                                    {"GamepadUp", GamepadButton::DpadUp},
                                                                    {"GamepadDown", GamepadButton::DpadDown},
                                                                    {"GamepadLeft", GamepadButton::DpadLeft},
                                                                    {"GamepadRight", GamepadButton::DpadRight},
                                                                    {"GamepadLeftStickUp", GamepadButton::LeftStickUp},
                                                                    {"GamepadLeftStickDown", GamepadButton::LeftStickDown},
                                                                    {"GamepadLeftStickLeft", GamepadButton::LeftStickLeft},
                                                                    {"GamepadLeftStickRight", GamepadButton::LeftStickRight},
                                                                    {"GamepadRightStickUp", GamepadButton::RightStickUp},
                                                                    {"GamepadRightStickDown", GamepadButton::RightStickDown},
                                                                    {"GamepadRightStickLeft", GamepadButton::RightStickLeft},
                                                                    {"GamepadRightStickRight", GamepadButton::RightStickRight}}};

template <std::size_t N>
int FindKey(const std::array<std::pair<const char*, int>, N>& table, std::string_view name)
{
    for (const auto& [key, code] : table)
        if (name == key)
            return code;
    return -1;
}
} // namespace

bool IsGamepadKey(std::string_view name) { return FindKey(kGamepadKeys, name) >= 0; }
bool IsMouseKey(std::string_view name) { return FindKey(kMouseKeys, name) >= 0; }

bool QueryKey(const Input& input, std::string_view key, KeyQuery query)
{
    if (const int mouse = FindKey(kMouseKeys, key); mouse >= 0)
        return query == KeyQuery::Down ? input.IsMouseDown(mouse)
               : query == KeyQuery::Pressed ? input.WasMousePressed(mouse) : input.WasMouseReleased(mouse);
    if (const int pad = FindKey(kGamepadKeys, key); pad >= 0)
        return query == KeyQuery::Down ? input.IsGamepadButtonDown(pad)
               : query == KeyQuery::Pressed ? input.WasGamepadButtonPressed(pad) : input.WasGamepadButtonReleased(pad);
    const int code = KeyFromName(key);
    if (code < 0)
        return false;
    return query == KeyQuery::Down ? input.IsKeyDown(code) : query == KeyQuery::Pressed ? input.WasKeyPressed(code) : input.WasKeyReleased(code);
}

float KeyStrength(const Input& input, std::string_view key)
{
    if (const int pad = FindKey(kGamepadKeys, key); pad >= 0)
        return input.GamepadStrength(pad);
    return QueryKey(input, key, KeyQuery::Down) ? 1.0f : 0.0f;
}

std::span<const std::string> BindableKeyNames()
{
    static const std::vector<std::string> names = [] {
        std::vector<std::string> n(KeyNames().begin(), KeyNames().end());
        for (const auto& [name, code] : kMouseKeys)
            n.emplace_back(name);
        for (const auto& [name, code] : kGamepadKeys)
            n.emplace_back(name);
        return n;
    }();
    return names;
}

std::string KeyLabel(std::string_view name)
{
    std::string label;
    if (IsGamepadKey(name)) {
        label = "Pad ";
        name.remove_prefix(std::string_view("Gamepad").size());
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto upper = [&](std::size_t at) { return name[at] >= 'A' && name[at] <= 'Z'; };
        if (i > 0 && upper(i) && !upper(i - 1))
            label += ' ';
        label += name[i];
    }
    return label;
}

float ScriptEase(std::string_view name, float t)
{
    t                  = std::clamp(t, 0.0f, 1.0f);
    constexpr float pi = 3.14159265f;
    const auto bounce  = [](float x) {
        constexpr float n = 7.5625f, d = 2.75f;
        const auto      arc = [&](float center, float base) { return n * (x - center / d) * (x - center / d) + base; };
        if (x < 1.0f / d)
            return n * x * x;
        if (x < 2.0f / d)
            return arc(1.5f, 0.75f);
        if (x < 2.5f / d)
            return arc(2.25f, 0.9375f);
        return arc(2.625f, 0.984375f);
    };
    if (name == "Sine In")
        return 1.0f - std::cos(t * pi / 2.0f);
    if (name == "Sine Out")
        return std::sin(t * pi / 2.0f);
    if (name == "Sine In Out")
        return -(std::cos(pi * t) - 1.0f) / 2.0f;
    if (name == "Quad In")
        return t * t;
    if (name == "Quad Out")
        return 1.0f - (1.0f - t) * (1.0f - t);
    if (name == "Quad In Out")
        return t < 0.5f ? 2.0f * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 2.0f) / 2.0f;
    if (name == "Cubic In")
        return t * t * t;
    if (name == "Cubic Out")
        return 1.0f - std::pow(1.0f - t, 3.0f);
    if (name == "Cubic In Out")
        return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
    if (name == "Back Out") {
        constexpr float c1 = 1.70158f, c3 = c1 + 1.0f;
        return 1.0f + c3 * std::pow(t - 1.0f, 3.0f) + c1 * std::pow(t - 1.0f, 2.0f);
    }
    if (name == "Elastic Out")
        return t <= 0.0f || t >= 1.0f ? t : std::pow(2.0f, -10.0f * t) * std::sin((t * 10.0f - 0.75f) * (2.0f * pi / 3.0f)) + 1.0f;
    if (name == "Bounce Out")
        return bounce(t);
    if (name == "Smooth Step")
        return t * t * (3.0f - 2.0f * t);
    return t; // Linear
}

std::span<const std::string> ScriptEaseNames()
{
    static const std::vector<std::string> names{"Linear",   "Sine In",      "Sine Out",  "Sine In Out", "Quad In",
                                                "Quad Out", "Quad In Out",  "Cubic In",  "Cubic Out",   "Cubic In Out",
                                                "Back Out", "Elastic Out",  "Bounce Out", "Smooth Step"};
    return names;
}

int KeyFromName(std::string_view name)
{
    for (const KeyEntry& k : KeyTable())
        if (k.name == name)
            return k.code;
    return -1;
}

std::span<const std::string> KeyNames()
{
    static const std::vector<std::string> names = [] {
        std::vector<std::string> n;
        for (const KeyEntry& k : KeyTable())
            n.push_back(k.name);
        return n;
    }();
    return names;
}

} // namespace Engine
