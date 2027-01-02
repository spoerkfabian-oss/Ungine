add_library(Engine STATIC
    src/Assets/Animation.cpp
    src/Assets/AssetManager.cpp
    src/Assets/AssetPaths.cpp
    src/Assets/ContentCooker.cpp
    src/Assets/Packaging.cpp
    src/Audio/AudioEngine.cpp
    src/Audio/AudioSystem.cpp
    src/Audio/Sound.cpp
    src/Audio/SoundCue.cpp
    src/Assets/GltfLoader.cpp
    src/Assets/Model.cpp
    src/Assets/Primitives.cpp
    src/Assets/TextureCooker.cpp
    src/Assets/MeshOptimizer.cpp
    src/Core/Application.cpp
    src/Core/FileReloadCache.cpp
    src/Core/FileSystem.cpp
    src/Core/GameOptions.cpp
    src/Core/Input.cpp
    src/Core/LoadMonitor.cpp
    src/Core/Profiling.cpp
    src/Core/Platform.cpp
    src/Core/Project.cpp
    src/Core/SelfUpdate.cpp
    src/Core/WorkBackup.cpp
    src/Core/Sha256.cpp
    src/Core/ThreadPool.cpp
    src/Core/Window.cpp
    src/Core/WindowFrame.cpp
    src/Events/EventBus.cpp
    src/Game/GameSystems.cpp
    src/Game/PlayerControl.cpp
    src/Renderer/Environment.cpp
    src/Renderer/GeometryPool.cpp
    src/Renderer/GiBvh.cpp
    src/Renderer/GiData.cpp
    src/Renderer/GiRenderer.cpp
    src/Renderer/GpuCulling.cpp
    src/Renderer/GpuProfiler.cpp
    src/Renderer/GpuScene.cpp
    src/Renderer/ParticleRenderer.cpp
    src/Renderer/TerrainRenderer.cpp
    src/Renderer/RangeAllocator.cpp
    src/Renderer/Renderer.cpp
    src/Renderer/FrameCapture.cpp
    src/Renderer/RenderQuality.cpp
    src/Renderer/SceneRenderer.cpp
    src/Renderer/LoadDisplay.cpp
    src/Renderer/TextOverlay.cpp
    src/Renderer/ShaderCompiler.cpp
    src/Renderer/ShaderReload.cpp
    src/Renderer/ShadowAtlas.cpp
    src/Renderer/ShadowCascades.cpp
    src/Renderer/Vulkan/Bindless.cpp
    src/Renderer/Vulkan/Buffer.cpp
    src/Renderer/Vulkan/Image.cpp
    src/Renderer/Vulkan/Pipeline.cpp
    src/Renderer/Vulkan/Swapchain.cpp
    src/Renderer/Vulkan/Upload.cpp
    src/Renderer/Vulkan/VkUtils.cpp
    src/Renderer/Vulkan/VulkanContext.cpp
    src/Renderer/Vulkan/VmaImpl.cpp
    src/Scene/Camera.cpp
    src/Scene/Frustum.cpp
    src/Scene/AabbTree.cpp
    src/Scene/Scene.cpp
    src/Scene/SceneChanges.cpp
    src/Scene/SceneSerializer.cpp
    src/Scene/Decals.cpp
    src/Terrain/TerrainData.cpp
    src/Terrain/TerrainBrush.cpp
    src/Terrain/TerrainGenerator.cpp
    src/Terrain/TerrainRecipe.cpp
    src/Scene/Prefab.cpp
    src/Scene/LevelStreaming.cpp
    src/Scene/SpatialIndex.cpp
    src/UI/UiLayout.cpp
    src/UI/UiSystem.cpp
    src/Material/MaterialGraph.cpp
    src/Material/MaterialCodegen.cpp
    src/Material/MaterialFunction.cpp
    src/Material/MaterialBuild.cpp
    src/Particles/ParticleEffect.cpp
    src/Particles/GpuParticles.cpp
    src/Particles/ParticleWorld.cpp
    src/Navigation/NavigationWorld.cpp
    src/Navigation/NavJson.cpp
    src/Sprites/Sprite.cpp
    src/Sprites/TileGrid.cpp
    src/Sprites/TileMap.cpp
    src/Renderer/SpriteBatch.cpp
    src/Ai/BehaviorTree.cpp
    src/Ai/AiSystem.cpp
    src/Ai/Lives.cpp
    src/Animation/AnimGraph.cpp
    src/Animation/AnimGraphPlayer.cpp
    src/Animation/AnimIk.cpp
    src/Animation/AnimRetarget.cpp
    src/Animation/AnimationSystem.cpp
    src/Physics/PhysicsMaterial.cpp
    src/Physics/PhysicsWorld.cpp
    src/Physics/Ragdoll.cpp
    src/Script/ScriptGraph.cpp
    src/Script/ScriptNodes.cpp
    src/Script/ScriptValue.cpp
    src/Script/ScriptExpand.cpp
    src/Script/ScriptInherit.cpp
    src/Script/ScriptCondition.cpp
    src/Script/ScriptRegistry.cpp
    src/Script/ScriptSystem.cpp
    src/ThirdParty/ThirdPartyImpl.cpp)

