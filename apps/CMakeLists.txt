# UngineEditor and the developer sandbox (editor + project browser) and UnginePlayer (runs a project), installed with CPack.
# Both land in the same output directory: Build & Run finds the player next to the editor.
add_executable(UngineEditor editor/main.cpp)
target_link_libraries(UngineEditor PRIVATE Engine Editor)

add_executable(UnginePlayer player/main.cpp)
target_link_libraries(UnginePlayer PRIVATE Engine stb)

add_executable(Sandbox sandbox/main.cpp)
target_link_libraries(Sandbox PRIVATE Engine Editor)

# Command-line packaging (cooked Content.upak); a console tool, no window.
add_executable(UngineCook cook/main.cpp)
target_link_libraries(UngineCook PRIVATE Engine)
engine_set_warnings(UngineCook)
set_target_properties(UngineCook PROPERTIES FOLDER "Apps")

# The command line for projects and the MCP server for AI assistants (docs/cli.md); a console tool. Its
# commands are a library, so that the tests can call them.
add_library(UngineCommands STATIC cli/Commands.cpp cli/ProjectFiles.cpp cli/ProjectCommands.cpp cli/SceneCommands.cpp
            cli/BlueprintCommands.cpp cli/Mcp.cpp)
target_include_directories(UngineCommands PUBLIC cli PRIVATE "${CMAKE_SOURCE_DIR}/engine/src")
target_link_libraries(UngineCommands PUBLIC Engine nlohmann_json::nlohmann_json)
add_executable(UngineCli cli/main.cpp)
target_link_libraries(UngineCli PRIVATE UngineCommands)
foreach(target UngineCommands UngineCli)
    engine_set_warnings(${target})
    set_target_properties(${target} PROPERTIES FOLDER "Apps")
endforeach()

foreach(app UngineEditor UnginePlayer Sandbox)
    engine_set_warnings(${app})
    set_target_properties(${app} PROPERTIES FOLDER "Apps" VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    if(WIN32)
        if(app STREQUAL UngineEditor) # icon + name and version (Explorer, Task Manager)
            math(EXPR version_build "${ENGINE_BUILD_NUMBER} % 65536")
            configure_file("${CMAKE_SOURCE_DIR}/resources/windows/editor.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/editor.rc" @ONLY)
            target_sources(${app} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/editor.rc")
        else() # a packaged game is a renamed player: no name of ours in it
            target_sources(${app} PRIVATE "${CMAKE_SOURCE_DIR}/resources/windows/ungine.rc")
        endif()
        if(MSVC) # no console window, still entering through main()
            target_link_options(${app} PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
        endif()
    endif()
endforeach()

# --- Install layout (relative, so the tools find their data next to the executables) ---
#   bin/UngineEditor, bin/UnginePlayer, bin/UngineCook, bin/UngineCli, bin/shaders/*.spv, bin/templates/, bin/samples/, bin/resources/
install(TARGETS UngineEditor UnginePlayer UngineCook UngineCli RUNTIME DESTINATION bin)
install(DIRECTORY "${ENGINE_SHADER_OUTPUT_DIR}/" DESTINATION bin/shaders FILES_MATCHING PATTERN "*.spv")
install(DIRECTORY "${CMAKE_SOURCE_DIR}/engine/shaders/" DESTINATION bin/shaders/source) # runtime material shaders
install(DIRECTORY "${CMAKE_SOURCE_DIR}/templates/" DESTINATION bin/templates)
install(DIRECTORY "${CMAKE_SOURCE_DIR}/assets/models" "${CMAKE_SOURCE_DIR}/assets/scripts" "${CMAKE_SOURCE_DIR}/assets/sounds"
        DESTINATION bin/samples)
install(FILES "${CMAKE_SOURCE_DIR}/resources/ungine.png" "${CMAKE_SOURCE_DIR}/resources/ungine.ico" DESTINATION bin/resources)
# Tells launchers (the owner's Creative Hub) which release build is installed: only the number.
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/build.txt" CONTENT "${ENGINE_BUILD_NUMBER}\n" @ONLY NEWLINE_STYLE UNIX)
install(FILES "${CMAKE_BINARY_DIR}/build.txt" DESTINATION bin)
# Licenses: Ungine's two next to bin/, those of the libraries and fonts in licenses/.
install(FILES "${CMAKE_SOURCE_DIR}/LICENSE-MIT" "${CMAKE_SOURCE_DIR}/LICENSE-APACHE" DESTINATION .)
install(FILES "${CMAKE_SOURCE_DIR}/resources/fonts/LICENSE-Roboto.txt" "${CMAKE_SOURCE_DIR}/resources/fonts/LICENSE-MaterialIcons.txt"
        DESTINATION licenses)
foreach(library ${ENGINE_THIRD_PARTY})
    string(TOLOWER "${library}" lower)
    file(GLOB license_files LIST_DIRECTORIES false "${${lower}_SOURCE_DIR}/[Ll][Ii][Cc][Ee][Nn][CcSs][Ee]*")
    list(FILTER license_files EXCLUDE REGEX "\\.cfg$")
    if(NOT license_files)
        file(GLOB license_files LIST_DIRECTORIES false "${${lower}_SOURCE_DIR}/[Cc][Oo][Pp][Yy][Ii][Nn][Gg]*")
    endif()
    if(NOT license_files)
        message(FATAL_ERROR "No license file found for ${library} in '${${lower}_SOURCE_DIR}'")
    endif()
    install(FILES ${license_files} DESTINATION "licenses/${library}")
endforeach()
# The Microsoft C++ runtime next to the programs: a fresh Windows does not have it.
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
    include(InstallRequiredSystemLibraries)
endif()
if(UNIX AND NOT APPLE)
    install(FILES "${CMAKE_SOURCE_DIR}/resources/linux/ungine-editor.desktop.in"
                  "${CMAKE_SOURCE_DIR}/resources/linux/ungine-mime.xml"
            DESTINATION bin/resources)
    install(PROGRAMS "${CMAKE_SOURCE_DIR}/resources/linux/install-desktop-integration.sh" DESTINATION bin)
endif()
