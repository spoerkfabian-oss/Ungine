#pragma once
#include "Automation/Commands.h"
#include "Automation/Remote.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Engine {

class Editor;

// The editor as the host of the commands that other programs send (UngineCli, AI assistants over its
// MCP server). Off until the user switches it on. Every edit is an ordinary undo step.
class RemoteControl final : public Automation::Host {
public:
    RemoteControl(Editor& editor, const std::filesystem::path& directory);
    ~RemoteControl() override;
    RemoteControl(const RemoteControl&)            = delete;
    RemoteControl& operator=(const RemoteControl&) = delete;

    // Once per frame after the panels, or while the window is minimized: runs the waiting commands.
    void               Poll(bool minimized);
    [[nodiscard]] bool Enabled() const { return m_Server.Enabled(); }
    void               ShowWindow() { m_ShowWindow = true; }
    void               DrawWindow();

    Automation::Json          Status() override;
    Project&                  GetProject() override;
    Scene&                    GetScene() override;
    std::filesystem::path     ScenePath() override;
    AssetManager*             Assets() override;
    std::vector<ModelHandle>& Models() override;
    void                      SelectScene(const std::string& scene) override;
    void                      RequireEditable(Entity entity) override;

    void              Created(const std::string& label, std::span<const Entity> roots) override;
    void              Changed(const std::string& label, std::uint64_t uuid, const std::string& stateBefore) override;
    void              Destroy(std::span<const Entity> roots) override;
    void              Reparent(Entity child, Entity parent) override;
    void              CreatePrefab(Entity root, const std::filesystem::path& file) override;
    void              EditPrefab(Automation::PrefabAction action, Entity entity, const std::string& key, std::size_t level) override;
    Automation::Reply PlaceModel(const std::filesystem::path& file, Entity parent, std::function<Automation::Json(Entity)> placed) override;

    void             OpenScene(const std::filesystem::path& file, bool discard) override;
    void             NewScene(const std::filesystem::path& file, bool discard) override;
    void             SaveScene(const std::filesystem::path& file) override;
    Automation::Json SceneSettings(const Automation::Json& patch) override;
    void             ProjectChanged(const std::string& settings) override;

    void              LoadScriptTypes() override;
    void              BeforeAssetWrite(const std::filesystem::path& file) override;
    void              AssetWritten(const std::filesystem::path& file) override;
    Automation::Reply Package(const Automation::PackageRequest& request) override;
    Automation::Reply EditorCommand(const std::string& name, const Automation::Json& arguments) override;

private:
    void               RequireStopped() const;             // a Failure while playing
    void               RequireVisible(const char* what) const; // a Failure while minimized
    void               LeaveScene(bool discard);           // before another one is opened
    [[nodiscard]] bool OpenInWindow(const std::filesystem::path& file) const;

    Automation::Reply Play(double seconds, bool here);
    Automation::Reply Pause(int steps);
    Automation::Reply Screenshot(const Automation::Json& arguments);
    Automation::Json  Camera(const Automation::Json& arguments);
    Automation::Json  UndoSteps(bool redo, int steps);
    Automation::Reply Import(const Automation::Json& arguments);

    Editor&               m_Editor;
    std::filesystem::path m_SwitchFile; // the user's choice, for every editor
    Automation::Server    m_Server;
    bool                  m_ShowWindow = false;
    bool                  m_Minimized  = false;
    bool                  m_Reopen     = false; // the asset being written was open in its window
    std::string           m_Problem;            // why it could not be switched on
    std::string           m_LastCommand;
};

} // namespace Engine