# shaders/include: engine_shared.h, the constants shared by C++ and GLSL.
target_include_directories(Engine PUBLIC include shaders/include PRIVATE src)

# Timesaver profiling (Engine/Core/Profiling.h): the vendored one-header client. Its macros
# compile to nothing unless ENGINE_TIMESAVER is on.
target_include_directories(Engine PUBLIC third_party/timesaver)
if(ENGINE_TIMESAVER)
    target_compile_definitions(Engine PUBLIC ENABLE_TIMESAVER)
    target_link_libraries(Engine PRIVATE $<$<PLATFORM_ID:Windows>:ws2_32>)
endif()

target_link_libraries(Engine
    PUBLIC  Vulkan::Headers volk vk-bootstrap::vk-bootstrap
            GPUOpen::VulkanMemoryAllocator glfw glm::glm
    PRIVATE cgltf stb nlohmann_json::nlohmann_json Jolt meshoptimizer bc7enc miniaudio recastnav zstd monocypher
            glslang glslang-default-resource-limits
            $<$<PLATFORM_ID:Windows>:shell32>)

# WindowFrame.cpp talks to the window manager through GLFW's X11 connection (needs the headers only).
if(UNIX AND NOT APPLE AND GLFW_BUILD_X11)
    set_property(SOURCE src/Core/WindowFrame.cpp APPEND PROPERTY COMPILE_DEFINITIONS ENGINE_X11)
    target_link_libraries(Engine PRIVATE ${CMAKE_DL_LIBS})
endif()

# Project templates (installed next to the executables, see the root CMakeLists).
target_compile_definitions(Engine PRIVATE ENGINE_TEMPLATE_DIR="${CMAKE_SOURCE_DIR}/templates")

target_compile_definitions(Engine PUBLIC
    GLFW_INCLUDE_NONE
    ENGINE_SHADER_DIR="${ENGINE_SHADER_OUTPUT_DIR}"
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_ENABLE_EXPERIMENTAL
    VMA_STATIC_VULKAN_FUNCTIONS=0
    VMA_DYNAMIC_VULKAN_FUNCTIONS=1
    $<$<PLATFORM_ID:Windows>:NOMINMAX WIN32_LEAN_AND_MEAN>
    $<$<CONFIG:Debug>:ENGINE_DEBUG>)

# Shader hot reload (development): recompile with the same compiler and flags as the build.
target_compile_definitions(Engine PRIVATE
    ENGINE_GLSLC="${GLSLC_EXECUTABLE}"
    ENGINE_SHADER_INCLUDE_DIR="${ENGINE_SHADER_INCLUDE_DIR}"
    ENGINE_SHADER_SOURCE_DIR="${CMAKE_SOURCE_DIR}/engine/shaders"
    ENGINE_SHADER_OPTIMIZE=$<IF:$<CONFIG:Debug>,0,1>)

