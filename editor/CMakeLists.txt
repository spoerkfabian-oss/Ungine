# ImGui editor on top of the engine. The engine itself stays free of ImGui.
set(editor_fonts "${CMAKE_SOURCE_DIR}/resources/fonts")
set(editor_font_source "${CMAKE_CURRENT_BINARY_DIR}/EditorFonts.cpp")
add_custom_command(OUTPUT "${editor_font_source}"
    COMMAND ${CMAKE_COMMAND} "-DOUT=${editor_font_source}" "-DNAMESPACE=Engine::EditorFonts"
            "-DFILES=RobotoRegular=${editor_fonts}/Roboto-Regular.ttf|RobotoBold=${editor_fonts}/Roboto-Bold.ttf|Icons=${editor_fonts}/MaterialIcons-Subset.ttf"
            -P "${CMAKE_SOURCE_DIR}/cmake/EmbedFiles.cmake"
    DEPENDS "${editor_fonts}/Roboto-Regular.ttf" "${editor_fonts}/Roboto-Bold.ttf" "${editor_fonts}/MaterialIcons-Subset.ttf"
            "${CMAKE_SOURCE_DIR}/cmake/EmbedFiles.cmake"
    COMMENT "Embedding the editor fonts" VERBATIM)
add_library(Editor STATIC
    "${editor_font_source}"
    src/Appearance.cpp
    src/Backup.cpp
    src/BookWindow.cpp
    src/Changes.cpp
    src/ContentBrowser.cpp
    src/Editor.cpp
    src/EditorCommands.cpp
    src/FileDialog.cpp
    src/History.cpp
    src/Keys.cpp
    src/Levels.cpp
    src/ImGuiLayer.cpp
    src/Panels.cpp
    src/LoadWindow.cpp
    src/ParticleEditor.cpp
    src/RemoteControl.cpp
    src/MaterialEditor.cpp
    src/AnimGraphEditor.cpp
    src/BehaviorEditor.cpp
    src/BouncedLight.cpp
    src/Navigation.cpp
    src/TerrainTools.cpp
    src/SpriteTools.cpp
    src/TileTools.cpp
    src/TerrainGeneratorPanel.cpp
    src/UiPointer.cpp
    src/UiTheme.cpp
    src/UpdateWindow.cpp
    src/ViewportNavigation.cpp
    src/RotateGizmo.cpp
    src/WindowBar.cpp
    src/ProjectLauncher.cpp
    src/ScriptGraphEditor.cpp)
target_include_directories(Editor PUBLIC include PRIVATE src)
target_link_libraries(Editor PUBLIC Engine PRIVATE Automation imgui imguizmo nlohmann_json::nlohmann_json)
engine_set_warnings(Editor)
set_target_properties(Editor PROPERTIES FOLDER "Editor")
