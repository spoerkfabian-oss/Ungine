include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# --- Vulkan headers (pinned; SDK only needed at runtime for validation layers + glslc) ---
FetchContent_Declare(Vulkan-Headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG        v1.4.363
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(Vulkan-Headers)   # provides Vulkan::Headers

# --- volk: meta-loader, no link against vulkan-1.lib ---
set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG        vulkan-sdk-1.4.357.0
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(volk)
target_link_libraries(volk PUBLIC Vulkan::Headers)

# --- vk-bootstrap: instance/device selection boilerplate ---
set(VK_BOOTSTRAP_TEST    OFF CACHE BOOL "" FORCE)
set(VK_BOOTSTRAP_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(vk_bootstrap
    GIT_REPOSITORY https://github.com/charles-lunarg/vk-bootstrap.git
    GIT_TAG        v1.4.363
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(vk_bootstrap)

# --- Vulkan Memory Allocator ---
FetchContent_Declare(VulkanMemoryAllocator
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.4.0
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(VulkanMemoryAllocator)

# --- GLFW ---
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(glfw)

# --- GLM ---
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.3
    GIT_SHALLOW    TRUE
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(glm)

# --- cgltf (glTF 2.0 parser, single header) ---
FetchContent_Declare(cgltf
    GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
    GIT_TAG        v1.15
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none) # headers only: don't run its CMakeLists
FetchContent_MakeAvailable(cgltf)
add_library(cgltf INTERFACE)
target_include_directories(cgltf SYSTEM INTERFACE "${cgltf_SOURCE_DIR}")

# --- stb_image (no release tags: pinned commit) ---
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        2c980bb59875b0d32144a71867fbdebb2f77cd20
    SOURCE_SUBDIR  _none)
FetchContent_MakeAvailable(stb)
add_library(stb INTERFACE)
target_include_directories(stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")

# --- meshoptimizer (engine-private: vertex cache / fetch optimization, LOD simplification) ---
FetchContent_Declare(meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG        v0.25
    GIT_SHALLOW    TRUE
    SYSTEM)
set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL           OFF CACHE BOOL "" FORCE) # our install/package holds only the tools
FetchContent_MakeAvailable(meshoptimizer)

# --- bc7enc_rdo (BC7 + BC4/BC5 block encoders / decoders; MIT or public domain, pinned commit) ---
FetchContent_Declare(bc7enc
    GIT_REPOSITORY https://github.com/richgel999/bc7enc_rdo.git
    GIT_TAG        b9438627eef73a1157e84201b6fa6eb2ffd6d9f0
    SOURCE_SUBDIR  _none) # its CMakeLists builds a command line tool
FetchContent_MakeAvailable(bc7enc)
add_library(bc7enc STATIC "${bc7enc_SOURCE_DIR}/bc7enc.cpp" "${bc7enc_SOURCE_DIR}/rgbcx.cpp"
                          "${bc7enc_SOURCE_DIR}/bc7decomp.cpp")
target_include_directories(bc7enc SYSTEM PUBLIC "${bc7enc_SOURCE_DIR}")
set_target_properties(bc7enc PROPERTIES FOLDER "ThirdParty")

# --- zstd (pak entry compression; BSD): the library sources only, without assembly ---
FetchContent_Declare(zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG        v1.5.6
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none) # its CMake project lives in build/cmake and builds the programs too
FetchContent_MakeAvailable(zstd)
file(GLOB ZSTD_SOURCES "${zstd_SOURCE_DIR}/lib/common/*.c" "${zstd_SOURCE_DIR}/lib/compress/*.c"
                       "${zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(zstd STATIC ${ZSTD_SOURCES})
target_include_directories(zstd SYSTEM PUBLIC "${zstd_SOURCE_DIR}/lib")
target_compile_definitions(zstd PRIVATE ZSTD_DISABLE_ASM)
set_target_properties(zstd PROPERTIES FOLDER "ThirdParty" POSITION_INDEPENDENT_CODE ON)

# --- Monocypher (pak signatures: Ed25519 + BLAKE2b; CC0 / BSD-2) ---
FetchContent_Declare(monocypher
    GIT_REPOSITORY https://github.com/LoupVaillant/Monocypher.git
    GIT_TAG        4.0.2
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none)
FetchContent_MakeAvailable(monocypher)
add_library(monocypher STATIC "${monocypher_SOURCE_DIR}/src/monocypher.c"
                              "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
target_include_directories(monocypher SYSTEM PUBLIC "${monocypher_SOURCE_DIR}/src" "${monocypher_SOURCE_DIR}/src/optional")
set_target_properties(monocypher PROPERTIES FOLDER "ThirdParty")

# --- miniaudio (devices, mixing, 3D spatialization, decoders; public domain / MIT-0) ---
# Built as our own static library together with stb_vorbis (OGG) and the reverb node
# (verblib, MIT-0), both shipped in miniaudio's extras. See engine/src/ThirdParty/miniaudio_impl.c.
FetchContent_Declare(miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG        0.11.22
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none) # its CMakeLists builds several libraries we do not need
FetchContent_MakeAvailable(miniaudio)
add_library(miniaudio STATIC "${CMAKE_SOURCE_DIR}/engine/src/ThirdParty/miniaudio_impl.c")
# No resource manager (and its job thread): the engine decodes through its own AssetManager.
target_compile_definitions(miniaudio PUBLIC MA_NO_RESOURCE_MANAGER)
target_include_directories(miniaudio SYSTEM PUBLIC "${miniaudio_SOURCE_DIR}"
                                                   "${miniaudio_SOURCE_DIR}/extras/nodes/ma_reverb_node")
if(UNIX AND NOT APPLE)
    target_link_libraries(miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m) # backends are loaded at runtime
endif()
set_target_properties(miniaudio PROPERTIES FOLDER "ThirdParty")

# --- recastnavigation (navmesh generation, path queries, crowd simulation; zlib license) ---
# Recast + Detour + DetourCrowd + DetourTileCache as one engine-private static library.
FetchContent_Declare(recastnavigation
    GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
    GIT_TAG        v1.6.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none) # its CMakeLists builds the demo / tests
FetchContent_MakeAvailable(recastnavigation)
set(RECAST_MODULES Recast Detour DetourCrowd DetourTileCache)
set(RECAST_SOURCES)
set(RECAST_INCLUDES)
foreach(module ${RECAST_MODULES})
    file(GLOB module_sources CONFIGURE_DEPENDS "${recastnavigation_SOURCE_DIR}/${module}/Source/*.cpp")
    list(APPEND RECAST_SOURCES ${module_sources})
    list(APPEND RECAST_INCLUDES "${recastnavigation_SOURCE_DIR}/${module}/Include")
endforeach()
add_library(recastnav STATIC ${RECAST_SOURCES})
target_include_directories(recastnav SYSTEM PUBLIC ${RECAST_INCLUDES})
set_target_properties(recastnav PROPERTIES FOLDER "ThirdParty")

# --- glslang (engine-private): GLSL -> SPIR-V at runtime for generated material shaders ---
set(GLSLANG_TESTS            OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL   OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES  OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER       OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT               OFF CACHE BOOL "" FORCE) # no SPIRV-Tools
set(ENABLE_HLSL              OFF CACHE BOOL "" FORCE)
set(ENABLE_CTEST             OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL           OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG        vulkan-sdk-1.4.357.0
    GIT_SHALLOW    TRUE
    SYSTEM)
FetchContent_MakeAvailable(glslang)
foreach(target glslang glslang-default-resource-limits OSDependent GenericCodeGen MachineIndependent SPIRV)
    if(TARGET ${target})
        set_target_properties(${target} PROPERTIES FOLDER "ThirdParty")
        if(NOT MSVC)
            target_compile_options(${target} PRIVATE -O2 -w)
        endif()
    endif()
endforeach()

# Texture encoding, mesh simplification and navmesh tiles run on workers even in Debug builds:
# optimize them (GCC / Clang; MSVC Debug keeps /RTC1, which /O2 conflicts with).
foreach(target bc7enc meshoptimizer miniaudio recastnav)
    if(NOT MSVC)
        target_compile_options(${target} PRIVATE -O2 -w)
    endif()
endforeach()

# --- Jolt Physics (engine-private; RTTI on: engine classes derive from Jolt interfaces) ---
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)      # keep our flags (sanitizers, MSVC runtime)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(USE_ASSERTS ON CACHE BOOL "" FORCE)             # routed to the engine log (PhysicsWorld)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.6.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(JoltPhysics)

# --- nlohmann/json: scene files, editor snapshots (engine-private) ---
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_Declare(nlohmann_json
    URL      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    SYSTEM)  # third-party headers: no warnings in our /W4 builds
FetchContent_MakeAvailable(nlohmann_json)

# --- Dear ImGui (docking branch) + GLFW/Vulkan backends: editor only ---
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.92.9-docking
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none) # no CMake project upstream
FetchContent_MakeAvailable(imgui)
# The backend changes the layout of all images of a new window's swapchain before it has acquired them, which Vulkan
# forbids (newer validation layers report it). Patched copy: the first use of an image starts from UNDEFINED instead
# (every image is cleared anyway).
file(READ ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp imgui_vulkan)
string(REPLACE "\r" "" imgui_vulkan "${imgui_vulkan}")
foreach(edit "barrier.image = wd->Frames[i].Backbuffer|continue" # the loop in CreateWindowCommandBuffers
             "barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR|barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED") # RenderWindow
    string(REPLACE "|" ";" edit "${edit}")
    list(GET edit 0 from)
    list(GET edit 1 to)
    string(FIND "${imgui_vulkan}" "${from}" first)
    string(FIND "${imgui_vulkan}" "${from}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "imgui_impl_vulkan.cpp has changed: check whether the patch in Dependencies.cmake is still needed")
    endif()
    string(REPLACE "${from}" "${to}" imgui_vulkan "${imgui_vulkan}")
endforeach()
set(imgui_vulkan_file ${CMAKE_BINARY_DIR}/patched/imgui_impl_vulkan.cpp)
file(CONFIGURE OUTPUT ${imgui_vulkan_file} CONTENT "${imgui_vulkan}" @ONLY) # (written only when it differs)
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_vulkan_file}
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp) # InputText with std::string
target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends
                           ${imgui_SOURCE_DIR}/misc/cpp)
target_compile_definitions(imgui PUBLIC
    IMGUI_IMPL_VULKAN_USE_VOLK        # backend calls through volk's function pointers
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS
    IMGUI_ENABLE_TEST_ENGINE          # only the hooks: Ui::PointAt finds widgets by their label (UiPointer.cpp)
    GLFW_INCLUDE_NONE)
target_link_libraries(imgui PUBLIC glfw volk)
set_target_properties(imgui PROPERTIES FOLDER "ThirdParty")

# --- ImGuizmo (no release tags for current ImGui: pinned commit) ---
FetchContent_Declare(imguizmo
    GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
    GIT_TAG        18cef5e031d8c6973d80284c67f60549fafd78c1
    SOURCE_SUBDIR  _none)
FetchContent_MakeAvailable(imguizmo)
add_library(imguizmo STATIC ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
target_include_directories(imguizmo SYSTEM PUBLIC ${imguizmo_SOURCE_DIR}/src)
target_link_libraries(imguizmo PUBLIC imgui)
set_target_properties(imguizmo PROPERTIES FOLDER "ThirdParty")

# Everything above: their license texts are installed with Ungine (apps/CMakeLists.txt).
set(ENGINE_THIRD_PARTY Vulkan-Headers volk vk_bootstrap VulkanMemoryAllocator glfw glm cgltf stb meshoptimizer bc7enc zstd monocypher
    miniaudio recastnavigation glslang JoltPhysics nlohmann_json imgui imguizmo)
