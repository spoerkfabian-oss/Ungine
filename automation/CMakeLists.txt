# Commands for programs outside the editor: the command line tool, its MCP server and the editor's
# remote control. No window, no ImGui.
add_library(Automation STATIC
    src/AssetCommands.cpp
    src/BlueprintCommands.cpp
    src/Book.cpp
    src/CommandImpl.h
    src/Commands.cpp
    src/FileHost.cpp
    src/GameCommands.cpp
    src/Mcp.cpp
    src/Remote.cpp
    src/Router.cpp
    src/SceneCommands.cpp)
target_include_directories(Automation PUBLIC include PRIVATE src "${CMAKE_SOURCE_DIR}/engine/src")
target_compile_definitions(Automation PRIVATE UNGINE_VERSION="${ENGINE_PACKAGE_VERSION}" UNGINE_BOOK_DIR="${CMAKE_SOURCE_DIR}/resources/book")
target_link_libraries(Automation PUBLIC Engine nlohmann_json::nlohmann_json PRIVATE $<$<PLATFORM_ID:Windows>:ws2_32>)
engine_set_warnings(Automation)
set_target_properties(Automation PROPERTIES FOLDER "Engine")