# Version and build number of this copy (SelfUpdate.h); only this file changes with them.
set_property(SOURCE src/Core/SelfUpdate.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    "ENGINE_BUILD_NUMBER=${ENGINE_BUILD_NUMBER}"
    "ENGINE_VERSION_STRING=\"${ENGINE_PACKAGE_VERSION}\""
    "ENGINE_UPDATE_REPOSITORY=\"${ENGINE_UPDATE_REPOSITORY}\"")

engine_set_warnings(Engine)
engine_copy_shader_sources(Engine)
set_target_properties(Engine PROPERTIES FOLDER "Engine")

# Shared GLSL includes (bindless.glsl, ...) show up in the IDE
set(ENGINE_SHADER_INCLUDES
    shaders/include/engine_shared.h
    shaders/include/bindless.glsl
    shaders/include/cull_common.glsl
    shaders/include/decals.glsl
    shaders/include/depth_normal.glsl
    shaders/include/exposure.glsl
    shaders/include/frame.glsl
    shaders/include/lights.glsl
    shaders/include/ibl_common.glsl
    shaders/include/mesh_common.glsl
    shaders/include/mesh_shading.glsl
    shaders/include/particle.glsl
    shaders/include/sprite.glsl
    shaders/include/particle_material.glsl
    shaders/include/pbr.glsl
    shaders/include/scene_common.glsl
    shaders/include/shadow.glsl
    shaders/include/gi_common.glsl
    shaders/include/gi_trace.glsl
    shaders/include/sky.glsl
    shaders/include/ssr.glsl
    shaders/include/fog.glsl
    shaders/include/shading.glsl
    shaders/include/terrain.glsl
    shaders/include/terrain_depth.glsl
    shaders/include/terrain_layers.glsl
    shaders/include/terrain_material.glsl
    shaders/include/foliage_material.glsl
    shaders/include/surface.glsl)
target_sources(Engine PRIVATE ${ENGINE_SHADER_INCLUDES})
set_source_files_properties(${ENGINE_SHADER_INCLUDES} PROPERTIES HEADER_FILE_ONLY TRUE)

engine_add_shaders(Engine SOURCES
    shaders/gi_blend.comp
    shaders/gi_card.vert
    shaders/gi_trace.comp
    shaders/gi_trace_rt.comp
    shaders/bloom_downsample.comp
    shaders/bloom_upsample.comp
    shaders/depth_normal.frag
    shaders/depth_normal_id.frag
    shaders/exposure_average.comp
    shaders/fullscreen.vert
    shaders/gtao.comp
    shaders/cluster_cull.comp
    shaders/gpu_cull.comp
    shaders/gtao_denoise.comp
    shaders/gtao_temporal.comp
    shaders/hiz.comp
    shaders/ibl_brdf.comp
    shaders/ibl_irradiance.comp
    shaders/ibl_prefilter.comp
    shaders/ibl_sky.comp
    shaders/light_cull.comp
    shaders/luminance_histogram.comp
    shaders/mesh.frag
    shaders/mesh_blend.frag
    shaders/mesh.vert
    shaders/particle.frag
    shaders/particle.vert
    shaders/particle_mesh.frag
    shaders/particle_mesh.vert
    shaders/particle_ribbon.vert
    shaders/particle_simulate.comp
    shaders/particle_sort.comp
    shaders/scatter.comp
    shaders/sprite.vert
    shaders/sprite.frag
    shaders/taa.comp
    shaders/ssr_hiz.comp
    shaders/ssr_trace.comp
    shaders/ssr_resolve.comp
    shaders/ssr_blur.comp
    shaders/fog_inject.comp
    shaders/fog_integrate.comp
    shaders/terrain.vert
    shaders/terrain.frag
    shaders/terrain_depth.frag
    shaders/terrain_depth_id.frag
    shaders/terrain_shadow.vert
    shaders/terrain_shadow.frag
    shaders/foliage.vert
    shaders/foliage.frag
    shaders/foliage_depth.frag
    shaders/foliage_depth_id.frag
    shaders/foliage_shadow.vert
    shaders/foliage_shadow.frag
    shaders/shadow.vert
    shaders/shadow_mask.frag
    shaders/sky.frag
    shaders/text.frag
    shaders/text.vert
    shaders/tonemap.frag)
