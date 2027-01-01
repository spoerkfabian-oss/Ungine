# cmake -DINSTALL=<extracted package root (has bin/)> -DWORK=<scratch dir> [-DRUN_PLAYER=ON] -P PackageSmoke.cmake
# Checks an installed / unpacked Ungine package the way a user meets it: a project made from the
# installed Basic template (level switch + textured model from the installed samples) is cooked with
# the installed UngineCook; the packaged game then runs from its Content.upak (RUN_PLAYER: needs a
# Vulkan driver and a display, e.g. lavapipe + Xvfb).
cmake_minimum_required(VERSION 3.25)
if(NOT INSTALL OR NOT WORK)
    message(FATAL_ERROR "INSTALL and WORK are required")
endif()
set(bin "${INSTALL}/bin")
set(exe "${CMAKE_EXECUTABLE_SUFFIX}")
if(CMAKE_HOST_WIN32)
    set(exe ".exe")
endif()
foreach(required UngineEditor${exe} UnginePlayer${exe} UngineCook${exe} UngineCli${exe} templates/Basic/Content book/de book/en shaders/source samples/models/BoxTextured.glb)
    if(NOT EXISTS "${bin}/${required}")
        message(FATAL_ERROR "Package is missing bin/${required}")
    endif()
endforeach()
file(READ "${bin}/build.txt" build) # fails if it is missing
if(NOT build MATCHES "^[0-9]+\n$")
    message(FATAL_ERROR "bin/build.txt must hold only the build number, not '${build}'")
endif()
foreach(required LICENSE-MIT LICENSE-APACHE licenses/imgui licenses/LICENSE-Roboto.txt)
    if(NOT EXISTS "${INSTALL}/${required}")
        message(FATAL_ERROR "Package is missing ${required}")
    endif()
endforeach()
if(CMAKE_HOST_WIN32) # the Microsoft C++ runtime: a fresh Windows does not have it
    foreach(required msvcp140.dll vcruntime140.dll vcruntime140_1.dll)
        if(NOT EXISTS "${bin}/${required}")
            message(FATAL_ERROR "Package is missing bin/${required}")
        endif()
    endforeach()
endif()
file(GLOB spv "${bin}/shaders/*.spv")
list(LENGTH spv spvCount)
if(spvCount LESS 10)
    message(FATAL_ERROR "Package has only ${spvCount} compiled shaders")
endif()

file(REMOVE_RECURSE "${WORK}")
execute_process(COMMAND "${CMAKE_COMMAND}" -DTEMPLATE=${bin}/templates/Basic -DDIR=${WORK}/project -DNAME=SmokeGame
                        -DLEVEL_SWITCH=ON -DMODEL=${bin}/samples/models/BoxTextured.glb -P "${CMAKE_CURRENT_LIST_DIR}/MakeProject.cmake"
                RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Making the project failed (${result})")
endif()
# The command line changes the project's files (no editor runs here).
execute_process(COMMAND "${bin}/UngineCli${exe}" entity-create --project "${WORK}/project" --scene Content/Scenes/Main.scene.json
                        --name FromCli --kind cube --position 0,3,0
                RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(READ "${WORK}/project/Content/Scenes/Main.scene.json" scene)
if(NOT result EQUAL 0 OR NOT out MATCHES "\"name\": \"FromCli\"" OR NOT scene MATCHES "FromCli")
    message(FATAL_ERROR "UngineCli failed (${result}):\n${out}\n${err}")
endif()
execute_process(COMMAND "${bin}/UngineCook${exe}" "${WORK}/project/SmokeGame.ungineproj" "${WORK}/game"
                RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "UngineCook failed (${result}):\n${out}\n${err}")
endif()
foreach(required SmokeGame${exe} Content.upak SmokeGame.ungineproj shaders/source BuildReport.txt)
    if(NOT EXISTS "${WORK}/game/${required}")
        message(FATAL_ERROR "The packaged game is missing ${required}")
    endif()
endforeach()
if(CMAKE_HOST_WIN32 AND NOT EXISTS "${WORK}/game/vcruntime140.dll")
    message(FATAL_ERROR "The packaged game is missing the C++ runtime")
endif()
message(STATUS "Cooked: ${WORK}/game")

if(RUN_PLAYER)
    execute_process(COMMAND "${WORK}/game/SmokeGame${exe}" --frames 200 RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(log "${out}\n${err}")
    if(NOT result EQUAL 0 OR NOT log MATCHES "Playing 'SmokeGame' \\([^)]*Annex\\.scene\\.json\\)" OR log MATCHES "\\[ERROR\\]|not cooked into the pak")
        message(FATAL_ERROR "The packaged game failed (${result}):\n${log}")
    endif()
    message(STATUS "The packaged game ran and switched levels")
endif()
