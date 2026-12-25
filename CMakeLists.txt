cmake_minimum_required(VERSION 3.25)
project(Engine VERSION 0.47.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

if(NOT MSVC)
    message(WARNING "Primary target is MSVC; other compilers are best-effort.")
endif()

# Warnings only for our own targets, never for third-party code
option(ENGINE_WARNINGS_AS_ERRORS "Treat warnings in the engine's own code as errors (CI)" OFF)
option(ENGINE_TIMESAVER "Build with Timesaver profiling (--profile streams to trace-app live)" OFF)
function(engine_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8 /MP /bigobj) # /bigobj: GpuTests.cpp
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS) # getenv / fopen are fine here
        if(ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# Set by the release workflow, e.g. -DENGINE_PACKAGE_VERSION=0.44.0-build.120 -DENGINE_BUILD_NUMBER=120.
# The self-updater compares the build number with the newest release; 0 (built by hand) never updates.
set(ENGINE_PACKAGE_VERSION "" CACHE STRING "Version in the About window, the package names and the installer (empty: the project's)")
if(NOT ENGINE_PACKAGE_VERSION)
    set(ENGINE_PACKAGE_VERSION "${PROJECT_VERSION}")
endif()
set(ENGINE_BUILD_NUMBER 0 CACHE STRING "Number of the release build (0: built by hand, no self-update)")
set(ENGINE_UPDATE_REPOSITORY "spoerkfabian-oss/Ungine" CACHE STRING "GitHub repository (owner/name) whose releases update the editor")
if(NOT ENGINE_BUILD_NUMBER MATCHES "^[0-9]+$")
    message(FATAL_ERROR "ENGINE_BUILD_NUMBER must be a number")
endif()

include(cmake/Dependencies.cmake)
include(cmake/Shaders.cmake)

add_subdirectory(engine)
add_subdirectory(automation)
add_subdirectory(editor)
add_subdirectory(apps)
add_subdirectory(tools)

option(ENGINE_BUILD_TESTS "Build the test executables" ${PROJECT_IS_TOP_LEVEL})
if(ENGINE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT UngineEditor)

include(cmake/Package.cmake)
