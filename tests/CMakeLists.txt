add_executable(EngineTests AiTests.cpp AllocationProbe.cpp AllocationProbe.h AutomationTests.cpp CoreTests.cpp MalformedInputTests.cpp ScriptTests.cpp LifecycleTests.cpp StreamingTests.cpp CookTests.cpp PhysicsToolsTests.cpp PlayerTests.cpp SpriteTests.cpp TileMapTests.cpp AudioMixTests.cpp ParticleTests.cpp NavigationTests.cpp AnimationTests.cpp RenderingTests.cpp GiTests.cpp TerrainTests.cpp TerrainGeneratorTests.cpp MaterialTests.cpp MorphTests.cpp MorphTestUtil.h ProjectTests.cpp SelfUpdateTests.cpp WorkBackupTests.cpp SceneChangesTests.cpp AudioTests.cpp BlueprintTests.cpp Blueprint2Tests.cpp Blueprint3Tests.cpp BlueprintTestUtil.h Test.h CrashReport.cpp)
target_compile_definitions(EngineTests PRIVATE ENGINE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(EngineTests PRIVATE "${CMAKE_SOURCE_DIR}/engine/src") # GiTests: internal headers
target_link_libraries(EngineTests PRIVATE Engine Automation stb nlohmann_json::nlohmann_json)
target_compile_definitions(EngineTests PRIVATE ENGINE_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets")
engine_set_warnings(EngineTests)
set_target_properties(EngineTests PROPERTIES FOLDER "Tests")
add_test(NAME EngineTests COMMAND EngineTests)

# Needs a Vulkan 1.3 device and a display (CI: Xvfb + Mesa lavapipe).
option(ENGINE_GPU_TESTS "Register GPU integration tests with CTest" OFF)

add_executable(EngineGpuTests GpuTests.cpp Test.h CrashReport.cpp)
target_link_libraries(EngineGpuTests PRIVATE Engine Editor Automation imgui stb)
target_compile_definitions(EngineGpuTests PRIVATE ENGINE_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets")
engine_set_warnings(EngineGpuTests)
set_target_properties(EngineGpuTests PROPERTIES FOLDER "Tests")

if(ENGINE_GPU_TESTS)
    add_test(NAME EngineGpuTests COMMAND EngineGpuTests)
    add_test(NAME SandboxSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 120
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxEditorSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 120 --editor --lights 64
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxLightsSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 60 --lights 1024
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxInstancesSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 60 --instances 5000 --lights 64
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxPhysicsSmoke COMMAND Sandbox assets/models/WaterBottle.glb --frames 120 --physics 300
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxCpuCullingSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 60 --instances 2000 --lights 64 --cpu-culling
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    add_test(NAME SandboxPhysicsEditorSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 60 --editor --physics 100
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    # Hot reload of assets + shaders polling every frame, LOD debug view (7) on the stress grid.
    add_test(NAME SandboxHotReloadSmoke COMMAND Sandbox assets/models/BoxTextured.glb --frames 60 --hot-reload --instances 500 --debug-view 7
             WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    # The editor and the player on a project made from the physics template (Blueprint spawner).
    set(smoke_project "${CMAKE_BINARY_DIR}/smoke_project")
    add_test(NAME SmokeProjectSetup COMMAND ${CMAKE_COMMAND} -DTEMPLATE=${CMAKE_SOURCE_DIR}/templates/Physics
             -DDIR=${smoke_project} -DNAME=SmokeGame -P ${CMAKE_CURRENT_SOURCE_DIR}/MakeProject.cmake)
    set_tests_properties(SmokeProjectSetup PROPERTIES FIXTURES_SETUP smoke_project)
    add_test(NAME UngineEditorSmoke COMMAND UngineEditor ${smoke_project}/SmokeGame.ungineproj --frames 120)
    add_test(NAME UnginePlayerSmoke COMMAND UnginePlayer ${smoke_project}/SmokeGame.ungineproj --frames 200)
    # The exit code alone misses logged errors (a start scene that does not load, a failed asset): any fails.
    set_tests_properties(UngineEditorSmoke UnginePlayerSmoke PROPERTIES FIXTURES_REQUIRED smoke_project RESOURCE_LOCK smoke_project
                         FAIL_REGULAR_EXPRESSION "\\[ERROR\\]")
    # The command line plays the same project in a window of its own and reports the result.
    add_test(NAME UngineCliSmoke COMMAND UngineCli test-game --project ${smoke_project} --frames 60)
    set_tests_properties(UngineCliSmoke PROPERTIES FIXTURES_REQUIRED smoke_project RESOURCE_LOCK smoke_project
                         PASS_REGULAR_EXPRESSION "\"ok\": true" FAIL_REGULAR_EXPRESSION "\\[ERROR\\]")
    # Basic template: streamed music + a 3D looping source (audio through the AssetManager).
    set(smoke_basic "${CMAKE_BINARY_DIR}/smoke_basic")
    add_test(NAME SmokeBasicProjectSetup COMMAND ${CMAKE_COMMAND} -DTEMPLATE=${CMAKE_SOURCE_DIR}/templates/Basic
             -DDIR=${smoke_basic} -DNAME=BasicGame -P ${CMAKE_CURRENT_SOURCE_DIR}/MakeProject.cmake)
    set_tests_properties(SmokeBasicProjectSetup PROPERTIES FIXTURES_SETUP smoke_basic)
    add_test(NAME UnginePlayerBasicSmoke COMMAND UnginePlayer ${smoke_basic}/BasicGame.ungineproj --frames 200)
    set_tests_properties(UnginePlayerBasicSmoke PROPERTIES FIXTURES_REQUIRED smoke_basic FAIL_REGULAR_EXPRESSION "\\[ERROR\\]")
    # 2.5D template: sprites, parallax, a fixed player view, plain background.
    set(smoke_side "${CMAKE_BINARY_DIR}/smoke_side")
    add_test(NAME SmokeSideProjectSetup COMMAND ${CMAKE_COMMAND} -DTEMPLATE=${CMAKE_SOURCE_DIR}/templates/Side25D
             -DDIR=${smoke_side} -DNAME=SideGame -P ${CMAKE_CURRENT_SOURCE_DIR}/MakeProject.cmake)
    set_tests_properties(SmokeSideProjectSetup PROPERTIES FIXTURES_SETUP smoke_side)
    add_test(NAME UnginePlayerSideSmoke COMMAND UnginePlayer ${smoke_side}/SideGame.ungineproj --frames 120)
    set_tests_properties(UnginePlayerSideSmoke PROPERTIES FIXTURES_REQUIRED smoke_side FAIL_REGULAR_EXPRESSION "\\[ERROR\\]")
    # 2D templates: tile maps, a figure of pictures.
    foreach(template Platformer2D Above2D)
        set(smoke_2d "${CMAKE_BINARY_DIR}/smoke_${template}")
        add_test(NAME Smoke${template}ProjectSetup COMMAND ${CMAKE_COMMAND} -DTEMPLATE=${CMAKE_SOURCE_DIR}/templates/${template}
                 -DDIR=${smoke_2d} -DNAME=${template} -P ${CMAKE_CURRENT_SOURCE_DIR}/MakeProject.cmake)
        set_tests_properties(Smoke${template}ProjectSetup PROPERTIES FIXTURES_SETUP smoke_${template})
        add_test(NAME UnginePlayer${template}Smoke COMMAND UnginePlayer ${smoke_2d}/${template}.ungineproj --frames 120)
        set_tests_properties(UnginePlayer${template}Smoke PROPERTIES FIXTURES_REQUIRED smoke_${template}
                             FAIL_REGULAR_EXPRESSION "\\[ERROR\\]")
    endforeach()
    # Open Level in the background behind a custom loading screen (Basic template + start scene).
    set(smoke_switch "${CMAKE_BINARY_DIR}/smoke_switch")
    add_test(NAME SmokeLevelSwitchProjectSetup COMMAND ${CMAKE_COMMAND} -DTEMPLATE=${CMAKE_SOURCE_DIR}/templates/Basic
             -DDIR=${smoke_switch} -DNAME=SwitchGame -DLEVEL_SWITCH=ON -DMODEL=${CMAKE_SOURCE_DIR}/assets/models/BoxTextured.glb
             -P ${CMAKE_CURRENT_SOURCE_DIR}/MakeProject.cmake)
    set_tests_properties(SmokeLevelSwitchProjectSetup PROPERTIES FIXTURES_SETUP smoke_switch)
    add_test(NAME UnginePlayerLevelSwitchSmoke COMMAND UnginePlayer ${smoke_switch}/SwitchGame.ungineproj --frames 200)
    # PASS_REGULAR_EXPRESSION ignores the exit code: errors (validation included) fail via FAIL_REGULAR_EXPRESSION.
    set_tests_properties(UnginePlayerLevelSwitchSmoke PROPERTIES FIXTURES_REQUIRED smoke_switch RESOURCE_LOCK smoke_switch
                         PASS_REGULAR_EXPRESSION "Playing 'SwitchGame' \\([^)]*Annex\\.scene\\.json\\)"
                         FAIL_REGULAR_EXPRESSION "\\[ERROR\\]|not used")
    # The same project cooked (UngineCook: Content.upak, no Content/ folder) and played from the pak:
    # every texture must come cooked out of the pak.
    set(smoke_package "${CMAKE_BINARY_DIR}/smoke_package")
    add_test(NAME SmokePackageSetup COMMAND UngineCook ${smoke_switch}/SwitchGame.ungineproj ${smoke_package})
    set_tests_properties(SmokePackageSetup PROPERTIES FIXTURES_SETUP smoke_package FIXTURES_REQUIRED smoke_switch
                         RESOURCE_LOCK smoke_switch)
    add_test(NAME UnginePackagedPlayerSmoke COMMAND ${smoke_package}/SwitchGame${CMAKE_EXECUTABLE_SUFFIX} --frames 200)
    set_tests_properties(UnginePackagedPlayerSmoke PROPERTIES FIXTURES_REQUIRED smoke_package RESOURCE_LOCK smoke_package
                         PASS_REGULAR_EXPRESSION "Playing 'SwitchGame' \\([^)]*Annex\\.scene\\.json\\)"
                         FAIL_REGULAR_EXPRESSION "\\[ERROR\\]|not used|not cooked into the pak")
    # A patch on top (UngineCook --patch after a content change): the packaged player mounts it.
    add_test(NAME SmokePatchSetup COMMAND ${CMAKE_COMMAND} -DCOOK=$<TARGET_FILE:UngineCook>
             -DPROJECT=${smoke_switch}/SwitchGame.ungineproj -DPACKAGE=${smoke_package}
             -P ${CMAKE_CURRENT_SOURCE_DIR}/PatchSmoke.cmake)
    set_tests_properties(SmokePatchSetup PROPERTIES FIXTURES_SETUP smoke_patch FIXTURES_REQUIRED "smoke_package;smoke_switch"
                         RESOURCE_LOCK "smoke_switch;smoke_package")
    add_test(NAME UnginePatchedPlayerSmoke COMMAND ${smoke_package}/SwitchGame${CMAKE_EXECUTABLE_SUFFIX} --frames 120)
    set_tests_properties(UnginePatchedPlayerSmoke PROPERTIES FIXTURES_REQUIRED smoke_patch RESOURCE_LOCK smoke_package
                         PASS_REGULAR_EXPRESSION "Mounted the packaged content \\(1 patch"
                         FAIL_REGULAR_EXPRESSION "\\[ERROR\\]|not cooked into the pak")
endif()
