#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Profiling.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/TileMap.h"
#include "../Script/ScriptJson.h"
#include "PrefabInternal.h"
#include "SceneJson.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Engine {

using json = nlohmann::json;
using SceneJson::CollectSubtree;
using SceneJson::EntityToJson;
using SceneJson::FromUtf8;
using SceneJson::IsConstructed;
using SceneJson::IsStreamed;
using SceneJson::ModelRefs;
using SceneJson::PathMode;
using SceneJson::ToUtf8;
using SceneJson::UuidOf;

namespace {

constexpr int kSceneVersion = 1;

void BindModelNodeRefsToInstances(Scene& scene)
{
    Registry& registry = scene.GetRegistry();
    registry.ViewOf<ModelNodeRef>().Each([&](Entity entity, ModelNodeRef& reference) {
        reference.instanceRoot = FindModelInstanceRoot(registry, entity);
    });
}

// --- Values -----------------------------------------------------------------------------------

json ToJson(const glm::vec2& v) { return json::array({v.x, v.y}); }
json ToJson(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }
json ToJson(const glm::vec4& v) { return json::array({v.x, v.y, v.z, v.w}); }
json ToJson(const glm::quat& q) { return json::array({q.x, q.y, q.z, q.w}); }

const char* UiWidgetTypeName(UiWidgetType type)
{
    switch (type) {
    case UiWidgetType::Text: return "text";
    case UiWidgetType::Image: return "image";
    case UiWidgetType::Panel: return "panel";
    case UiWidgetType::Button: return "button";
    case UiWidgetType::Checkbox: return "checkbox";
    case UiWidgetType::Slider: return "slider";
    case UiWidgetType::ProgressBar: return "progressBar";
    }
    return "panel";
}

UiWidgetType UiWidgetTypeFromName(const std::string& name)
{
    if (name == "text") return UiWidgetType::Text;
    if (name == "image") return UiWidgetType::Image;
    if (name == "button") return UiWidgetType::Button;
    if (name == "checkbox") return UiWidgetType::Checkbox;
    if (name == "slider") return UiWidgetType::Slider;
    if (name == "progressBar") return UiWidgetType::ProgressBar;
    return UiWidgetType::Panel;
}

// The value as T, or nothing when the JSON holds another type (hand-edited or damaged files).
template <class T>
std::optional<T> As(const json& j)
{
    try {
        T value = j.get<T>();
        if constexpr (std::is_floating_point_v<T>)
            if (!std::isfinite(value)) // 1e39 in a file is no float
                return std::nullopt;
        return value;
    } catch (const json::exception&) {
        return std::nullopt;
    }
}

// Missing or mistyped fields keep their current value (older or hand-edited files).
template <class T>
void Read(const json& j, const char* key, T& value)
{
    if (const auto it = j.find(key); it != j.end() && !it->is_null())
        if (auto v = As<T>(*it))
            value = std::move(*v);
}
template <glm::length_t N>
std::optional<glm::vec<N, float, glm::defaultp>> ReadVector(const json& j, const char* key)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array() || it->size() != N)
        return std::nullopt;
    glm::vec<N, float, glm::defaultp> v;
    for (glm::length_t i = 0; i < N; ++i) {
        const auto c = As<float>((*it)[static_cast<std::size_t>(i)]);
        if (!c)
            return std::nullopt;
        v[i] = *c;
    }
    return v;
}
template <glm::length_t N>
void Read(const json& j, const char* key, glm::vec<N, float, glm::defaultp>& v)
{
    if (const auto read = ReadVector<N>(j, key))
        v = *read;
}
void Read(const json& j, const char* key, glm::quat& q)
{
    if (const auto v = ReadVector<4>(j, key))
    {
        glm::quat   read(v->w, v->x, v->y, v->z);
        const float length2 = glm::dot(read, read);
        if (!std::isfinite(length2) || length2 < 1e-30f) { // the squares leave the range, or there is nothing to normalize
            const float largest = std::max({std::abs(v->x), std::abs(v->y), std::abs(v->z), std::abs(v->w)});
            read                = largest > 0.0f ? glm::quat(v->w / largest, v->x / largest, v->y / largest, v->z / largest) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        q = glm::normalize(read);
    }
}
template <class E>
void ReadEnum(const json& j, const char* key, E& value)
{
    std::string name;
    Read(j, key, name);
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(E::Count); ++i)
        if (name == ToString(static_cast<E>(i)))
            value = static_cast<E>(i);
}

// --- Components -------------------------------------------------------------------------------

json LightToJson(const Light& l)
{
    return {{"type", l.type == LightType::Spot ? "spot" : "point"},
            {"color", ToJson(l.color)},
            {"intensity", l.intensity},
            {"range", l.range},
            {"innerCone", l.innerConeAngle},
            {"outerCone", l.outerConeAngle},
            {"castShadows", l.castShadows},
            {"sourceRadius", l.sourceRadius}};
}

Light LightFromJson(const json& j)
{
    Light       l;
    std::string type = "point";
    Read(j, "type", type);
    l.type = type == "spot" ? LightType::Spot : LightType::Point;
    Read(j, "color", l.color);
    Read(j, "intensity", l.intensity);
    Read(j, "range", l.range);
    Read(j, "innerCone", l.innerConeAngle);
    Read(j, "outerCone", l.outerConeAngle);
    Read(j, "castShadows", l.castShadows);
    Read(j, "sourceRadius", l.sourceRadius);
    return l;
}

template <class E, std::size_t N>
json EnumToJson(E value, const char* const (&names)[N])
{
    return names[static_cast<std::size_t>(value)];
}
template <class E, std::size_t N>
void ReadEnum(const json& j, const char* key, E& value, const char* const (&names)[N])
{
    std::string name;
    Read(j, key, name);
    for (std::size_t i = 0; i < N; ++i)
        if (name == names[i])
            value = static_cast<E>(i);
}

constexpr const char* kBodyTypes[]      = {"static", "kinematic", "dynamic"};
constexpr const char* kColliderShapes[] = {"box", "sphere", "capsule", "mesh"};

json RigidBodyToJson(const RigidBody& b)
{
    return {{"type", EnumToJson(b.type, kBodyTypes)}, {"mass", b.mass},
            {"linearDamping", b.linearDamping},       {"angularDamping", b.angularDamping},
            {"gravityFactor", b.gravityFactor},       {"allowSleeping", b.allowSleeping},
            {"continuous", b.continuous},             {"keepInPlane", b.keepInPlane}};
}

RigidBody RigidBodyFromJson(const json& j)
{
    RigidBody b;
    ReadEnum(j, "type", b.type, kBodyTypes);
    Read(j, "mass", b.mass);
    Read(j, "linearDamping", b.linearDamping);
    Read(j, "angularDamping", b.angularDamping);
    Read(j, "gravityFactor", b.gravityFactor);
    Read(j, "allowSleeping", b.allowSleeping);
    Read(j, "continuous", b.continuous);
    Read(j, "keepInPlane", b.keepInPlane);
    return b;
}

json ColliderToJson(const Collider& c)
{
    return {{"shape", EnumToJson(c.shape, kColliderShapes)},
            {"halfExtents", ToJson(c.halfExtents)},
            {"radius", c.radius},
            {"halfHeight", c.halfHeight},
            {"center", ToJson(c.center)},
            {"friction", c.friction},
            {"restitution", c.restitution},
            {"trigger", c.trigger},
            {"layer", c.layer},
            {"rotation", ToJson(c.rotation)}};
}

