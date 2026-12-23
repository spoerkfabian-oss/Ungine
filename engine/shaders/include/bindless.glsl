#ifndef ENGINE_BINDLESS_GLSL
#define ENGINE_BINDLESS_GLSL
#include "engine_shared.h"
// Global descriptor set 0 - mirrors Engine::BindlessRegistry.
// Requires (declare in the main shader, right after #version):
//   #extension GL_EXT_nonuniform_qualifier : require

layout(set = 0, binding = 0) uniform texture2D uTextures[];
layout(set = 0, binding = 0) uniform utexture2D uUintTextures[]; // same binding, integer formats (entity IDs)
layout(set = 0, binding = 1) uniform sampler   uSamplers[];
layout(set = 0, binding = 2, rgba16f) uniform image2D uStorageImages[]; // HDR targets
layout(set = 0, binding = 3) uniform textureCube uCubeTextures[];
layout(set = 0, binding = 4, rgba16f) uniform image2DArray uStorageArrays[]; // cube faces as layers
layout(set = 0, binding = 5) uniform texture3D uVolumeTextures[];
layout(set = 0, binding = 6, rgba16f) uniform image3D uStorageVolumes[]; // froxel volumes

// Engine::DefaultSampler (engine_shared.h)
#define SAMPLER_LINEAR_REPEAT ENGINE_SAMPLER_LINEAR_REPEAT
#define SAMPLER_LINEAR_CLAMP  ENGINE_SAMPLER_LINEAR_CLAMP
#define SAMPLER_NEAREST_CLAMP ENGINE_SAMPLER_NEAREST_CLAMP
#define SAMPLER_SHADOW        ENGINE_SAMPLER_SHADOW // comparison sampler (reverse-Z: GREATER_OR_EQUAL)

// nonuniformEXT is required when indices can diverge within a draw (e.g. per-material).
vec4 SampleTexture(uint texIndex, uint samplerIndex, vec2 uv)
{
    return texture(sampler2D(uTextures[nonuniformEXT(texIndex)], uSamplers[nonuniformEXT(samplerIndex)]), uv);
}

// Explicit LOD: required outside fragment shaders (no implicit derivatives in compute).
vec4 SampleTextureLod(uint texIndex, uint samplerIndex, vec2 uv, float lod)
{
    return textureLod(sampler2D(uTextures[nonuniformEXT(texIndex)], uSamplers[nonuniformEXT(samplerIndex)]), uv, lod);
}

vec4 SampleCube(uint cubeIndex, uint samplerIndex, vec3 dir, float lod)
{
    return textureLod(samplerCube(uCubeTextures[nonuniformEXT(cubeIndex)], uSamplers[nonuniformEXT(samplerIndex)]),
                      dir, lod);
}

#endif
