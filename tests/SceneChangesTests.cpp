// What the editor's "Changes" window says about two texts of a scene.
#include "Test.h"

#include "Engine/Scene/SceneChanges.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <string>

using namespace Engine;
using Kind = SceneChange::Kind;

namespace {
const char* kBefore = R"({"version":1,"camera":{"yaw":0},"renderer":{"fog":{"enabled":false}},"entities":[
 {"uuid":1,"parent":0,"name":"House","transform":{"position":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1]}},
 {"uuid":2,"parent":1,"name":"Ball","transform":{"position":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1]},"rigidBody":{"mass":1.0,"allowSleeping":true}},
 {"uuid":3,"parent":0,"name":"Lamp"}]})";
}

TEST_CASE(SceneChanges_AddedRemovedChanged)
{
    CHECK(CompareScenes(kBefore, kBefore).empty());
    const auto changes = CompareScenes(kBefore, R"({"version":1,"camera":{"yaw":2},"renderer":{"fog":{"enabled":true}},"entities":[
 {"uuid":4,"parent":0,"name":"Tree"},
 {"uuid":2,"parent":0,"name":"Ball","transform":{"position":[1,0.5,0],"rotation":[0,1,0,0],"scale":[1,1,1]},"rigidBody":{"mass":5.0,"allowSleeping":false},"light":{"range":2}},
 {"uuid":1,"parent":0,"name":"House","transform":{"position":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1]}}]})");
    CHECK(changes.size() == 4);
    if (changes.size() != 4)
        return;
    CHECK(changes[0].uuid == 0 && changes[0].details == std::vector<std::string>{"fog, enabled: off -> on"}); // no camera
    CHECK(changes[1].kind == Kind::Added && changes[1].uuid == 4 && changes[1].name == "Tree");
    CHECK(changes[2].kind == Kind::Changed && changes[2].name == "Ball");
    const auto has = [&](const char* text) { return std::ranges::find(changes[2].details, text) != changes[2].details.end(); };
    CHECK(has("below: House -> (none)"));
    CHECK(has("position: 0, 0, 0 -> 1, 0.5, 0"));
    CHECK(has("turned"));
    CHECK(has("rigid body, mass: 1 -> 5"));
    CHECK(has("rigid body, allow sleeping: on -> off"));
    CHECK(has("light (new)"));
    CHECK(changes[2].details.size() == 6);
    CHECK(changes[3].kind == Kind::Removed && changes[3].uuid == 3 && changes[3].name == "Lamp");
}

TEST_CASE(SceneChanges_LongAndBroken)
{
    std::string before = R"({"entities":[{"uuid":1,"name":"A","values":{)", after = before;
    for (int i = 0; i < 20; ++i) {
        before += std::format("{}\"v{}\":0", i ? "," : "", i);
        after += std::format("{}\"v{}\":1", i ? "," : "", i);
    }
    // 47 bytes, then characters of two bytes: not cut in the middle of one.
    const std::string longText = std::string(47, 'x') + "\xC3\xA4\xC3\xA4\xC3\xA4";
    const auto        many     = CompareScenes(before + "}}]}", after + "}}]}");
    CHECK(many.size() == 1 && many[0].details.size() == kMaxChangeDetails && many[0].more == 20 - kMaxChangeDetails);
    const auto text = CompareScenes(R"({"entities":[{"uuid":1,"name":"A","note":""}]})",
                                    R"({"entities":[{"uuid":1,"name":"A","note":")" + longText + "\"}]}");
    CHECK(text.size() == 1 && text[0].details[0] == "note: (empty) -> " + std::string(47, 'x') + "...");
    for (const char* broken : {"", "[]", "{}", R"({"entities":[1]})", R"({"entities":[{"uuid":"x"}]})"}) {
        bool thrown = false;
        try {
            (void)CompareScenes(kBefore, broken);
        } catch (const std::runtime_error&) {
            thrown = true;
        }
        CHECK(thrown);
    }
}