Collider ColliderFromJson(const json& j)
{
    Collider c;
    ReadEnum(j, "shape", c.shape, kColliderShapes);
    Read(j, "halfExtents", c.halfExtents);
    Read(j, "radius", c.radius);
    Read(j, "halfHeight", c.halfHeight);
    Read(j, "center", c.center);
    Read(j, "friction", c.friction);
    Read(j, "restitution", c.restitution);
    Read(j, "trigger", c.trigger);
    Read(j, "layer", c.layer);
    c.layer = static_cast<std::uint8_t>(std::min<unsigned>(c.layer, 15u));
    Read(j, "rotation", c.rotation);
    c.rotation = glm::length(c.rotation) > 1e-6f ? glm::normalize(c.rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    Read(j, "material", c.material);
    if (const auto it = j.find("meshMaterials"); it != j.end() && it->is_object())
        for (auto m = it->begin(); m != it->end(); ++m)
            if (m->is_string() && !m->get<std::string>().empty())
                c.meshMaterials[m.key()] = m->get<std::string>();
    return c;
}

constexpr const char* kCharacterRotations[] = {"none", "movement", "camera", "script"};
constexpr const char* kJointTypes[]         = {"fixed", "hinge", "slider", "ball", "distance", "cone", "swingTwist", "sixDof"};
constexpr const char* kJointMotorModes[]    = {"off", "velocity", "position"};
constexpr const char* kJointAxisModes[]     = {"free", "limited", "locked"};

json JointToJson(const Joint& j)
{
    json axes = json::array(), mins = json::array(), maxs = json::array();
    for (std::size_t i = 0; i < 6; ++i) {
        axes.push_back(EnumToJson(j.axes[i], kJointAxisModes));
        mins.push_back(j.axisMin[i]);
        maxs.push_back(j.axisMax[i]);
    }
    return {{"type", EnumToJson(j.type, kJointTypes)},
            {"connectedBody", j.connectedBody},
            {"ownerBody", j.ownerBody},
            {"anchor", ToJson(j.anchor)},
            {"anchorRotation", ToJson(j.anchorRotation)},
            {"limits", j.limits},
            {"minLimit", j.minLimit},
            {"maxLimit", j.maxLimit},
            {"coneAngle", j.coneAngle},
            {"planeAngle", j.planeAngle},
            {"limitSpring", j.limitSpring},
            {"limitDamping", j.limitDamping},
            {"friction", j.friction},
            {"motor",
             {{"mode", EnumToJson(j.motor.mode, kJointMotorModes)},
              {"target", j.motor.target},
              {"maxForce", j.motor.maxForce},
              {"frequency", j.motor.frequency},
              {"damping", j.motor.damping}}},
            {"axes", std::move(axes)},
            {"axisMin", std::move(mins)},
            {"axisMax", std::move(maxs)},
            {"breakForce", j.breakForce},
            {"breakTorque", j.breakTorque},
            {"collideConnected", j.collideConnected},
            {"enabled", j.enabled}};
}

Joint JointFromJson(const json& j)
{
    Joint out;
    ReadEnum(j, "type", out.type, kJointTypes);
    Read(j, "connectedBody", out.connectedBody);
    Read(j, "ownerBody", out.ownerBody);
    Read(j, "anchor", out.anchor);
    Read(j, "anchorRotation", out.anchorRotation);
    out.anchorRotation = glm::length(out.anchorRotation) > 1e-6f ? glm::normalize(out.anchorRotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    Read(j, "limits", out.limits);
    Read(j, "minLimit", out.minLimit);
    Read(j, "maxLimit", out.maxLimit);
    Read(j, "coneAngle", out.coneAngle);
    Read(j, "planeAngle", out.planeAngle);
    Read(j, "limitSpring", out.limitSpring);
    Read(j, "limitDamping", out.limitDamping);
    Read(j, "friction", out.friction);
    if (const auto m = j.find("motor"); m != j.end() && m->is_object()) {
        ReadEnum(*m, "mode", out.motor.mode, kJointMotorModes);
        Read(*m, "target", out.motor.target);
        Read(*m, "maxForce", out.motor.maxForce);
        Read(*m, "frequency", out.motor.frequency);
        Read(*m, "damping", out.motor.damping);
    }
    const auto axes = j.find("axes"), mins = j.find("axisMin"), maxs = j.find("axisMax");
    for (std::size_t i = 0; i < 6; ++i) {
        if (axes != j.end() && axes->is_array() && i < axes->size()) {
            const json wrapper{{"v", (*axes)[i]}};
            ReadEnum(wrapper, "v", out.axes[i], kJointAxisModes);
        }
        if (mins != j.end() && mins->is_array() && i < mins->size() && (*mins)[i].is_number())
            out.axisMin[i] = (*mins)[i].get<float>();
        if (maxs != j.end() && maxs->is_array() && i < maxs->size() && (*maxs)[i].is_number())
            out.axisMax[i] = (*maxs)[i].get<float>();
    }
    Read(j, "breakForce", out.breakForce);
    Read(j, "breakTorque", out.breakTorque);
    Read(j, "collideConnected", out.collideConnected);
    Read(j, "enabled", out.enabled);
    return out;
}

json PhysicsSettingsToJson(const PhysicsSettings& p)
{
    return {{"gravity", ToJson(p.gravity)},
            {"collisionSteps", p.collisionSteps},
            {"airControl", p.airControl},
            {"interpolate", p.interpolate},
            {"persistEvents", p.persistEvents},
            {"layerCollision", p.layerCollision}};
}

void PhysicsSettingsFromJson(const json& j, PhysicsSettings& p)
{
    Read(j, "gravity", p.gravity);
    Read(j, "collisionSteps", p.collisionSteps);
    p.collisionSteps = std::clamp(p.collisionSteps, 1, 16);
    Read(j, "airControl", p.airControl);
    Read(j, "interpolate", p.interpolate);
    Read(j, "persistEvents", p.persistEvents);
    if (const auto it = j.find("layerCollision"); it != j.end() && it->is_array() && it->size() == kPhysicsLayers)
        for (std::uint32_t a = 0; a < kPhysicsLayers; ++a)
            for (std::uint32_t b = 0; b < kPhysicsLayers; ++b) // symmetric by construction
                p.SetLayerCollision(a, b, ((As<std::uint32_t>(it->at(a)).value_or(~0u) >> b) & 1u) != 0 &&
                                              ((As<std::uint32_t>(it->at(b)).value_or(~0u) >> a) & 1u) != 0);
}

json CharacterToJson(const CharacterController& c)
{
    return {{"radius", c.radius},
            {"height", c.height},
            {"maxSlope", c.maxSlope},
            {"stepHeight", c.stepHeight},
            {"jumpSpeed", c.jumpSpeed},
            {"rotation", EnumToJson(c.rotation, kCharacterRotations)},
            {"turnSpeed", c.turnSpeed},
            {"crouchHeight", c.crouchHeight},
            {"mass", c.mass},
            {"pushStrength", c.pushStrength},
            {"slideOnSteepSlopes", c.slideOnSteepSlopes},
            {"movingPlatforms", c.movingPlatforms},
            {"keepInPlane", c.keepInPlane}};
}

constexpr const char* kPlayerViews[] = {"3d", "side", "above", "isometric"};

json PlayerToJson(const PlayerController& p)
{
    return {{"walkSpeed", p.walkSpeed},
            {"sprintSpeed", p.sprintSpeed},
            {"eyeHeight", p.eyeHeight},
            {"cameraDistance", p.cameraDistance},
            {"mouseSensitivity", p.mouseSensitivity},
            {"fovY", p.fovY},
            {"view", EnumToJson(p.view, kPlayerViews)},
            {"viewHeight", p.viewHeight},
            {"parallel", p.parallel},
            {"followTime", p.followTime},
            {"attackDamage", p.attackDamage},
            {"attackReach", p.attackReach},
            {"showHealth", p.showHealth}};
}

PlayerController PlayerFromJson(const json& j)
{
    PlayerController p;
    const auto       read = [&](const char* key, float& value, float low, float high) {
        float loaded = value;
        Read(j, key, loaded);
        if (std::isfinite(loaded)) // 1e999 in a file
            value = std::clamp(loaded, low, high);
    };
    read("walkSpeed", p.walkSpeed, 0.0f, 100.0f);
    read("sprintSpeed", p.sprintSpeed, 0.0f, 100.0f);
    read("eyeHeight", p.eyeHeight, 0.0f, 20.0f);
    read("cameraDistance", p.cameraDistance, 0.0f, 100.0f);
    read("mouseSensitivity", p.mouseSensitivity, 0.0f, 10.0f);
    read("fovY", p.fovY, 0.1f, 2.8f);
    ReadEnum(j, "view", p.view, kPlayerViews);
    read("viewHeight", p.viewHeight, 0.1f, 10000.0f);
    Read(j, "parallel", p.parallel);
    read("followTime", p.followTime, 0.0f, 10.0f);
    read("attackDamage", p.attackDamage, 0.0f, 1e6f);
    read("attackReach", p.attackReach, 0.0f, 100.0f);
    Read(j, "showHealth", p.showHealth);
    return p;
}

CharacterController CharacterFromJson(const json& j)
{
    CharacterController c;
    Read(j, "radius", c.radius);
    Read(j, "height", c.height);
    Read(j, "maxSlope", c.maxSlope);
    Read(j, "stepHeight", c.stepHeight);
    Read(j, "jumpSpeed", c.jumpSpeed);
    ReadEnum(j, "rotation", c.rotation, kCharacterRotations);
    Read(j, "turnSpeed", c.turnSpeed);
    Read(j, "crouchHeight", c.crouchHeight);
    Read(j, "mass", c.mass);
    Read(j, "pushStrength", c.pushStrength);
    Read(j, "slideOnSteepSlopes", c.slideOnSteepSlopes);
    Read(j, "keepInPlane", c.keepInPlane);
    Read(j, "movingPlatforms", c.movingPlatforms);
    c.turnSpeed    = std::max(c.turnSpeed, 0.0f);
    c.crouchHeight = std::max(c.crouchHeight, 0.0f);
    c.mass         = std::max(c.mass, 1e-3f);
    c.pushStrength = std::max(c.pushStrength, 0.0f);
    return c;
}

json AudioSourceToJson(const AudioSource& a, const std::string& sound)
{
    return {{"sound", sound},
            {"bus", ToString(a.bus)},
            {"volume", a.volume},
            {"pitch", a.pitch},
            {"loop", a.loop},
            {"playOnStart", a.playOnStart},
            {"stream", a.stream},
            {"fadeIn", a.fadeIn},
            {"spatial", a.spatial},
            {"attenuation", ToString(a.attenuation)},
            {"minDistance", a.minDistance},
            {"maxDistance", a.maxDistance},
            {"rolloff", a.rolloff},
            {"doppler", a.doppler},
            {"occlusion", a.occlusion},
            {"priority", a.priority}};
}

AudioSource AudioSourceFromJson(const json& j)
{
    AudioSource a;
    Read(j, "sound", a.sound);
    if (const auto it = j.find("bus"); it != j.end() && it->is_string())
        a.bus = AudioBusFromString(it->get<std::string>()).value_or(AudioBus::World);
    if (a.bus == AudioBus::Master)
        a.bus = AudioBus::World;
    Read(j, "volume", a.volume);
    Read(j, "pitch", a.pitch);
    Read(j, "loop", a.loop);
    Read(j, "playOnStart", a.playOnStart);
    Read(j, "stream", a.stream);
    Read(j, "fadeIn", a.fadeIn);
    Read(j, "spatial", a.spatial);
    if (const auto it = j.find("attenuation"); it != j.end() && it->is_string())
        a.attenuation = AttenuationFromString(it->get<std::string>()).value_or(Attenuation::Inverse);
    Read(j, "minDistance", a.minDistance);
    Read(j, "maxDistance", a.maxDistance);
    Read(j, "rolloff", a.rolloff);
    Read(j, "doppler", a.doppler);
    Read(j, "occlusion", a.occlusion);
    int priority = a.priority;
    Read(j, "priority", priority);
    a.priority = static_cast<std::uint8_t>(std::clamp(priority, 0, 255));
    a.volume      = std::max(a.volume, 0.0f);
    a.pitch       = std::clamp(a.pitch, 0.01f, 16.0f);
    a.minDistance = std::max(a.minDistance, 0.01f);
    a.maxDistance = std::max(a.maxDistance, a.minDistance);
    return a;
}

constexpr const char* kNavObstacleShapes[] = {"box", "cylinder"};
constexpr const char* kNavAvoidance[]      = {"off", "low", "medium", "high"};

json NavAreaToJson(const NavArea& a) { return {{"halfExtents", ToJson(a.halfExtents)}, {"area", a.area}}; }

NavArea NavAreaFromJson(const json& j)
{
    NavArea a;
    Read(j, "halfExtents", a.halfExtents);
    Read(j, "area", a.area);
    a.halfExtents = glm::max(a.halfExtents, glm::vec3(0.0f));
    return a;
}

json NavLinkToJson(const NavLink& l)
{
    return {{"start", ToJson(l.start)},     {"end", ToJson(l.end)}, {"radius", l.radius},
            {"bidirectional", l.bidirectional}, {"area", l.area},  {"profiles", l.profiles}};
}

NavLink NavLinkFromJson(const json& j)
{
    NavLink l;
    Read(j, "start", l.start);
    Read(j, "end", l.end);
    Read(j, "radius", l.radius);
    Read(j, "bidirectional", l.bidirectional);
    Read(j, "area", l.area);
    Read(j, "profiles", l.profiles);
    l.radius = std::max(l.radius, 0.0f);
    return l;
}

json NavObstacleToJson(const NavObstacle& o)
{
    return {{"shape", EnumToJson(o.shape, kNavObstacleShapes)},
            {"halfExtents", ToJson(o.halfExtents)},
            {"radius", o.radius},
            {"height", o.height},
            {"enabled", o.enabled}};
}

NavObstacle NavObstacleFromJson(const json& j)
{
    NavObstacle o;
    ReadEnum(j, "shape", o.shape, kNavObstacleShapes);
    Read(j, "halfExtents", o.halfExtents);
    Read(j, "radius", o.radius);
    Read(j, "height", o.height);
    Read(j, "enabled", o.enabled);
    o.halfExtents = glm::max(o.halfExtents, glm::vec3(0.0f));
    o.radius      = std::max(o.radius, 0.0f);
    o.height      = std::max(o.height, 0.0f);
    return o;
}

json NavAgentToJson(const NavAgent& a)
{
    return {{"profile", a.profile},
            {"maxSpeed", a.maxSpeed},
            {"acceleration", a.acceleration},
            {"stoppingDistance", a.stoppingDistance},
            {"separationWeight", a.separationWeight},
            {"avoidance", EnumToJson(a.avoidance, kNavAvoidance)},
            {"faceMovement", a.faceMovement},
            {"driveCharacter", a.driveCharacter},
            {"areaMask", a.areaMask}};
}

NavAgent NavAgentFromJson(const json& j)
{
    NavAgent a;
    Read(j, "profile", a.profile);
    Read(j, "maxSpeed", a.maxSpeed);
    Read(j, "acceleration", a.acceleration);
    Read(j, "stoppingDistance", a.stoppingDistance);
    Read(j, "separationWeight", a.separationWeight);
    ReadEnum(j, "avoidance", a.avoidance, kNavAvoidance);
    Read(j, "faceMovement", a.faceMovement);
    Read(j, "driveCharacter", a.driveCharacter);
    Read(j, "areaMask", a.areaMask);
    a.maxSpeed         = std::max(a.maxSpeed, 0.0f);
    a.acceleration     = std::max(a.acceleration, 0.0f);
    a.stoppingDistance = std::max(a.stoppingDistance, 0.0f);
    a.separationWeight = std::max(a.separationWeight, 0.0f);
    return a;
}

json AiControllerToJson(const AiController& a, const std::string& behavior)
{
    return {{"behavior", behavior},
            {"enabled", a.enabled},
            {"team", a.team},
            {"patrolRoute", a.patrolRoute},
            {"sightRange", a.sightRange},
            {"sightAngle", a.sightAngle},
            {"eyeHeight", a.eyeHeight},
            {"noticeTime", a.noticeTime},
            {"lightEffect", a.lightEffect},
            {"crouchEffect", a.crouchEffect},
            {"hearing", a.hearing},
            {"feelsTouch", a.feelsTouch},
            {"feelsDamage", a.feelsDamage},
            {"memory", a.memory},
            {"alarmRadius", a.alarmRadius}};
}

AiController AiControllerFromJson(const json& j)
{
    AiController a;
    Read(j, "behavior", a.behavior);
    Read(j, "enabled", a.enabled);
    Read(j, "team", a.team);
    Read(j, "patrolRoute", a.patrolRoute);
    const auto number = [&](const char* key, float& value, float min, float max) {
        const float fallback = value;
        Read(j, key, value);
        value = std::isfinite(value) ? std::clamp(value, min, max) : fallback;
    };
    number("sightRange", a.sightRange, 0.0f, 1000.0f);
    number("sightAngle", a.sightAngle, 0.0f, 360.0f);
    number("eyeHeight", a.eyeHeight, 0.0f, 100.0f);
    number("noticeTime", a.noticeTime, 0.0f, 60.0f);
    number("lightEffect", a.lightEffect, 0.0f, 1.0f);
    number("crouchEffect", a.crouchEffect, 0.0f, 1.0f);
    number("hearing", a.hearing, 0.0f, 100.0f);
    Read(j, "feelsTouch", a.feelsTouch);
    Read(j, "feelsDamage", a.feelsDamage);
    number("memory", a.memory, 0.0f, 3600.0f);
    number("alarmRadius", a.alarmRadius, 0.0f, 1000.0f);
    return a;
}

json AiTargetToJson(const AiTarget& t)
{
    return {{"team", t.team}, {"visibility", t.visibility}, {"height", t.height}, {"stepNoise", t.stepNoise}};
}

AiTarget AiTargetFromJson(const json& j)
{
    AiTarget t;
    Read(j, "team", t.team);
    Read(j, "visibility", t.visibility);
    Read(j, "height", t.height);
    Read(j, "stepNoise", t.stepNoise);
    t.visibility = std::isfinite(t.visibility) ? std::clamp(t.visibility, 0.0f, 1.0f) : 1.0f;
    t.height     = std::isfinite(t.height) ? std::clamp(t.height, 0.1f, 100.0f) : 1.8f;
    t.stepNoise  = std::isfinite(t.stepNoise) ? std::clamp(t.stepNoise, 0.0f, 100.0f) : 1.5f;
    return t;
}

json HealthToJson(const Health& h)
{
    return {{"max", h.max}, {"current", h.current}, {"respawnAfter", h.respawnAfter}, {"removeAfter", h.removeAfter}, {"fallOver", h.fallOver}};
}

Health HealthFromJson(const json& j)
{
    Health     h;
    const auto number = [&](const char* key, float& value, float max) {
        const float fallback = value;
        Read(j, key, value);
        value = std::isfinite(value) ? std::clamp(value, 0.0f, max) : fallback;
    };
    number("max", h.max, 1e6f);
    h.max     = std::max(h.max, 1.0f); // 0: dead at once
    h.current = h.max; // a file may give the maximum only
    number("current", h.current, h.max);
    number("respawnAfter", h.respawnAfter, 3600.0f);
    number("removeAfter", h.removeAfter, 3600.0f);
    Read(j, "fallOver", h.fallOver);
    return h;
}

json ParticleSystemToJson(const ParticleSystem& p, const std::string& effect)
{
    return {{"effect", effect},
            {"autoPlay", p.autoPlay},
            {"speed", p.speed},
            {"seed", p.seed},
            {"spawnScale", p.spawnScale},
            {"sizeScale", p.sizeScale},
            {"velocityScale", p.velocityScale},
            {"lifetimeScale", p.lifetimeScale},
            {"tint", ToJson(p.tint)}};
}

json DecalToJson(const Decal& d)
{
    return {{"halfExtents", ToJson(d.halfExtents)},
            {"albedo", d.albedo},
            {"normal", d.normal},
            {"mask", d.mask},
            {"emissive", d.emissive},
            {"color", ToJson(d.color)},
            {"emissiveColor", ToJson(d.emissiveColor)},
            {"roughness", d.roughness},
            {"metallic", d.metallic},
            {"materialOpacity", d.materialOpacity},
            {"normalStrength", d.normalStrength},
            {"angleFade", d.angleFade},
            {"edgeFade", d.edgeFade},
            {"sortOrder", d.sortOrder},
            {"lifetime", d.lifetime},
            {"fadeOut", d.fadeOut},
            {"age", d.age}};
}

constexpr const char* kSpriteFacings[] = {"fixed", "camera", "upright"};

json SpriteToJson(const Sprite& s)
{
    return {{"image", s.image},
            {"columns", s.columns},
            {"rows", s.rows},
            {"frame", s.frame},
            {"pixelsPerMeter", s.pixelsPerMeter},
            {"pivot", ToJson(s.pivot)},
            {"color", ToJson(s.color)},
            {"flipX", s.flipX},
            {"flipY", s.flipY},
            {"order", s.order},
            {"lit", s.lit},
            {"smooth", s.smooth},
            {"facing", EnumToJson(s.facing, kSpriteFacings)},
            {"repeat", ToJson(s.repeat)},
            {"parallax", ToJson(s.parallax)}};
}

Sprite SpriteFromJson(const json& j)
{
    Sprite s;
    Read(j, "image", s.image);
    Read(j, "columns", s.columns);
    Read(j, "rows", s.rows);
    Read(j, "frame", s.frame);
    Read(j, "pixelsPerMeter", s.pixelsPerMeter);
    Read(j, "pivot", s.pivot);
    Read(j, "color", s.color);
    Read(j, "flipX", s.flipX);
    Read(j, "flipY", s.flipY);
    Read(j, "order", s.order);
    Read(j, "lit", s.lit);
    Read(j, "smooth", s.smooth);
    ReadEnum(j, "facing", s.facing, kSpriteFacings);
    Read(j, "repeat", s.repeat);
    Read(j, "parallax", s.parallax);
    const Sprite normal;
    s.columns = std::clamp(s.columns, 1, 1024);
    s.rows    = std::clamp(s.rows, 1, 1024);
    s.frame   = std::clamp(s.frame, 0, s.columns * s.rows - 1);
    s.pixelsPerMeter = std::isfinite(s.pixelsPerMeter) ? std::clamp(s.pixelsPerMeter, 0.01f, 100000.0f) : normal.pixelsPerMeter;
    for (int c = 0; c < 2; ++c) {
        s.pivot[c]    = std::isfinite(s.pivot[c]) ? std::clamp(s.pivot[c], -100.0f, 100.0f) : normal.pivot[c];
        s.repeat[c]   = std::isfinite(s.repeat[c]) ? std::clamp(s.repeat[c], 0.01f, 10000.0f) : normal.repeat[c];
        s.parallax[c] = std::isfinite(s.parallax[c]) ? std::clamp(s.parallax[c], -10.0f, 10.0f) : normal.parallax[c];
    }
    for (int c = 0; c < 4; ++c)
        s.color[c] = std::isfinite(s.color[c]) ? std::clamp(s.color[c], 0.0f, c == 3 ? 1.0f : 1000.0f) : 1.0f;
    return s;
}

json SpriteAnimatorToJson(const SpriteAnimator& a)
{
    json clips = json::array();
    for (const SpriteClip& c : a.clips)
        clips.push_back({{"name", c.name}, {"first", c.first}, {"count", c.count}, {"fps", c.fps}, {"loop", c.loop}});
    return {{"clips", std::move(clips)}, {"clip", a.clip}, {"speed", a.speed}, {"automatic", a.automatic}};
}

SpriteAnimator SpriteAnimatorFromJson(const json& j)
{
    SpriteAnimator a;
    if (const auto it = j.find("clips"); it != j.end() && it->is_array())
        for (const json& clip : *it) {
            if (!clip.is_object())
                continue;
            SpriteClip c;
            Read(clip, "name", c.name);
            Read(clip, "first", c.first);
            Read(clip, "count", c.count);
            Read(clip, "fps", c.fps);
            Read(clip, "loop", c.loop);
            c.first = std::clamp(c.first, 0, 1024 * 1024 - 1);
            c.count = std::clamp(c.count, 1, 1024 * 1024);
            c.fps   = std::isfinite(c.fps) ? std::clamp(c.fps, 0.0f, 1000.0f) : 8.0f;
            a.clips.push_back(std::move(c));
        }
    Read(j, "clip", a.clip);
    Read(j, "speed", a.speed);
    Read(j, "automatic", a.automatic);
    a.speed = std::isfinite(a.speed) ? std::clamp(a.speed, 0.0f, 100.0f) : 1.0f;
    return a;
}

constexpr const char* kTileDrawings[] = {"flat", "isometric"};

json TilesToJson(const TileGrid& tiles)
{
    json chunks = json::array();
    for (const TileChunk& chunk : tiles.Chunks())
        chunks.push_back({{"at", {chunk.at.x, chunk.at.y}}, {"tiles", TileGrid::ToText(chunk)}});
    return chunks;
}

json TileMapToJson(const TileMap& m)
{
    return {{"image", m.image},
            {"columns", m.columns},
            {"rows", m.rows},
            {"tileSize", m.tileSize},
            {"solid", m.solid},
            {"solidDepth", m.solidDepth},
            {"ground", m.ground},
            {"drawing", EnumToJson(m.drawing, kTileDrawings)},
            {"order", m.order},
            {"color", ToJson(m.color)},
            {"lit", m.lit},
            {"smooth", m.smooth},
            {"chunks", TilesToJson(m.tiles)}};
}

TileMap TileMapFromJson(const json& j)
{
    TileMap m;
    Read(j, "image", m.image);
    Read(j, "columns", m.columns);
    Read(j, "rows", m.rows);
    Read(j, "tileSize", m.tileSize);
    Read(j, "solidDepth", m.solidDepth);
    Read(j, "ground", m.ground);
    ReadEnum(j, "drawing", m.drawing, kTileDrawings);
    Read(j, "order", m.order);
    Read(j, "color", m.color);
    Read(j, "lit", m.lit);
    Read(j, "smooth", m.smooth);
    if (const auto it = j.find("solid"); it != j.end() && it->is_array())
        for (const json& tile : *it)
            if (tile.is_number_unsigned() && tile.get<std::uint64_t>() <= kMaxTileNumber)
                m.solid.push_back(tile.get<std::uint16_t>());
    if (const auto it = j.find("chunks"); it != j.end() && it->is_array()) {
        std::size_t broken = 0;
        std::vector<std::pair<glm::ivec2, const std::string*>> parts;
        for (const json& chunk : *it) {
            glm::ivec2 at(0);
            const auto place = chunk.is_object() ? chunk.find("at") : chunk.end();
            const auto tiles = chunk.is_object() ? chunk.find("tiles") : chunk.end();
            const bool ok    = place != chunk.end() && tiles != chunk.end() && place->is_array() && place->size() == 2 &&
                            (*place)[0].is_number_integer() && (*place)[1].is_number_integer() && tiles->is_string();
            if (ok)
                for (int c = 0; c < 2; ++c)
                    at[c] = static_cast<int>(std::clamp<std::int64_t>((*place)[static_cast<std::size_t>(c)].get<std::int64_t>(), -100000, 100000));
            if (ok)
                parts.emplace_back(at, &tiles->get_ref<const std::string&>());
            else
                ++broken;
        }
        // In the order of the grid: adding each one at the end is quick, also when a file has them the other way round.
        std::ranges::stable_sort(parts, [](const auto& a, const auto& b) { return a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x; });
        for (const auto& [at, text] : parts)
            broken += m.tiles.AddFromText(at, *text) ? 0u : 1u;
        if (broken > 0)
            ENGINE_WARN("Tile map '{}': {} damaged part(s) of the level left out", m.image, broken);
    }
    SanitizeTileMap(m);
    return m;
}

json MaterialOverridesToJson(const MaterialOverrides& m)
{
    json materials = json::array();
    for (const std::string& path : m.materials)
        materials.push_back(path);
    json parameters = json::array();
    for (const MaterialParameterOverride& p : m.parameters)
        parameters.push_back({{"name", p.name}, {"value", ToJson(p.value)}, {"submesh", p.submesh}});
    return {{"materials", std::move(materials)}, {"parameters", std::move(parameters)}};
}

MaterialOverrides MaterialOverridesFromJson(const json& j)
{
    MaterialOverrides m;
    if (const auto it = j.find("materials"); it != j.end() && it->is_array())
        for (const json& path : *it)
            m.materials.push_back(path.is_string() ? path.get<std::string>() : std::string{});
    if (const auto it = j.find("parameters"); it != j.end() && it->is_array())
        for (const json& p : *it) {
            MaterialParameterOverride o;
            Read(p, "name", o.name);
            Read(p, "value", o.value);
            Read(p, "submesh", o.submesh);
            if (o.name.empty())
                continue;
            for (int c = 0; c < 4; ++c)
                if (!std::isfinite(o.value[c]))
                    o.value[c] = 0.0f;
            o.submesh = std::max(o.submesh, -1);
            m.parameters.push_back(std::move(o));
        }
    return m;
}

json FogVolumeToJson(const FogVolume& f)
{
    return {{"halfExtents", ToJson(f.halfExtents)},
            {"density", f.density},
            {"albedo", ToJson(f.albedo)},
            {"emissive", ToJson(f.emissive)},
            {"edgeFade", f.edgeFade}};
}

FogVolume FogVolumeFromJson(const json& j)
{
    FogVolume f;
    Read(j, "halfExtents", f.halfExtents);
    Read(j, "density", f.density);
    Read(j, "albedo", f.albedo);
    Read(j, "emissive", f.emissive);
    Read(j, "edgeFade", f.edgeFade);
    const auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    f.halfExtents = glm::max(glm::abs(f.halfExtents), glm::vec3(1e-3f));
    f.density     = std::clamp(finite(f.density, 0.1f), 0.0f, 100.0f);
    f.albedo      = glm::clamp(f.albedo, glm::vec3(0.0f), glm::vec3(1.0f));
    f.emissive    = glm::max(f.emissive, glm::vec3(0.0f));
    f.edgeFade    = std::max(finite(f.edgeFade, 1.0f), 0.0f);
    return f;
}

json TerrainToJson(const Terrain& t, const std::string& data)
{
    return {{"data", data},
            {"castShadows", t.castShadows},
            {"collision", t.collision},
            {"navigation", t.navigation},
            {"lodDistance", t.lodDistance},
            {"foliageDensity", t.foliageDensity},
            {"foliageDistance", t.foliageDistance}};
}

Terrain TerrainFromJson(const json& j)
{
    Terrain t;
    Read(j, "data", t.data);
    Read(j, "castShadows", t.castShadows);
    Read(j, "collision", t.collision);
    Read(j, "navigation", t.navigation);
    Read(j, "lodDistance", t.lodDistance);
    Read(j, "foliageDensity", t.foliageDensity);
    Read(j, "foliageDistance", t.foliageDistance);
    const auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    t.lodDistance     = std::clamp(finite(t.lodDistance, 24.0f), 1.0f, 10000.0f);
    t.foliageDensity  = std::clamp(finite(t.foliageDensity, 1.0f), 0.0f, 10.0f);
    t.foliageDistance = std::clamp(finite(t.foliageDistance, 1.0f), 0.0f, 10.0f);
    return t;
}

Decal DecalFromJson(const json& j)
{
    Decal d;
    Read(j, "halfExtents", d.halfExtents);
    Read(j, "albedo", d.albedo);
    Read(j, "normal", d.normal);
    Read(j, "mask", d.mask);
    Read(j, "emissive", d.emissive);
    Read(j, "color", d.color);
    Read(j, "emissiveColor", d.emissiveColor);
    Read(j, "roughness", d.roughness);
    Read(j, "metallic", d.metallic);
    Read(j, "materialOpacity", d.materialOpacity);
    Read(j, "normalStrength", d.normalStrength);
    Read(j, "angleFade", d.angleFade);
    Read(j, "edgeFade", d.edgeFade);
    Read(j, "sortOrder", d.sortOrder);
    Read(j, "lifetime", d.lifetime);
    Read(j, "fadeOut", d.fadeOut);
    Read(j, "age", d.age);
    const auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    d.halfExtents     = glm::max(glm::abs(d.halfExtents), glm::vec3(1e-3f));
    d.roughness       = std::clamp(finite(d.roughness, 0.6f), 0.0f, 1.0f);
    d.metallic        = std::clamp(finite(d.metallic, 0.0f), 0.0f, 1.0f);
    d.materialOpacity = std::clamp(finite(d.materialOpacity, 1.0f), 0.0f, 1.0f);
    d.normalStrength  = std::clamp(finite(d.normalStrength, 1.0f), 0.0f, 4.0f);
    d.angleFade       = std::clamp(finite(d.angleFade, 70.0f), 0.0f, 89.0f);
    d.edgeFade        = std::clamp(finite(d.edgeFade, 0.1f), 0.0f, 1.0f);
    d.lifetime        = std::max(finite(d.lifetime, 0.0f), 0.0f);
    d.fadeOut         = std::max(finite(d.fadeOut, 1.0f), 0.0f);
    d.age             = std::max(finite(d.age, 0.0f), 0.0f);
    return d;
}

json AnimationControllerToJson(const AnimationController& a, const std::string& graph)
{
    return {{"graph", graph},
            {"enabled", a.enabled},
            {"speed", a.speed},
            {"applyRootMotion", a.applyRootMotion},
            {"ik", a.ik}};
}

AnimationController AnimationControllerFromJson(const json& j)
{
    AnimationController a;
    Read(j, "graph", a.graph);
    Read(j, "enabled", a.enabled);
    Read(j, "speed", a.speed);
    Read(j, "applyRootMotion", a.applyRootMotion);
    Read(j, "ik", a.ik);
    a.speed = std::isfinite(a.speed) ? std::clamp(a.speed, 0.0f, 100.0f) : 1.0f;
    return a;
}

ParticleSystem ParticleSystemFromJson(const json& j)
{
    ParticleSystem p;
    Read(j, "effect", p.effect);
    Read(j, "autoPlay", p.autoPlay);
    Read(j, "speed", p.speed);
    Read(j, "seed", p.seed);
    Read(j, "spawnScale", p.spawnScale);
    Read(j, "sizeScale", p.sizeScale);
    Read(j, "velocityScale", p.velocityScale);
    Read(j, "lifetimeScale", p.lifetimeScale);
    Read(j, "tint", p.tint);
    p.speed         = std::clamp(p.speed, 0.0f, 100.0f);
    p.spawnScale    = std::max(p.spawnScale, 0.0f);
    p.sizeScale     = std::max(p.sizeScale, 0.0f);
    p.velocityScale = std::max(p.velocityScale, 0.0f);
    p.lifetimeScale = std::max(p.lifetimeScale, 0.0f);
    p.tint          = glm::max(p.tint, glm::vec4(0.0f));
    return p;
}

json ReverbToJson(const ReverbParams& p)
{
    return {{"roomSize", p.roomSize}, {"damping", p.damping}, {"wet", p.wet}, {"width", p.width}};
}

ReverbParams ReverbFromJson(const json& j, ReverbParams p)
{
    Read(j, "roomSize", p.roomSize);
    Read(j, "damping", p.damping);
    Read(j, "wet", p.wet);
    Read(j, "width", p.width);
    return p;
}

json ReverbZoneToJson(const ReverbZone& z)
{
    return {{"halfExtents", ToJson(z.halfExtents)}, {"blendDistance", z.blendDistance}, {"reverb", ReverbToJson(z.reverb)}};
}

ReverbZone ReverbZoneFromJson(const json& j)
{
    ReverbZone z;
    Read(j, "halfExtents", z.halfExtents);
    Read(j, "blendDistance", z.blendDistance);
    if (const auto it = j.find("reverb"); it != j.end())
        z.reverb = ReverbFromJson(*it, z.reverb);
    z.halfExtents   = glm::max(z.halfExtents, glm::vec3(0.0f));
    z.blendDistance = std::max(z.blendDistance, 0.0f);
    return z;
}

json PrimitiveToJson(const PrimitiveDesc& p)
{
    return {{"shape", ToString(p.shape)}, {"size", p.size},          {"baseColor", ToJson(p.baseColor)},
            {"metallic", p.metallic},     {"roughness", p.roughness}};
}

PrimitiveDesc PrimitiveFromJson(const json& j)
{
    PrimitiveDesc p;
    std::string   shape = ToString(p.shape);
    Read(j, "shape", shape);
    p.shape = PrimitiveShapeFromString(shape).value_or(PrimitiveShape::Box);
    Read(j, "size", p.size);
    Read(j, "baseColor", p.baseColor);
    Read(j, "metallic", p.metallic);
    Read(j, "roughness", p.roughness);
    return p;
}

// Without an asset manager (command line tools, tests) no model can be loaded: the reference itself
// gets a handle that no manager knows (its generation), so the scene keeps it and saves it again.
constexpr std::uint32_t kReferenceGeneration = ~std::uint32_t{0};
struct ModelReferences {
    std::mutex                                     mutex;
    std::vector<json>                              refs; // canonical, absolute; index = the handle's
    std::unordered_map<std::string, std::uint32_t> byKey;
};
ModelReferences& References()
{
    static ModelReferences references;
    return references;
}

} // namespace

namespace SceneJson {

std::string ToUtf8(const std::filesystem::path& path)
{
    const std::u8string s = path.generic_u8string();
    return {s.begin(), s.end()};
}
std::filesystem::path FromUtf8(const std::string& s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
std::string NormalizedFile(const std::filesystem::path& path)
{
    // Same as the AssetManager's cache keys: absolute() first, then resolve what exists.
    std::error_code             ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    const std::filesystem::path base     = ec ? path : absolute;
    const std::filesystem::path result   = std::filesystem::weakly_canonical(base, ec);
    return ToUtf8(ec ? base.lexically_normal() : result);
}
std::string RelativeFile(const std::string& file, const std::filesystem::path& dir)
{
    return StoreRelativePath(NormalizedFile(FromUtf8(file)), FromUtf8(NormalizedFile(dir)));
}

json CanonicalModelRef(const json& model)
{
    if (!model.is_object())
        return model;
    if (const auto it = model.find("primitive"); it != model.end())
        return {{"primitive", PrimitiveToJson(PrimitiveFromJson(*it))}};
    if (const auto it = model.find("file"); it != model.end() && it->is_string())
        return {{"file", NormalizedFile(FromUtf8(it->get<std::string>()))}};
    return model;
}

json ModelRefs::Write(ModelHandle handle)
{
    if (Memory())
        return {{"handle", {handle.index, handle.generation}}};
    if (handle.generation == kReferenceGeneration) { // loaded without an asset manager
        ModelReferences&  references = References();
        const std::scoped_lock lock(references.mutex);
        if (handle.index < references.refs.size()) {
            json ref = references.refs[handle.index];
            if (const auto it = ref.find("file"); it != ref.end() && mode == PathMode::File)
                *it = RelativeFile(it->get<std::string>(), baseDir);
            return ref;
        }
    }
    if (constAssets) {
        const ModelSource source = constAssets->Source(handle);
        if (source.primitive)
            return {{"primitive", PrimitiveToJson(*source.primitive)}};
        if (!source.file.empty()) {
            if (mode == PathMode::Absolute)
                return {{"file", NormalizedFile(source.file)}};
            return {{"file", RelativeFile(ToUtf8(source.file), baseDir)}};
        }
    }
    if (warned.insert(handle.index).second)
        ENGINE_WARN("Scene save: a generated model (AssetManager::CreateModel) or a model without an asset "
                    "manager cannot be saved - its mesh renderers are skipped");
    return nullptr;
}

// Other files (scripts, sounds): relative to the scene file when saving, back to absolute on load.
std::string ModelRefs::WritePath(const std::string& path) const
{
    if (Memory() || path.empty())
        return path;
    if (mode == PathMode::Absolute)
        return NormalizedFile(FromUtf8(path));
    return RelativeFile(path, baseDir);
}
std::string ModelRefs::ReadPath(const std::string& path) const
{
    const std::filesystem::path file = FromUtf8(path);
    if (Memory() || path.empty() || !file.is_relative())
        return path;
    if (mode == PathMode::Absolute)
        return NormalizedFile(file);
    return ToUtf8((baseDir / file).lexically_normal());
}

ModelHandle ModelRefs::Read(const json& j)
{
    if (Memory()) {
        const json& h = j.at("handle");
        return {h.at(0).get<std::uint32_t>(), h.at(1).get<std::uint32_t>()};
    }
    if (!assets) {
        json       ref  = j;
        const auto path = ref.is_object() ? ref.find("file") : ref.end();
        if (ref.is_object() && path != ref.end() && path->is_string()) {
            const std::filesystem::path file = FromUtf8(path->get<std::string>());
            *path = ToUtf8(file.is_relative() && mode == PathMode::File ? baseDir / file : file);
        } else if (!ref.is_object() || !ref.contains("primitive")) {
            return {};
        }
        ref = CanonicalModelRef(ref);
        ModelReferences&       references = References();
        const std::scoped_lock lock(references.mutex);
        const auto [it, added] = references.byKey.try_emplace(ref.dump(), static_cast<std::uint32_t>(references.refs.size()));
        if (added)
            references.refs.push_back(std::move(ref));
        return {it->second, kReferenceGeneration};
    }
    if (const auto it = j.find("primitive"); it != j.end()) {
        const PrimitiveDesc desc = PrimitiveFromJson(*it);
        auto [slot, added]       = acquired->try_emplace(PrimitiveKey(desc));
        if (added)
            slot->second = assets->CreatePrimitive(desc);
        return slot->second;
    }
    std::filesystem::path file = FromUtf8(j.at("file").get<std::string>()); // a broken reference fails the level
    if (file.is_relative() && mode == PathMode::File)
        file = baseDir / file;
    auto [slot, added] = acquired->try_emplace(NormalizedFile(file));
    if (added)
        slot->second = assets->LoadModel(file);
    return slot->second;
}

// UUID + components (the hierarchy is added by the callers).
json EntityToJson(const Registry& r, Entity e, ModelRefs& models)
{
    const Transform& t = r.Get<Transform>(e);
    json             j{{"uuid", r.Get<Uuid>(e).value},
                       {"name", r.Get<Name>(e).value},
                       {"transform",
                        {{"position", ToJson(t.position)}, {"rotation", ToJson(t.rotation)}, {"scale", ToJson(t.scale)}}}};
    if (const auto* mesh = r.TryGet<MeshRenderer>(e)) {
        json model = models.Write(mesh->model);
        if (!model.is_null())
            j["mesh"] = {{"model", std::move(model)}, {"index", mesh->meshIndex}};
    }
    if (const auto* light = r.TryGet<Light>(e))
        j["light"] = LightToJson(*light);
    if (const auto* instance = r.TryGet<ModelInstance>(e)) {
        json model = models.Write(instance->model);
        if (!model.is_null())
            j["modelInstance"] = {{"model", std::move(model)}};
    }
    if (const auto* morph = r.TryGet<MorphWeights>(e))
        j["morphWeights"] = morph->weights;
    if (const auto* animator = r.TryGet<Animator>(e)) {
        j["animator"] = {{"clipIndex", animator->clipIndex},
                          {"blendClipIndex", animator->blendClipIndex},
                          {"blendWeight", animator->blendWeight},
                          {"speed", animator->speed},
                          {"looping", animator->looping},
                          {"playing", animator->playing},
                          {"rootMotionNode", animator->rootMotionNode},
                          {"applyRootMotion", animator->applyRootMotion}};
    }
    if (const auto* canvas = r.TryGet<UiCanvas>(e))
        j["uiCanvas"] = {{"designSize", ToJson(canvas->designSize)},
                          {"sortOrder", canvas->sortOrder},
                          {"scaleWithViewport", canvas->scaleWithViewport},
                          {"visible", canvas->visible}};
    if (const auto* widget = r.TryGet<UiWidget>(e))
        j["uiWidget"] = {{"type", UiWidgetTypeName(widget->type)},
                         {"anchorMin", ToJson(widget->anchorMin)},
                         {"anchorMax", ToJson(widget->anchorMax)},
                         {"offsetMin", ToJson(widget->offsetMin)},
                         {"offsetMax", ToJson(widget->offsetMax)},
                         {"pivot", ToJson(widget->pivot)},
                         {"color", ToJson(widget->color)},
                         {"background", ToJson(widget->background)},
                         {"text", widget->text},
                         {"image", widget->image},
                         {"value", widget->value},
                         {"minimum", widget->minimum},
                         {"maximum", widget->maximum},
                         {"fontSize", widget->fontSize},
                         {"checked", widget->checked},
                         {"visible", widget->visible},
                         {"enabled", widget->enabled},
                         {"interactable", widget->interactable}};
    if (const auto* node = r.TryGet<ModelNodeRef>(e))
        j["modelNode"] = node->node;
    if (const auto* body = r.TryGet<RigidBody>(e))
        j["rigidBody"] = RigidBodyToJson(*body);
    if (const auto* collider = r.TryGet<Collider>(e)) {
        json c = ColliderToJson(*collider);
        if (!collider->material.empty())
            c["material"] = collider->material;
        if (!collider->meshMaterials.empty()) {
            json materials = json::object();
            for (const auto& [name, path] : collider->meshMaterials)
                materials[name] = path;
            c["meshMaterials"] = std::move(materials);
        }
        j["collider"] = std::move(c);
    }
    if (const auto* character = r.TryGet<CharacterController>(e))
        j["character"] = CharacterToJson(*character);
    if (const auto* player = r.TryGet<PlayerController>(e))
        j["player"] = PlayerToJson(*player);
    if (const auto* joint = r.TryGet<Joint>(e))
        j["joint"] = JointToJson(*joint);
    if (const auto* ragdoll = r.TryGet<Ragdoll>(e))
        j["ragdoll"] = {{"simulate", ragdoll->simulate}, {"mass", ragdoll->mass}};
    if (r.Has<RagdollBone>(e))
        j["ragdollBone"] = json::object();
    if (const auto* cam = r.TryGet<CameraComponent>(e))
        j["cameraComponent"] = {{"fovY", cam->fovY}, {"nearPlane", cam->nearPlane}, {"primary", cam->primary},
                                {"parallel", cam->parallel}, {"viewHeight", cam->viewHeight}};
    if (const auto* script = r.TryGet<ScriptComponent>(e)) {
        json s{{"graph", script->graph}};
        if (!script->variables.empty()) {
            json vars = json::object();
            for (const auto& [name, v] : script->variables) {
                const PinType type = TypeOf(v.value);
                vars[name] = v.entityUuid ? json{{"type", "entity"}, {"uuid", v.entityUuid}}
                                          : json{{"type", ToString(type)}, {"value", ScriptValueToJson(v.value)}};
            }
            s["variables"] = std::move(vars);
        }
        j["script"] = std::move(s);
    }
    if (const auto* tags = r.TryGet<Tags>(e))
        j["tags"] = tags->values;
    if (const auto* source = r.TryGet<AudioSource>(e))
        j["audioSource"] = AudioSourceToJson(*source, source->sound);
    if (r.Has<AudioListener>(e))
        j["audioListener"] = json::object();
    if (const auto* decal = r.TryGet<Decal>(e))
        j["decal"] = DecalToJson(*decal);
    if (const auto* fog = r.TryGet<FogVolume>(e))
        j["fogVolume"] = FogVolumeToJson(*fog);
    if (const auto* materials = r.TryGet<MaterialOverrides>(e))
        j["materialOverrides"] = MaterialOverridesToJson(*materials);
    if (const auto* terrain = r.TryGet<Terrain>(e))
        j["terrain"] = TerrainToJson(*terrain, terrain->data);
    if (const auto* particles = r.TryGet<ParticleSystem>(e))
        j["particleSystem"] = ParticleSystemToJson(*particles, particles->effect);
    if (const auto* controller = r.TryGet<AnimationController>(e))
        j["animationController"] = AnimationControllerToJson(*controller, controller->graph);
    if (const auto* zone = r.TryGet<ReverbZone>(e))
        j["reverbZone"] = ReverbZoneToJson(*zone);
    if (const auto* navBounds = r.TryGet<NavMeshBounds>(e))
        j["navMeshBounds"] = {{"halfExtents", ToJson(navBounds->halfExtents)}};
    if (const auto* navArea = r.TryGet<NavArea>(e))
        j["navArea"] = NavAreaToJson(*navArea);
    if (const auto* navLink = r.TryGet<NavLink>(e))
        j["navLink"] = NavLinkToJson(*navLink);
    if (const auto* navObstacle = r.TryGet<NavObstacle>(e))
        j["navObstacle"] = NavObstacleToJson(*navObstacle);
    if (const auto* navAgent = r.TryGet<NavAgent>(e))
        j["navAgent"] = NavAgentToJson(*navAgent);
    if (const auto* ai = r.TryGet<AiController>(e))
        j["aiController"] = AiControllerToJson(*ai, ai->behavior);
    if (const auto* sprite = r.TryGet<Sprite>(e))
        j["sprite"] = SpriteToJson(*sprite);
    if (const auto* animator = r.TryGet<SpriteAnimator>(e))
        j["spriteAnimator"] = SpriteAnimatorToJson(*animator);
    if (const auto* map = r.TryGet<TileMap>(e))
        j["tileMap"] = TileMapToJson(*map);
    if (const auto* aiTarget = r.TryGet<AiTarget>(e))
        j["aiTarget"] = AiTargetToJson(*aiTarget);
    if (const auto* health = r.TryGet<Health>(e))
        j["health"] = HealthToJson(*health);
    if (const auto* volume = r.TryGet<LevelStreamingVolume>(e))
        j["levelStreamingVolume"] = {{"level", volume->level},
                                     {"halfExtents", ToJson(volume->halfExtents)},
                                     {"loadMargin", volume->loadMargin},
                                     {"unloadMargin", volume->unloadMargin}};
    if (r.Has<StreamingSource>(e))
        j["streamingSource"] = json::object();
    if (models.Memory()) { // files store prefab instances as root + overrides (see SaveSceneFile)
        if (const auto* instance = r.TryGet<PrefabInstance>(e))
            j["prefabInstance"] = {{"file", instance->prefab}};
        if (const auto* link = r.TryGet<PrefabLink>(e))
            j["prefabLink"] = {{"instance", link->instance}, {"source", link->source}};
        if (const auto* owned = r.TryGet<ConstructionOwned>(e))
            j["constructionOwned"] = owned->owner;
    }
    // Files: every stored path (AssetPaths.h; models were written by `models` above) relative to the file.
    if (!models.Memory())
        VisitEntityPaths(j, [&](json& value, const StoredPathInfo& info) {
            if (info.kind != StoredPathKind::Model)
                value = models.WritePath(value.get<std::string>());
        });
    return j;
}

template <class T, class F>
void ApplyOptional(Registry& r, Entity e, const json& j, const char* key, F fromJson)
{
    if (const auto it = j.find(key); it != j.end())
        r.EmplaceOrReplace<T>(e, fromJson(*it));
    else
        r.Remove<T>(e);
}

// Overwrites the components with the JSON's; components missing there are removed.
void ApplyComponents(Scene& scene, Entity e, const json& stored, ModelRefs& models)
{
    // Files: every stored path (AssetPaths.h) back to absolute first; models are read by `models`.
    json resolved;
    if (!models.Memory()) {
        resolved = stored;
        VisitEntityPaths(resolved, [&](json& value, const StoredPathInfo& info) {
            if (info.kind != StoredPathKind::Model)
                value = models.ReadPath(value.get<std::string>());
        });
    }
    const json& j = models.Memory() ? stored : resolved;
    Registry& r = scene.GetRegistry();
    Read(j, "name", r.Get<Name>(e).value);
    if (const auto it = j.find("transform"); it != j.end()) {
        Transform t;
        Read(*it, "position", t.position);
        Read(*it, "rotation", t.rotation);
        Read(*it, "scale", t.scale);
        scene.SetTransform(e, t);
    }
    if (const auto it = j.find("mesh"); it != j.end()) {
        MeshRenderer mesh{.model = models.Read(it->at("model")), .meshIndex = 0};
        Read(*it, "index", mesh.meshIndex);
        r.EmplaceOrReplace<MeshRenderer>(e, mesh);
    } else {
        r.Remove<MeshRenderer>(e);
    }
    if (const auto it = j.find("light"); it != j.end())
        r.EmplaceOrReplace<Light>(e, LightFromJson(*it));
    else
        r.Remove<Light>(e);
    if (const auto it = j.find("modelInstance"); it != j.end())
        r.EmplaceOrReplace<ModelInstance>(e, ModelInstance{.model = models.Read(it->at("model"))});
    else
        r.Remove<ModelInstance>(e);
    ApplyOptional<MorphWeights>(r, e, j, "morphWeights", [](const json& data) {
        MorphWeights morph;
        if (data.is_array())
            for (const json& w : data)
                if (morph.weights.size() < kMaxMorphTargets)
                    morph.weights.push_back(w.is_number() && std::isfinite(w.get<float>()) ? w.get<float>() : 0.0f);
        return morph;
    });
    ApplyOptional<Animator>(r, e, j, "animator", [](const json& data) {
        Animator animator;
        Read(data, "clipIndex", animator.clipIndex);
        Read(data, "blendClipIndex", animator.blendClipIndex);
        Read(data, "blendWeight", animator.blendWeight);
        Read(data, "speed", animator.speed);
        Read(data, "looping", animator.looping);
        Read(data, "playing", animator.playing);
        Read(data, "rootMotionNode", animator.rootMotionNode);
        Read(data, "applyRootMotion", animator.applyRootMotion);
        if (!std::isfinite(animator.blendWeight))
            animator.blendWeight = 0.0f;
        animator.blendWeight = std::clamp(animator.blendWeight, 0.0f, 1.0f);
        if (!std::isfinite(animator.speed) || animator.speed < 0.0f)
            animator.speed = 1.0f;
        animator.timeSeconds = 0.0f;
        animator.blendTimeSeconds = 0.0f;
        animator.sampledClip = ~std::uint32_t{0};
        animator.sampledBlendClip = ~std::uint32_t{0};
        return animator;
    });
    ApplyOptional<UiCanvas>(r, e, j, "uiCanvas", [](const json& data) {
        UiCanvas canvas;
        Read(data, "designSize", canvas.designSize);
        Read(data, "sortOrder", canvas.sortOrder);
        Read(data, "scaleWithViewport", canvas.scaleWithViewport);
        Read(data, "visible", canvas.visible);
        if (!std::isfinite(canvas.designSize.x) || canvas.designSize.x <= 0.0f)
            canvas.designSize.x = 1920.0f;
        if (!std::isfinite(canvas.designSize.y) || canvas.designSize.y <= 0.0f)
            canvas.designSize.y = 1080.0f;
        return canvas;
    });
    ApplyOptional<UiWidget>(r, e, j, "uiWidget", [&](const json& data) {
        UiWidget widget;
        std::string type;
        Read(data, "type", type);
        widget.type = UiWidgetTypeFromName(type);
        Read(data, "anchorMin", widget.anchorMin);
        Read(data, "anchorMax", widget.anchorMax);
        Read(data, "offsetMin", widget.offsetMin);
        Read(data, "offsetMax", widget.offsetMax);
        Read(data, "pivot", widget.pivot);
        Read(data, "color", widget.color);
        Read(data, "background", widget.background);
        Read(data, "text", widget.text);
        Read(data, "image", widget.image);
        Read(data, "value", widget.value);
        Read(data, "minimum", widget.minimum);
        Read(data, "maximum", widget.maximum);
        Read(data, "fontSize", widget.fontSize);
        Read(data, "checked", widget.checked);
        Read(data, "visible", widget.visible);
        Read(data, "enabled", widget.enabled);
        Read(data, "interactable", widget.interactable);
        if (!std::isfinite(widget.value)) widget.value = 0.0f;
        if (!std::isfinite(widget.minimum)) widget.minimum = 0.0f;
        if (!std::isfinite(widget.maximum)) widget.maximum = 1.0f;
        if (!std::isfinite(widget.fontSize) || widget.fontSize <= 0.0f) widget.fontSize = 24.0f;
        return widget;
    });
    if (const auto it = j.find("modelNode"); it != j.end())
        r.EmplaceOrReplace<ModelNodeRef>(e, ModelNodeRef{.node = As<std::uint32_t>(*it).value_or(~0u)});
    else
        r.Remove<ModelNodeRef>(e);
    ApplyOptional<RigidBody>(r, e, j, "rigidBody", RigidBodyFromJson);
    ApplyOptional<Collider>(r, e, j, "collider", [&](const json& c) {
        return ColliderFromJson(c);
    });
    ApplyOptional<CharacterController>(r, e, j, "character", CharacterFromJson);
    ApplyOptional<PlayerController>(r, e, j, "player", PlayerFromJson);
    ApplyOptional<Joint>(r, e, j, "joint", JointFromJson);
    ApplyOptional<Ragdoll>(r, e, j, "ragdoll", [](const json& d) {
        Ragdoll ragdoll;
        Read(d, "simulate", ragdoll.simulate);
        Read(d, "mass", ragdoll.mass);
        ragdoll.mass = std::max(ragdoll.mass, 0.01f);
        return ragdoll;
    });
    ApplyOptional<RagdollBone>(r, e, j, "ragdollBone", [](const json&) { return RagdollBone{}; });
    ApplyOptional<CameraComponent>(r, e, j, "cameraComponent", [](const json& c) {
        CameraComponent cam;
        Read(c, "fovY", cam.fovY);
        Read(c, "nearPlane", cam.nearPlane);
        Read(c, "primary", cam.primary);
        Read(c, "parallel", cam.parallel);
        Read(c, "viewHeight", cam.viewHeight);
        cam.viewHeight = std::isfinite(cam.viewHeight) ? std::clamp(cam.viewHeight, 0.01f, 100000.0f) : 10.0f;
        cam.fovY      = std::clamp(cam.fovY, 0.05f, 3.0f);
        cam.nearPlane = std::max(cam.nearPlane, 1e-4f);
        return cam;
    });
    ApplyOptional<ScriptComponent>(r, e, j, "script", [&](const json& s) {
        ScriptComponent script;
        Read(s, "graph", script.graph);
        if (const auto vars = s.find("variables"); vars != s.end() && vars->is_object())
            for (auto it = vars->begin(); it != vars->end(); ++it) {
                ScriptVariableOverride v;
                const PinType type = PinTypeFromString(it->value("type", std::string("float"))).value_or(PinType::Float);
                if (type == PinType::Entity) {
                    v.value      = NullEntity;
                    v.entityUuid = it->value("uuid", std::uint64_t{0});
                } else if (type.kind != PinKind::Exec) {
                    v.value = ScriptValueFromJson(it->value("value", json()), type);
                }
                script.variables[it.key()] = std::move(v);
            }
        return script;
    });
    ApplyOptional<Tags>(r, e, j, "tags", [](const json& t) {
        Tags tags;
        if (t.is_array())
            for (const json& v : t)
                if (v.is_string() && !v.get<std::string>().empty())
                    tags.values.push_back(v.get<std::string>());
        return tags;
    });
    ApplyOptional<AudioSource>(r, e, j, "audioSource", [&](const json& a) {
        return AudioSourceFromJson(a);
    });
    ApplyOptional<AudioListener>(r, e, j, "audioListener", [](const json&) { return AudioListener{}; });
    ApplyOptional<ParticleSystem>(r, e, j, "particleSystem", [&](const json& p) {
        return ParticleSystemFromJson(p);
    });
    ApplyOptional<Decal>(r, e, j, "decal", [](const json& d) { return DecalFromJson(d); });
    ApplyOptional<FogVolume>(r, e, j, "fogVolume", [](const json& f) { return FogVolumeFromJson(f); });
    ApplyOptional<MaterialOverrides>(r, e, j, "materialOverrides",
                                     [](const json& m) { return MaterialOverridesFromJson(m); });
    ApplyOptional<Terrain>(r, e, j, "terrain", [&](const json& t) {
        return TerrainFromJson(t);
    });
    ApplyOptional<AnimationController>(r, e, j, "animationController", [&](const json& a) {
        return AnimationControllerFromJson(a);
    });
    ApplyOptional<ReverbZone>(r, e, j, "reverbZone", ReverbZoneFromJson);
    ApplyOptional<NavMeshBounds>(r, e, j, "navMeshBounds", [](const json& b) {
        NavMeshBounds bounds;
        Read(b, "halfExtents", bounds.halfExtents);
        bounds.halfExtents = glm::max(bounds.halfExtents, glm::vec3(0.0f));
        return bounds;
    });
    ApplyOptional<NavArea>(r, e, j, "navArea", NavAreaFromJson);
    ApplyOptional<NavLink>(r, e, j, "navLink", NavLinkFromJson);
    ApplyOptional<NavObstacle>(r, e, j, "navObstacle", NavObstacleFromJson);
    ApplyOptional<NavAgent>(r, e, j, "navAgent", NavAgentFromJson);
    ApplyOptional<AiController>(r, e, j, "aiController", AiControllerFromJson);
    ApplyOptional<Sprite>(r, e, j, "sprite", SpriteFromJson);
    ApplyOptional<SpriteAnimator>(r, e, j, "spriteAnimator", SpriteAnimatorFromJson);
    ApplyOptional<TileMap>(r, e, j, "tileMap", TileMapFromJson);
    ApplyOptional<AiTarget>(r, e, j, "aiTarget", AiTargetFromJson);
    ApplyOptional<Health>(r, e, j, "health", HealthFromJson);
    ApplyOptional<LevelStreamingVolume>(r, e, j, "levelStreamingVolume", [&](const json& v) {
        LevelStreamingVolume volume;
        Read(v, "level", volume.level);
        Read(v, "halfExtents", volume.halfExtents);
        Read(v, "loadMargin", volume.loadMargin);
        Read(v, "unloadMargin", volume.unloadMargin);
        volume.halfExtents  = glm::max(volume.halfExtents, glm::vec3(0.0f));
        volume.loadMargin   = std::max(volume.loadMargin, 0.0f);
        volume.unloadMargin = std::max(volume.unloadMargin, 0.0f);
        return volume;
    });
    ApplyOptional<StreamingSource>(r, e, j, "streamingSource", [](const json&) { return StreamingSource{}; });
    if (models.Memory()) {
        if (const auto it = j.find("prefabInstance"); it != j.end()) {
            const std::string file     = it->value("file", std::string());
            const auto*       existing = r.TryGet<PrefabInstance>(e);
            if (!existing || existing->prefab != file) // same prefab: keep what it was built from
                r.EmplaceOrReplace<PrefabInstance>(e, PrefabInstance(file));
        } else {
            r.Remove<PrefabInstance>(e);
        }
        ApplyOptional<PrefabLink>(r, e, j, "prefabLink", [](const json& l) {
            PrefabLink link;
            Read(l, "instance", link.instance);
            Read(l, "source", link.source);
            return link;
        });
        ApplyOptional<ConstructionOwned>(r, e, j, "constructionOwned",
                                         [](const json& o) { return ConstructionOwned{As<std::uint64_t>(o).value_or(0)}; });
    }
    scene.MarkChanged(e); // bounds / shadow caches
}

// Made by a construction script (itself or below such an entity)?
bool IsConstructed(const Registry& r, Entity e)
{
    for (; e != NullEntity && r.Valid(e); e = r.Get<Hierarchy>(e).parent)
        if (r.Has<ConstructionOwned>(e))
            return true;
    return false;
}

bool IsStreamed(const Registry& r, Entity e)
{
    for (; e != NullEntity && r.Valid(e); e = r.Get<Hierarchy>(e).parent)
        if (r.Has<StreamedLevel>(e))
            return true;
    return false;
}

// Pre-order (parents first) over the subtree of `root`, children in their order.
void CollectSubtree(const Registry& r, Entity root, std::vector<Entity>& out)
{
    std::vector<Entity> stack{root};
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        out.push_back(e);
        const auto& children = r.Get<Hierarchy>(e).children;
        stack.insert(stack.end(), children.rbegin(), children.rend());
    }
}

std::uint64_t UuidOf(const Registry& r, Entity e)
{
    return e == NullEntity ? 0 : r.Get<Uuid>(e).value;
}

} // namespace SceneJson

namespace {

// --- Settings ---------------------------------------------------------------------------------

json RendererToJson(const SceneRenderer& sr)
{
    const SkySettings& sky = sr.lighting.sky;
    const PostSettings& p  = sr.post;
    const ShadowSettings& s = sr.shadows;
    const AoSettings& ao    = sr.ao;
    const LocalShadowSettings& ls = sr.localShadows;
    const FogSettings& f    = sr.fog;
    return {
        {"lighting",
         {{"sunDirection", ToJson(sky.sunDirection)}, {"sunColor", ToJson(sky.sunColor)},
          {"sunIntensity", sky.sunIntensity}, {"skyIntensity", sky.skyIntensity},
          {"iblIntensity", sr.lighting.iblIntensity}, {"plainBackground", sr.lighting.plainBackground},
          {"background", ToJson(sr.lighting.background)}}},
        {"post",
         {{"exposure", p.exposure}, {"tonemapper", ToString(p.tonemapper)}, {"bloom", p.bloom},
          {"bloomStrength", p.bloomStrength}, {"bloomRadius", p.bloomRadius}, {"autoExposure", p.autoExposure},
          {"exposureKey", p.exposureKey}, {"adaptationSpeed", p.adaptationSpeed},
          {"minLogLuminance", p.minLogLuminance}, {"maxLogLuminance", p.maxLogLuminance}}},
        {"shadows",
         {{"enabled", s.enabled}, {"cascadeCount", s.cascadeCount}, {"resolution", s.resolution},
          {"maxDistance", s.maxDistance}, {"splitLambda", s.splitLambda}, {"depthBias", s.depthBias},
          {"slopeBias", s.slopeBias}, {"normalBias", s.normalBias}, {"filterRadius", s.filterRadius},
          {"cascadeBlend", s.cascadeBlend}, {"sunAngle", s.sunAngle}, {"maxSoftness", s.maxSoftness},
          {"cacheFar", s.cacheFar}}},
        {"ao",
         {{"enabled", ao.enabled}, {"radius", ao.radius}, {"falloff", ao.falloff}, {"power", ao.power},
          {"sliceCount", ao.sliceCount}, {"stepsPerSide", ao.stepsPerSide}, {"sharpness", ao.sharpness},
          {"temporal", ao.temporal}}},
        {"lights", {{"enabled", sr.lights.enabled}, {"clusterFar", sr.lights.clusterFar}}},
        {"localShadows",
         {{"enabled", ls.enabled}, {"atlasSize", ls.atlasSize}, {"maxLights", ls.maxLights},
          {"maxTileSize", ls.maxTileSize}, {"minTileSize", ls.minTileSize}, {"depthBias", ls.depthBias},
          {"slopeBias", ls.slopeBias}, {"normalBias", ls.normalBias}, {"filterRadius", ls.filterRadius},
          {"maxSoftness", ls.maxSoftness}}},
        {"culling", {{"gpuDriven", sr.culling.gpuDriven}, {"occlusion", sr.culling.occlusion}, {"lod", sr.culling.lod},
                     {"lodPixelError", sr.culling.lodPixelError}}}, // no debug state
        {"taa", {{"enabled", sr.taa.enabled}, {"feedback", sr.taa.feedback}, {"sharpness", sr.taa.sharpness},
                 {"renderScale", sr.taa.renderScale}}},
        {"ssr",
         {{"enabled", sr.ssr.enabled}, {"intensity", sr.ssr.intensity}, {"maxRoughness", sr.ssr.maxRoughness},
          {"thickness", sr.ssr.thickness}, {"maxDistance", sr.ssr.maxDistance}, {"maxSteps", sr.ssr.maxSteps},
          {"feedback", sr.ssr.feedback}}},
        {"decals", {{"enabled", sr.decals.enabled}}},
        {"fog",
         {{"enabled", f.enabled}, {"albedo", ToJson(f.albedo)}, {"density", f.density}, {"baseHeight", f.baseHeight},
          {"heightFalloff", f.heightFalloff}, {"startDistance", f.startDistance}, {"maxOpacity", f.maxOpacity},
          {"anisotropy", f.anisotropy}, {"sunScale", f.sunScale}, {"ambientScale", f.ambientScale},
          {"lightScale", f.lightScale}, {"volumetric", f.volumetric}, {"volumetricDistance", f.volumetricDistance},
          {"temporalFeedback", f.temporalFeedback}}},
        {"bouncedLight",
         {{"method", ToString(sr.gi.method)}, {"intensity", sr.gi.intensity}, {"spacing", sr.gi.spacing},
          {"distance", sr.gi.distance}, {"probesPerFrame", sr.gi.probesPerFrame}}},
    };
}

void RendererFromJson(const json& j, SceneRenderer& sr)
{
    // Files from before 2D do not have it: a sky, whatever scene was open before.
    sr.lighting.plainBackground = SceneLighting{}.plainBackground;
    sr.lighting.background      = SceneLighting{}.background;
    sr.gi = {}; // older files: off
    if (const auto it = j.find("bouncedLight"); it != j.end() && it->is_object()) {
        std::string method;
        Read(*it, "method", method);
        sr.gi.method = GiMethodFromString(method).value_or(GiMethod::Off);
        Read(*it, "intensity", sr.gi.intensity);
        Read(*it, "spacing", sr.gi.spacing);
        Read(*it, "distance", sr.gi.distance);
        Read(*it, "probesPerFrame", sr.gi.probesPerFrame);
        sr.gi = Sanitized(sr.gi);
    }
    if (const auto it = j.find("lighting"); it != j.end()) {
        Read(*it, "sunDirection", sr.lighting.sky.sunDirection);
        Read(*it, "sunColor", sr.lighting.sky.sunColor);
        Read(*it, "sunIntensity", sr.lighting.sky.sunIntensity);
        Read(*it, "skyIntensity", sr.lighting.sky.skyIntensity);
        Read(*it, "iblIntensity", sr.lighting.iblIntensity);
        Read(*it, "plainBackground", sr.lighting.plainBackground);
        Read(*it, "background", sr.lighting.background);
        for (int c = 0; c < 3; ++c)
            sr.lighting.background[c] = std::isfinite(sr.lighting.background[c]) ? std::clamp(sr.lighting.background[c], 0.0f, 100.0f) : 0.0f;
    }
    if (const auto it = j.find("post"); it != j.end()) {
        PostSettings& p = sr.post;
        Read(*it, "exposure", p.exposure);
        ReadEnum(*it, "tonemapper", p.tonemapper);
        Read(*it, "bloom", p.bloom);
        Read(*it, "bloomStrength", p.bloomStrength);
        Read(*it, "bloomRadius", p.bloomRadius);
        Read(*it, "autoExposure", p.autoExposure);
        Read(*it, "exposureKey", p.exposureKey);
        Read(*it, "adaptationSpeed", p.adaptationSpeed);
        Read(*it, "minLogLuminance", p.minLogLuminance);
        Read(*it, "maxLogLuminance", p.maxLogLuminance);
    }
    if (const auto it = j.find("shadows"); it != j.end()) {
        ShadowSettings& s = sr.shadows;
        Read(*it, "enabled", s.enabled);
        Read(*it, "cascadeCount", s.cascadeCount);
        Read(*it, "resolution", s.resolution);
        Read(*it, "maxDistance", s.maxDistance);
        Read(*it, "splitLambda", s.splitLambda);
        Read(*it, "depthBias", s.depthBias);
        Read(*it, "slopeBias", s.slopeBias);
        Read(*it, "normalBias", s.normalBias);
        Read(*it, "filterRadius", s.filterRadius);
        Read(*it, "cascadeBlend", s.cascadeBlend);
        Read(*it, "sunAngle", s.sunAngle);
        Read(*it, "maxSoftness", s.maxSoftness);
        Read(*it, "cacheFar", s.cacheFar);
    }
    if (const auto it = j.find("ao"); it != j.end()) {
        AoSettings& ao = sr.ao;
        Read(*it, "enabled", ao.enabled);
        Read(*it, "radius", ao.radius);
        Read(*it, "falloff", ao.falloff);
        Read(*it, "power", ao.power);
        Read(*it, "sliceCount", ao.sliceCount);
        Read(*it, "stepsPerSide", ao.stepsPerSide);
        Read(*it, "sharpness", ao.sharpness);
        Read(*it, "temporal", ao.temporal);
    }
    if (const auto it = j.find("lights"); it != j.end()) {
        Read(*it, "enabled", sr.lights.enabled);
        Read(*it, "clusterFar", sr.lights.clusterFar);
    }
    if (const auto it = j.find("localShadows"); it != j.end()) {
        LocalShadowSettings& ls = sr.localShadows;
        Read(*it, "enabled", ls.enabled);
        Read(*it, "atlasSize", ls.atlasSize);
        Read(*it, "maxLights", ls.maxLights);
        Read(*it, "maxTileSize", ls.maxTileSize);
        Read(*it, "minTileSize", ls.minTileSize);
        Read(*it, "depthBias", ls.depthBias);
        Read(*it, "slopeBias", ls.slopeBias);
        Read(*it, "normalBias", ls.normalBias);
        Read(*it, "filterRadius", ls.filterRadius);
        Read(*it, "maxSoftness", ls.maxSoftness);
    }
    if (const auto it = j.find("culling"); it != j.end()) {
        Read(*it, "gpuDriven", sr.culling.gpuDriven);
        Read(*it, "occlusion", sr.culling.occlusion);
        Read(*it, "lod", sr.culling.lod);
        Read(*it, "lodPixelError", sr.culling.lodPixelError);
    }
    const auto finite = [](float& v, float fallback, float lo, float hi) { v = std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; };
    if (const auto it = j.find("taa"); it != j.end()) {
        Read(*it, "enabled", sr.taa.enabled);
        Read(*it, "feedback", sr.taa.feedback);
        Read(*it, "sharpness", sr.taa.sharpness);
        Read(*it, "renderScale", sr.taa.renderScale);
        finite(sr.taa.feedback, 0.9f, 0.0f, 0.98f);
        finite(sr.taa.sharpness, 0.25f, 0.0f, 2.0f);
        finite(sr.taa.renderScale, 1.0f, 0.5f, 1.0f);
    }
    if (const auto it = j.find("ssr"); it != j.end()) {
        SsrSettings& r = sr.ssr;
        Read(*it, "enabled", r.enabled);
        Read(*it, "intensity", r.intensity);
        Read(*it, "maxRoughness", r.maxRoughness);
        Read(*it, "thickness", r.thickness);
        Read(*it, "maxDistance", r.maxDistance);
        Read(*it, "maxSteps", r.maxSteps);
        Read(*it, "feedback", r.feedback);
        finite(r.intensity, 1.0f, 0.0f, 4.0f);
        finite(r.maxRoughness, 0.5f, 0.0f, 1.0f);
        finite(r.thickness, 0.3f, 0.01f, 10.0f);
        finite(r.maxDistance, 40.0f, 0.5f, 1000.0f);
        finite(r.feedback, 0.85f, 0.0f, 0.98f);
        r.maxSteps = std::clamp(r.maxSteps, 8u, 256u);
    }
    if (const auto it = j.find("decals"); it != j.end())
        Read(*it, "enabled", sr.decals.enabled);
    if (const auto it = j.find("fog"); it != j.end()) {
        FogSettings& f = sr.fog;
        Read(*it, "enabled", f.enabled);
        Read(*it, "albedo", f.albedo);
        Read(*it, "density", f.density);
        Read(*it, "baseHeight", f.baseHeight);
        Read(*it, "heightFalloff", f.heightFalloff);
        Read(*it, "startDistance", f.startDistance);
        Read(*it, "maxOpacity", f.maxOpacity);
        Read(*it, "anisotropy", f.anisotropy);
        Read(*it, "sunScale", f.sunScale);
        Read(*it, "ambientScale", f.ambientScale);
        Read(*it, "lightScale", f.lightScale);
        Read(*it, "volumetric", f.volumetric);
        Read(*it, "volumetricDistance", f.volumetricDistance);
        Read(*it, "temporalFeedback", f.temporalFeedback);
        f.albedo = glm::clamp(f.albedo, glm::vec3(0.0f), glm::vec3(1.0f));
        finite(f.density, 0.02f, 0.0f, 10.0f);
        finite(f.baseHeight, 0.0f, -1e5f, 1e5f);
        finite(f.heightFalloff, 0.15f, 0.0f, 10.0f);
        finite(f.startDistance, 0.0f, 0.0f, 1e5f);
        finite(f.maxOpacity, 1.0f, 0.0f, 1.0f);
        finite(f.anisotropy, 0.6f, -0.95f, 0.95f);
        finite(f.sunScale, 1.0f, 0.0f, 100.0f);
        finite(f.ambientScale, 1.0f, 0.0f, 100.0f);
        finite(f.lightScale, 1.0f, 0.0f, 100.0f);
        finite(f.volumetricDistance, 64.0f, 1.0f, 1000.0f);
        finite(f.temporalFeedback, 0.9f, 0.0f, 0.98f);
    }
}

json CameraToJson(const FlyCamera& c)
{
    return {{"position", ToJson(c.position)}, {"yaw", c.yaw},           {"pitch", c.pitch},
            {"fovY", c.fovY},                 {"nearPlane", c.nearPlane}, {"moveSpeed", c.moveSpeed},
            {"viewHeight", c.viewHeight}};
}

void CameraFromJson(const json& j, FlyCamera& c)
{
    Read(j, "position", c.position);
    Read(j, "yaw", c.yaw);
    Read(j, "pitch", c.pitch);
    Read(j, "fovY", c.fovY);
    Read(j, "nearPlane", c.nearPlane);
    Read(j, "moveSpeed", c.moveSpeed);
    c.viewHeight = 0.0f; // (files from before: perspective)
    Read(j, "viewHeight", c.viewHeight);
    c.viewHeight = std::isfinite(c.viewHeight) ? std::clamp(c.viewHeight, 0.0f, 100000.0f) : 0.0f;
}

} // namespace

// --- Scene files ------------------------------------------------------------------------------

void SaveSceneFile(const std::filesystem::path& file, const Scene& scene, const AssetManager& assets,
                   const SceneFileOptions& options)
{
    SaveSceneFile(file, scene, &assets, options);
}

void SaveSceneFile(const std::filesystem::path& file, const Scene& scene, const AssetManager* assets,
                   const SceneFileOptions& options)
{
    PROFILE_ZONE("Save scene");
    // Write next to the target, then replace it: a failed save never truncates the old file.
    if (std::string error; !WriteFileAtomic(file, SceneFileText(file, scene, assets, options), &error))
        throw std::runtime_error(error);
}

std::string SceneFileText(const std::filesystem::path& file, const Scene& scene, const AssetManager* assets,
                          const SceneFileOptions& options)
{
    const Registry& r = scene.GetRegistry();
    ModelRefs       models;
    models.mode        = PathMode::File;
    models.constAssets = assets;
    models.baseDir     = std::filesystem::absolute(file).parent_path();

    // Roots in creation-slot order (as the hierarchy panel shows them), then pre-order subtrees.
    std::vector<Entity> roots;
    for (std::uint32_t i = 0;; ++i) {
        const Entity e = r.EntityAtIndex(i);
        if (e == NullEntity)
            break;
        if (const auto* h = r.TryGet<Hierarchy>(e); h && h->parent == NullEntity)
            roots.push_back(e);
    }
    json entities = json::array();
    for (Entity root : roots) {
        std::vector<Entity> subtree;
        CollectSubtree(r, root, subtree);
        for (Entity e : subtree) {
            if (PrefabDetail::IsMember(r, e))
                continue; // rebuilt from the prefab + the instance's overrides
            if (IsConstructed(r, e))
                continue; // rebuilt by the owner's construction script
            if (IsStreamed(r, e))
                continue; // part of a streamed sub-level (its own file)
            json j;
            if (r.Has<PrefabInstance>(e)) {
                const Transform& t = r.Get<Transform>(e);
                j = {{"uuid", r.Get<Uuid>(e).value},
                     {"name", r.Get<Name>(e).value},
                     {"transform",
                      {{"position", ToJson(t.position)}, {"rotation", ToJson(t.rotation)}, {"scale", ToJson(t.scale)}}},
                     {"prefab", PrefabDetail::InstanceToFileJson(scene, assets, e, models.baseDir)}};
            } else {
                j = EntityToJson(r, e, models);
                j.erase("prefabLink"); // not a member (see IsMember): a link left from leaving its instance
            }
            j["parent"] = UuidOf(r, r.Get<Hierarchy>(e).parent);
            entities.push_back(std::move(j));
        }
    }

    json root{{"version", kSceneVersion}, {"entities", std::move(entities)}};
    if (options.renderer)
        root["renderer"] = RendererToJson(*options.renderer);
    if (options.camera)
        root["camera"] = CameraToJson(*options.camera);
    if (options.physics)
        root["physics"] = PhysicsSettingsToJson(*options.physics);
    return root.dump(2) + '\n';
}

std::vector<ModelHandle> LoadSceneFile(const std::filesystem::path& file, Scene& scene, AssetManager& assets,
                                       const SceneFileOptions& options)
{
    return LoadSceneFile(file, scene, &assets, options);
}

struct PreparedScene {
    std::filesystem::path file;
    std::filesystem::path baseDir; // absolute directory of the file
    json                  root;
    std::vector<json>     modelRefs; // absolute {"file"} / {"primitive"} references (scene + its prefabs)
};

std::shared_ptr<const PreparedScene> PrepareSceneFile(const std::filesystem::path& file)
{
    PROFILE_ZONE("Read scene");
    auto prepared     = std::make_shared<PreparedScene>();
    prepared->file    = file;
    prepared->baseDir = std::filesystem::absolute(file).parent_path();
    {
        const std::optional<std::string> text = Vfs::ReadText(file); // pak entry or disk
        if (!text)
            throw std::runtime_error("cannot read '" + ToUtf8(file) + "'");
        try {
            prepared->root = json::parse(*text);
        } catch (const json::exception& e) {
            throw std::runtime_error("'" + ToUtf8(file) + "': " + e.what());
        }
    }
    const json& root    = prepared->root;
    const int   version = root.is_object() && root.contains("version") ? As<int>(root["version"]).value_or(0) : 0;
    if (version < 1 || version > kSceneVersion)
        throw std::runtime_error("'" + ToUtf8(file) + "': unsupported scene version " + std::to_string(version));
    const auto entities = root.find("entities");
    if (entities == root.end() || !entities->is_array())
        throw std::runtime_error("'" + ToUtf8(file) + "': no entity list");

    // The models to load up front: those of the scene's entities, of prefab overrides and of the
    // prefabs it instantiates (their files are read here; instantiating reads them again).
    const auto addModel = [&](const json& model, const std::filesystem::path& dir) {
        if (!model.is_object())
            return;
        if (const auto primitive = model.find("primitive"); primitive != model.end()) {
            prepared->modelRefs.push_back({{"primitive", *primitive}});
        } else if (const auto f = model.find("file"); f != model.end() && f->is_string()) {
            std::filesystem::path path = FromUtf8(f->get<std::string>());
            if (path.is_relative())
                path = dir / path;
            prepared->modelRefs.push_back({{"file", ToUtf8(path.lexically_normal())}});
        }
    };
    const auto addEntity = [&](const json& entity, const std::filesystem::path& dir) {
        VisitEntityPaths(entity, [&](const json& value, const StoredPathInfo& info) {
            if (info.kind == StoredPathKind::Model)
                addModel(value, dir);
        });
    };
    std::unordered_set<std::string> prefabs;
    // Entities of the scene and of the prefabs it instantiates (nested prefabs included).
    std::vector<std::pair<json, std::filesystem::path>> pending;
    for (const json& entity : *entities)
        pending.emplace_back(entity, prepared->baseDir);
    while (!pending.empty()) {
        const auto [entity, dir] = std::move(pending.back());
        pending.pop_back();
        addEntity(entity, dir);
        const auto prefab = entity.is_object() ? entity.find("prefab") : entity.end();
        if (!entity.is_object() || prefab == entity.end() || !prefab->is_object())
            continue;
        if (const auto overrides = prefab->find("overrides"); overrides != prefab->end() && overrides->is_object())
            for (const json& patch : *overrides)
                addEntity(patch, dir);
        std::filesystem::path prefabFile = FromUtf8(prefab->value("file", std::string()));
        if (prefabFile.empty())
            continue;
        if (prefabFile.is_relative())
            prefabFile = dir / prefabFile;
        if (!prefabs.insert(ToUtf8(prefabFile.lexically_normal())).second)
            continue;
        const std::optional<std::string> text = Vfs::ReadText(prefabFile);
        if (!text)
            continue; // instantiating reports it (or keeps the instance unresolved)
        try {
            const json prefabJson = json::parse(*text);
            if (const auto list = prefabJson.find("entities"); list != prefabJson.end() && list->is_array())
                for (const json& member : *list)
                    pending.emplace_back(member, prefabFile.parent_path());
        } catch (const json::exception&) {
        }
    }
    return prepared;
}

const std::filesystem::path& PreparedSceneFile(const PreparedScene& scene) { return scene.file; }

void AcquireSceneModels(const PreparedScene& prepared, AssetManager& assets, SceneModels& models)
{
    ModelRefs refs;
    refs.mode     = PathMode::Absolute;
    refs.assets   = &assets;
    refs.acquired = &models;
    for (const json& ref : prepared.modelRefs) {
        try {
            (void)refs.Read(ref);
        } catch (const std::exception&) { // a broken recipe: instantiating reports it
        }
    }
}

std::vector<Entity> InstantiatePreparedScene(const PreparedScene& prepared, Scene& scene, AssetManager* assets,
                                             SceneModels& sceneModels, const SceneFileOptions& options)
{
    PROFILE_ZONE("Build scene");
    const json& root = prepared.root;
    ModelRefs   models;
    models.mode        = PathMode::File;
    models.assets      = assets;
    models.constAssets = assets;
    models.baseDir     = prepared.baseDir;
    models.acquired    = &sceneModels;
    std::vector<Entity>                           created, roots;
    std::unordered_map<std::uint64_t, Entity>     byFileUuid;
    std::vector<std::pair<Entity, std::uint64_t>> waiting; // the parent comes later in the file (or never)
    try {
        for (const json& j : root.at("entities")) {
            std::uint64_t uuid = 0, parentUuid = 0;
            Read(j, "uuid", uuid);
            Read(j, "parent", parentUuid);
            const auto          parentIt   = parentUuid != 0 ? byFileUuid.find(parentUuid) : byFileUuid.end();
            const Entity        parent     = parentIt != byFileUuid.end() ? parentIt->second : NullEntity;
            std::string         name = "Entity";
            Read(j, "name", name);
            const Entity        e = scene.CreateEntity(name, parent, uuid);
            created.push_back(e);
            if (parent == NullEntity && parentUuid != 0)
                waiting.emplace_back(e, parentUuid);
            else if (parent == NullEntity)
                roots.push_back(e);
            if (uuid != 0)
                byFileUuid[uuid] = e;
            if (const auto prefab = j.find("prefab"); prefab != j.end() && prefab->is_object()) {
                json own = json::object(); // the root's own name and transform; the rest comes from the prefab
                for (const char* key : {"name", "transform"})
                    if (const auto it = j.find(key); it != j.end())
                        own[key] = *it;
                SceneJson::ApplyComponents(scene, e, own, models);
                for (const auto& [recorded, member] :
                     PrefabDetail::InstanceFromFileJson(scene, assets, e, *prefab, models.baseDir, models))
                    byFileUuid[recorded] = member;
            } else {
                SceneJson::ApplyComponents(scene, e, j, models);
            }
        }
        for (const auto& [e, parentUuid] : waiting) {
            const auto it = byFileUuid.find(parentUuid);
            if (it != byFileUuid.end() && scene.SetParent(e, it->second))
                continue;
            ENGINE_WARN("'{}': the parent {} of '{}' is missing; the entity is at the top level now", ToUtf8(prepared.file), parentUuid,
                        scene.GetRegistry().Get<Name>(e).value);
            roots.push_back(e);
        }
        if (options.renderer)
            if (const auto it = root.find("renderer"); it != root.end())
                RendererFromJson(*it, *options.renderer);
        if (options.camera)
            if (const auto it = root.find("camera"); it != root.end())
                CameraFromJson(*it, *options.camera);
        if (options.physics)
            if (const auto it = root.find("physics"); it != root.end())
                PhysicsSettingsFromJson(*it, *options.physics);
        // UUIDs already used in the scene were replaced: references inside this file follow them.
        Registry& registry = scene.GetRegistry();
        for (const Entity e : created) {
            const auto follow = [&](std::uint64_t& uuid) {
                if (const auto it = byFileUuid.find(uuid); uuid != 0 && it != byFileUuid.end())
                    uuid = UuidOf(registry, it->second);
            };
            if (auto* joint = registry.TryGet<Joint>(e)) {
                follow(joint->connectedBody);
                follow(joint->ownerBody);
            }
            if (auto* ai = registry.TryGet<AiController>(e))
                follow(ai->patrolRoute);
            if (auto* script = registry.TryGet<ScriptComponent>(e))
                for (auto& [name, v] : script->variables)
                    follow(v.entityUuid);
        }
        BindModelNodeRefsToInstances(scene);
    } catch (const std::exception& e) {
        for (auto it = created.rbegin(); it != created.rend(); ++it)
            scene.DestroyEntity(*it);
        throw std::runtime_error("'" + ToUtf8(prepared.file) + "': " + e.what());
    }
    return roots;
}

std::vector<ModelHandle> LoadSceneFile(const std::filesystem::path& file, Scene& scene, AssetManager* assets,
                                       const SceneFileOptions& options)
{
    const auto  prepared = PrepareSceneFile(file);
    SceneModels models;
    try {
        (void)InstantiatePreparedScene(*prepared, scene, assets, models, options);
    } catch (...) {
        if (assets)
            for (const auto& [key, handle] : models)
                assets->Release(handle);
        throw;
    }
    std::vector<ModelHandle> handles;
    for (const auto& [key, handle] : models)
        handles.push_back(handle);
    return handles;
}

// --- Snapshots --------------------------------------------------------------------------------

std::string SnapshotEntities(const Scene& scene, std::span<const Entity> roots)
{
    const Registry& r = scene.GetRegistry();
    ModelRefs       models;
    json            out = json::array();
    for (Entity root : roots) {
        std::vector<Entity> subtree;
        CollectSubtree(r, root, subtree);
        json entities = json::array();
        for (Entity e : subtree) {
            json j      = EntityToJson(r, e, models);
            j["parent"] = UuidOf(r, r.Get<Hierarchy>(e).parent);
            entities.push_back(std::move(j));
        }
        out.push_back({{"parent", UuidOf(r, r.Get<Hierarchy>(root).parent)},
                       {"index", scene.SiblingIndex(root)},
                       {"entities", std::move(entities)}});
    }
    return out.dump();
}

namespace {
void RestoreRecords(Scene& scene, const json& in, RestoreMode mode, std::vector<Entity>& roots)
{
    ModelRefs models;
    for (const json& record : in) {
        const Entity parent = scene.FindByUuid(record.at("parent").get<std::uint64_t>());
        std::unordered_map<std::uint64_t, Entity> byOldUuid;
        bool first = true;
        for (const json& j : record.at("entities")) {
            const std::uint64_t oldUuid = j.at("uuid").get<std::uint64_t>();
            const std::uint64_t uuid    = mode == RestoreMode::Original ? oldUuid : 0;
            Entity              e;
            if (first) {
                e = scene.CreateEntity(j.value("name", std::string()), NullEntity, uuid);
                roots.push_back(e);
                if (parent != NullEntity)
                    scene.SetParent(e, parent,
                                    mode == RestoreMode::Original ? record.at("index").get<std::size_t>() : Scene::kAppend);
                first = false;
            } else {
                e = scene.CreateEntity(j.value("name", std::string()), byOldUuid.at(j.at("parent").get<std::uint64_t>()),
                                       uuid);
            }
            byOldUuid[oldUuid] = e;
            SceneJson::ApplyComponents(scene, e, j, models);
        }
        if (mode == RestoreMode::Duplicate) { // members follow their duplicated root, else become plain
            Registry& r = scene.GetRegistry();
            for (const auto& [oldUuid, e] : byOldUuid) { // references inside the copy point into the copy
                if (auto* script = r.TryGet<ScriptComponent>(e))
                    for (auto& [name, v] : script->variables)
                        if (const auto it = byOldUuid.find(v.entityUuid); v.entityUuid != 0 && it != byOldUuid.end())
                            v.entityUuid = UuidOf(r, it->second);
                if (auto* joint = r.TryGet<Joint>(e))
                    for (std::uint64_t* ref : {&joint->connectedBody, &joint->ownerBody})
                        if (const auto it = byOldUuid.find(*ref); *ref != 0 && it != byOldUuid.end())
                            *ref = UuidOf(r, it->second);
                if (auto* ai = r.TryGet<AiController>(e))
                    if (const auto it = byOldUuid.find(ai->patrolRoute); ai->patrolRoute != 0 && it != byOldUuid.end())
                        ai->patrolRoute = UuidOf(r, it->second);
            }
            for (const auto& [oldUuid, e] : byOldUuid) {
                const auto* link = r.TryGet<PrefabLink>(e);
                if (!link)
                    continue;
                const auto root = byOldUuid.find(link->instance);
                if (root != byOldUuid.end() && r.Has<PrefabInstance>(root->second))
                    r.Get<PrefabLink>(e).instance = UuidOf(r, root->second);
                else
                    r.Remove<PrefabLink>(e);
            }
        }
    }
    BindModelNodeRefsToInstances(scene);
}
} // namespace

std::vector<Entity> RestoreEntities(Scene& scene, const std::string& snapshot, RestoreMode mode)
{
    const json          in = json::parse(snapshot);
    std::vector<Entity> roots;
    try {
        RestoreRecords(scene, in, mode, roots);
    } catch (...) {
        for (auto it = roots.rbegin(); it != roots.rend(); ++it)
            scene.DestroyEntity(*it); // with everything below
        throw;
    }
    return roots;
}

std::string SnapshotEntityState(const Scene& scene, Entity entity)
{
    ModelRefs models;
    return EntityToJson(scene.GetRegistry(), entity, models).dump();
}

std::string SnapshotEntityStateWithoutTiles(Scene& scene, Entity entity)
{
    TileMap* map = scene.GetRegistry().TryGet<TileMap>(entity);
    TileGrid tiles;
    if (map)
        std::swap(tiles, map->tiles);
    std::string state;
    try {
        state = SnapshotEntityState(scene, entity);
    } catch (...) {
        if (map)
            std::swap(tiles, map->tiles);
        throw;
    }
    if (map)
        std::swap(tiles, map->tiles);
    return state;
}

std::string AddTilesToState(const std::string& state, const TileGrid& tiles)
{
    json j = json::parse(state);
    if (const auto map = j.find("tileMap"); map != j.end())
        (*map)["chunks"] = TilesToJson(tiles);
    return j.dump();
}

void ApplyEntityState(Scene& scene, Entity entity, const std::string& state)
{
    ModelRefs models;
    SceneJson::ApplyComponents(scene, entity, json::parse(state), models);
    BindModelNodeRefsToInstances(scene);
}

namespace {
// Writes the differences between before and after into target (same structure).
void MergeDiff(const json& before, const json& after, json& target)
{
    if (after.is_object() && before.is_object() && target.is_object()) {
        for (auto it = after.begin(); it != after.end(); ++it) {
            const auto old = before.find(it.key());
            if (old == before.end())
                target[it.key()] = *it; // added
            else if (const auto t = target.find(it.key()); t != target.end())
                MergeDiff(*old, *it, *t);
            // else: a component the target does not have: skipped
        }
        for (auto it = before.begin(); it != before.end(); ++it)
            if (!after.contains(it.key()))
                target.erase(it.key()); // removed
    } else if (after.is_array() && before.is_array() && target.is_array() && after.size() == before.size() &&
               after.size() == target.size()) {
        for (std::size_t i = 0; i < after.size(); ++i)
            MergeDiff(before[i], after[i], target[i]);
    } else if (after != before) {
        target = after;
    }
}
} // namespace

bool ApplyEntityStateDiff(Scene& scene, Entity target, const std::string& before, const std::string& after)
{
    json from = json::parse(before);
    json to   = json::parse(after);
    for (const char* key : {"uuid", "name"}) { // identity is never shared
        from.erase(key);
        to.erase(key);
    }
    ModelRefs  models;
    json       state    = EntityToJson(scene.GetRegistry(), target, models);
    const json original = state;
    MergeDiff(from, to, state);
    if (state == original)
        return false;
    SceneJson::ApplyComponents(scene, target, state, models);
    BindModelNodeRefsToInstances(scene);
    return true;
}
std::string RendererSettingsText(const SceneRenderer& renderer) { return RendererToJson(renderer).dump(); }

void ApplyRendererSettingsText(SceneRenderer& renderer, const std::string& text)
{
    const json j = json::parse(text, nullptr, false);
    if (j.is_object())
        RendererFromJson(j, renderer);
}

std::string PhysicsSettingsText(const PhysicsSettings& settings) { return PhysicsSettingsToJson(settings).dump(); }

void ApplyPhysicsSettingsText(PhysicsSettings& settings, const std::string& text)
{
    const json j = json::parse(text, nullptr, false);
    if (j.is_object())
        PhysicsSettingsFromJson(j, settings);
}


// --- One entity for tools ----------------------------------------------------------------------

namespace {

std::string TypeNameOf(const json& j)
{
    return j.is_array() ? std::format("a list of {}", j.size()) : j.is_number() ? "a number" : j.is_boolean() ? "true or false"
           : j.is_string() ? "a text" : "an object";
}

std::string FieldNames(const json& object)
{
    std::string names;
    for (auto it = object.begin(); it != object.end(); ++it)
        names += (names.empty() ? "" : ", ") + it.key();
    return names;
}

// Did reading keep what the patch asked for? Unknown fields and values of the wrong kind are skipped
// by the readers (old files must load), but a tool has to hear of them. Throws std::runtime_error;
// numbers brought into their range are only noted.
void CheckPatch(const json& patch, const json& result, const std::string& path, const std::filesystem::path& baseDir,
                std::vector<std::string>& notes)
{
    const auto fail = [&](const std::string& message) { throw std::runtime_error("'" + path + "' " + message); };
    if (patch.is_object()) {
        if (!result.is_object())
            fail("must be " + TypeNameOf(result));
        for (auto it = patch.begin(); it != patch.end(); ++it) {
            const std::string name  = path.empty() ? it.key() : path + "." + it.key();
            const auto        found = result.find(it.key());
            if (it->is_null()) {
                if (found != result.end())
                    throw std::runtime_error("'" + name + "' cannot be removed");
            } else if (found != result.end()) {
                CheckPatch(*it, *found, name, baseDir, notes);
            } else if (path.empty() || !(it->is_string() ? it->get_ref<const std::string&>().empty() : it->is_structured() && it->empty())) {
                // (an empty text or list of a field that is only written when set is fine)
                throw std::runtime_error("unknown " + std::string(path.empty() ? "component" : "field") + " '" + name + "'" +
                                         (path.empty() ? std::string(" (component_list names them all)")
                                                       : " (there are: " + FieldNames(result) + ")"));
            }
        }
        return;
    }
    if (patch.is_array()) {
        if (!result.is_array())
            fail("must be " + TypeNameOf(result));
        if (patch.size() != result.size())
            fail(std::format("must be {}, not {}", TypeNameOf(result), patch.size()));
        for (std::size_t i = 0; i < patch.size(); ++i)
            CheckPatch(patch[i], result[i], std::format("{}[{}]", path, i), baseDir, notes);
        return;
    }
    if (patch.is_number() && result.is_number()) {
        const double wanted = patch.get<double>(), got = result.get<double>();
        const bool   whole  = patch.is_number_integer() && result.is_number_integer(); // UUIDs do not fit into a double
        if (whole ? patch != result : std::abs(wanted - got) > 1e-4 * std::max(1.0, std::abs(wanted)))
            notes.push_back(std::format("'{}' is {} (given: {})", path, result.dump(), patch.dump()));
        return;
    }
    if (patch == result)
        return;
    if (patch.is_string() && result.is_string()) { // the same file, written differently?
        const auto absolute = [&](const json& value) {
            const std::filesystem::path file = FromUtf8(value.get<std::string>());
            return SceneJson::NormalizedFile(file.is_relative() ? baseDir / file : file);
        };
        if (absolute(patch) == absolute(result))
            return;
        fail("cannot be '" + patch.get<std::string>() + "' (it stays '" + result.get<std::string>() + "')");
    }
    fail("must be " + TypeNameOf(result));
}

} // namespace

std::string EntityFileText(const Scene& scene, const AssetManager* assets, Entity entity, const std::filesystem::path& baseDir)
{
    ModelRefs refs;
    refs.mode        = PathMode::File;
    refs.constAssets = assets;
    refs.baseDir     = baseDir;
    return EntityToJson(scene.GetRegistry(), entity, refs).dump();
}

std::vector<std::string> PatchEntityFile(Scene& scene, AssetManager* assets, Entity entity, const std::string& patchText,
                                         const std::filesystem::path& baseDir, std::vector<ModelHandle>& models)
{
    std::vector<std::string> notes;
    json                     patch;
    try {
        patch = json::parse(patchText);
    } catch (const json::exception& e) {
        throw std::runtime_error(std::string("not valid JSON: ") + e.what());
    }
    if (!patch.is_object())
        throw std::runtime_error("the components must be a JSON object");
    if (patch.contains("uuid"))
        throw std::runtime_error("the uuid cannot be changed");
    VisitEntityPaths(std::as_const(patch), [&](const json& value, const StoredPathInfo& info) {
        const bool  model = info.kind == StoredPathKind::Model;
        const json* path  = &value;
        if (model)
            path = value.is_object() && value.contains("file") ? &value.at("file") : nullptr;
        if (!path || !path->is_string() || path->get_ref<const std::string&>().empty())
            return;
        std::filesystem::path file = FromUtf8(path->get<std::string>());
        if (file.is_relative())
            file = baseDir / file;
        if (std::error_code ec; std::filesystem::is_regular_file(file, ec))
            return;
        if (model)
            throw std::runtime_error("there is no model file '" + path->get<std::string>() + "'");
        notes.push_back("there is no file '" + path->get<std::string>() + "' yet");
    });

    Registry&         registry = scene.GetRegistry();
    const std::string before   = SnapshotEntityState(scene, entity);
    ModelRefs         refs;
    refs.mode        = PathMode::File;
    refs.assets      = assets;
    refs.constAssets = assets;
    refs.baseDir     = baseDir;
    json state       = EntityToJson(registry, entity, refs);
    // Untouched models keep their handle: one made by code has no reference that could be read again.
    const auto keep = [&]<class T>(const char* key, const T*) {
        std::optional<T> value;
        if (const T* current = registry.TryGet<T>(entity); current && !patch.contains(key)) {
            value = *current;
            state.erase(key);
        }
        return value;
    };
    const std::optional<MeshRenderer>  mesh     = keep("mesh", static_cast<const MeshRenderer*>(nullptr));
    const std::optional<ModelInstance> instance = keep("modelInstance", static_cast<const ModelInstance*>(nullptr));
    state.merge_patch(patch);
    try {
        SceneJson::ApplyComponents(scene, entity, state, refs);
        if (mesh)
            registry.EmplaceOrReplace<MeshRenderer>(entity, *mesh);
        if (instance)
            registry.EmplaceOrReplace<ModelInstance>(entity, *instance);
        CheckPatch(patch, EntityToJson(registry, entity, refs), {}, baseDir, notes);
    } catch (const std::exception& e) {
        ApplyEntityState(scene, entity, before);
        if (assets)
            for (const auto& [key, handle] : refs.ownAcquired)
                assets->Release(handle);
        throw std::runtime_error(e.what());
    }
    for (const auto& [key, handle] : refs.ownAcquired)
        if (assets)
            models.push_back(handle);
    BindModelNodeRefsToInstances(scene);
    scene.MarkChanged(entity);
    return notes;
}

std::string ComponentReferenceText()
{
    json all = {{"mesh", {{"model", {{"primitive", json::object()}}}}}, {"tags", json::array()}, {"morphWeights", json::array()}};
    for (const char* key : {"light", "animator", "uiCanvas", "uiWidget", "rigidBody", "collider", "character", "player", "joint", "ragdoll",
                            "cameraComponent", "script", "audioSource", "audioListener", "decal", "fogVolume", "materialOverrides",
                            "terrain", "particleSystem", "animationController", "reverbZone", "navMeshBounds", "navArea", "navLink",
                            "navObstacle", "navAgent", "aiController", "aiTarget", "health", "sprite", "spriteAnimator", "tileMap", "levelStreamingVolume", "streamingSource"})
        all[key] = json::object();
    Scene        scene;
    const Entity e = scene.CreateEntity("Entity");
    ModelRefs    refs;
    refs.mode = PathMode::File;
    SceneJson::ApplyComponents(scene, e, all, refs);
    json components = EntityToJson(scene.GetRegistry(), e, refs);
    components.erase("uuid");
    components["collider"]["material"]      = ""; // written only when set
    components["collider"]["meshMaterials"] = json::object();
    components["script"]["variables"]       = json::object();

    const auto names = [](const auto& list) {
        json out = json::array();
        for (const char* name : list)
            out.push_back(name);
        return out;
    };
    const auto count = []<class E>(E, std::size_t n) {
        json out = json::array();
        for (std::size_t i = 0; i < n; ++i)
            out.push_back(ToString(static_cast<E>(i)));
        return out;
    };
    json widgets = json::array();
    for (const UiWidgetType type : {UiWidgetType::Text, UiWidgetType::Image, UiWidgetType::Panel, UiWidgetType::Button,
                                    UiWidgetType::Checkbox, UiWidgetType::Slider, UiWidgetType::ProgressBar})
        widgets.push_back(UiWidgetTypeName(type));
    json choices{{"light.type", {"point", "spot"}},
                 {"rigidBody.type", names(kBodyTypes)},
                 {"collider.shape", names(kColliderShapes)},
                 {"character.rotation", names(kCharacterRotations)},
                 {"joint.type", names(kJointTypes)},
                 {"joint.motor.mode", names(kJointMotorModes)},
                 {"joint.axes", names(kJointAxisModes)},
                 {"navObstacle.shape", names(kNavObstacleShapes)},
                 {"navAgent.avoidance", names(kNavAvoidance)},
                 {"tileMap.drawing", names(kTileDrawings)},
                 {"uiWidget.type", std::move(widgets)},
                 {"audioSource.bus", count(AudioBus{}, kAudioBusCount)},
                 {"audioSource.attenuation", count(Attenuation{}, 3)},
                 {"mesh.model.primitive.shape", count(PrimitiveShape{}, 4)}};
    return json{{"components", std::move(components)}, {"choices", std::move(choices)}}.dump();
}

} // namespace Engine
