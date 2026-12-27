#pragma once
// The commands' functions (the table is in Commands.cpp). Arguments are checked against the table.
#include "Automation/Commands.h"

namespace Engine::Automation {

Reply ProjectInfo(Host& host, const Json& args);
Reply ProjectSet(Host& host, const Json& args);

Reply SceneInfo(Host& host, const Json& args);
Reply SceneOpen(Host& host, const Json& args);
Reply SceneNew(Host& host, const Json& args);
Reply SceneSave(Host& host, const Json& args);
Reply SceneSet(Host& host, const Json& args);
Reply ComponentList(Host& host, const Json& args);
Reply EntityList(Host& host, const Json& args);
Reply EntityGet(Host& host, const Json& args);
Reply EntityCreate(Host& host, const Json& args);
Reply EntitySet(Host& host, const Json& args);
Reply EntityDelete(Host& host, const Json& args);
Reply TileMapEdit(Host& host, const Json& args);
Reply EntityDuplicate(Host& host, const Json& args);
Reply EntityParent(Host& host, const Json& args);
Reply PrefabCreate(Host& host, const Json& args);
Reply PrefabPlace(Host& host, const Json& args);
Reply PrefabEdit(Host& host, const Json& args);

Reply AssetList(Host& host, const Json& args);
Reply AssetRead(Host& host, const Json& args);
Reply AssetCheck(Host& host, const Json& args);
Reply AssetWrite(Host& host, const Json& args);
Reply AssetExample(Host& host, const Json& args);
// Checks and writes the text of an asset; a Failure when it has errors (force: only when it cannot be read).
Json  WriteAsset(Host& host, const std::filesystem::path& file, const std::string& text, bool force);
Reply BlueprintEdit(Host& host, const Json& args);
Reply NodeList(Host& host, const Json& args);
Reply PackageGame(Host& host, const Json& args);
Reply TestGame(Host& host, const Json& args);

} // namespace Engine::Automation
