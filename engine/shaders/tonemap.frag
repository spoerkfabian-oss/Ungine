#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
#include "bindless.glsl"
#include "exposure.glsl"
#include "frame.glsl"

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer OutlineBits { uint words[]; };

layout(push_constant) uniform TonemapPush {
    ExposureState state;         // auto exposure result of this frame
    uint          hdrTexture;
    uint          tonemapper;    // Engine::Tonemapper: 0 PBR Neutral, 1 ACES (fitted), 2 none (clamp)
    float         exposure;      // manual exposure, or compensation already folded into `state`
    uint          bloomTexture;  // half-resolution bloom result (mip 0 of the chain)
    float         bloomStrength; // 0 = bloom off (the texture is not read)
    uint          autoExposure;
    uint          debugView;     // Engine::DebugView: 0 off, 1 AO, 2 normals, 3 light clusters, 4 shadow atlas,
                                 // 5 Hi-Z, 6 culling, 7 LOD (tints drawn by the mesh pass), 8 motion vectors
    uint          debugTexture;  // slot shown by the debug view (light clusters: depth; shadow atlas: atlas)
    FrameData     frame;         // light clusters view
    uint          idTexture;     // entity IDs (R32_UINT), editor outline
    uint          outlineWords;  // 0: no outline
    OutlineBits   outline;       // bit per entity slot index
    vec4          outlineColor;  // rgb, a = opacity
    float         sharpness;     // TAA unsharp mask (0 = off)
    float         inputScaleX;   // scene targets (IDs, depth, debug views) / output size (TAA upscaling)
    float         inputScaleY;
} pc;

layout(location = 0) out vec4 outColor;

// Khronos PBR Neutral (https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral).
vec3 PbrNeutral(vec3 color)
{
    const float startCompression = 0.8 - 0.04;
    const float desaturation     = 0.15;

    const float x      = min(color.r, min(color.g, color.b));
    const float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;

    const float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return color;

    const float d       = 1.0 - startCompression;
    const float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;

    const float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return mix(color, vec3(newPeak), g);
}

// ACES RRT + ODT fit by Stephen Hill (sRGB/Rec.709 in and out). GLSL matrices are column-major.
vec3 AcesFitted(vec3 color)
{
    const mat3 inputMat  = mat3(0.59719, 0.07600, 0.02840, 0.35458, 0.90834, 0.13383, 0.04823, 0.01566, 0.83777);
    const mat3 outputMat = mat3(1.60475, -0.10208, -0.00327, -0.53108, 1.10813, -0.07276, -0.07367, -0.00605, 1.07602);
    color            = inputMat * color;
    const vec3 a     = color * (color + 0.0245786) - 0.000090537;
    const vec3 b     = color * (0.983729 * color + 0.4329510) + 0.238081;
    return clamp(outputMat * (a / b), 0.0, 1.0);
}

// Blue -> cyan -> green -> yellow -> red for t in [0, 1].
vec3 Heat(float t)
{
    return clamp(vec3(1.5 - abs(4.0 * t - 3.0), 1.5 - abs(4.0 * t - 2.0), 1.5 - abs(4.0 * t - 1.0)), 0.0, 1.0);
}

// Lights per cluster over a gray version of the image; white = cluster list full.
vec3 LightClusterOverlay(vec3 ldr, ivec2 pixel, vec2 fragCoord)
{
    const vec3  gray  = vec3(dot(ldr, vec3(0.2126, 0.7152, 0.0722)) * 0.5);
    const float depth = texelFetch(sampler2D(uTextures[nonuniformEXT(pc.debugTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                                   pixel, 0).r;
    FrameData frame = pc.frame;
    if (depth <= 0.0 || frame.lightInfo.x == 0u)
        return gray;
    const float viewDepth = frame.clusterDepth.x / depth; // reverse-Z, infinite far
    const uint  cluster   = ClusterIndex(fragCoord, viewDepth, frame.clusterParams.zw, frame.clusterParams.x,
                                         frame.clusterParams.y);
    const uint  count     = frame.clusters.counts[cluster];
    vec3        color     = count == 0u ? gray
                          : count >= CLUSTER_MAX_LIGHTS ? vec3(1.0)
                                                         : mix(gray, Heat(min(float(count) / 32.0, 1.0)), 0.75);
    // Tile borders.
    const vec2 f = fract(fragCoord * frame.clusterParams.zw);
    const vec2 w = frame.clusterParams.zw * 1.5;
    if (f.x < w.x || f.y < w.y)
        color *= 0.5;
    return color;
}

bool Outlined(uint id)
{
    if (id == 0u)
        return false;
    const uint index = id - 1u;
    const uint word  = index >> 5u;
    return word < pc.outlineWords && (pc.outline.words[word] & (1u << (index & 31u))) != 0u;
}

// Edge of the outlined entities' visible pixels, 2 px on both sides.
bool OutlineEdge(ivec2 pixel)
{
    const ivec2 size   = textureSize(usampler2D(uUintTextures[nonuniformEXT(pc.idTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]), 0);
    const bool  center = Outlined(texelFetch(usampler2D(uUintTextures[nonuniformEXT(pc.idTexture)],
                                                        uSamplers[SAMPLER_NEAREST_CLAMP]), pixel, 0).r);
    for (int y = -2; y <= 2; y += 2)
        for (int x = -2; x <= 2; x += 2) {
            const ivec2 p = clamp(pixel + ivec2(x, y), ivec2(0), size - 1);
            if (Outlined(texelFetch(usampler2D(uUintTextures[nonuniformEXT(pc.idTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                                    p, 0).r) != center)
                return true;
        }
    return false;
}

void main()
{
    // Same size as the swapchain: fetch the texel under this pixel.
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
    // Scene targets (IDs, depth, AO, normals, velocity) may be smaller than the output (renderScale).
    const vec2  sceneCoord = gl_FragCoord.xy * vec2(pc.inputScaleX, pc.inputScaleY);
    const ivec2 scenePixel = ivec2(sceneCoord);
    vec3 hdr = texelFetch(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                          pixel, 0).rgb;
    if (pc.sharpness > 0.0) { // unsharp mask against the 4 neighbors (TAA softens the image a little)
        const ivec2 size = textureSize(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]), 0);
        vec3 sum = vec3(0.0);
        for (int i = 0; i < 4; ++i) {
            const ivec2 offset = ivec2(i == 0 ? 1 : (i == 1 ? -1 : 0), i == 2 ? 1 : (i == 3 ? -1 : 0));
            sum += texelFetch(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                              clamp(pixel + offset, ivec2(0), size - 1), 0).rgb;
        }
        hdr = max(hdr + (hdr - sum * 0.25) * pc.sharpness, vec3(0.0));
    }
    if (pc.bloomStrength > 0.0) {
        const vec2 size  = vec2(textureSize(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)],
                                                      uSamplers[SAMPLER_NEAREST_CLAMP]), 0));
        const vec3 bloom = SampleTexture(pc.bloomTexture, SAMPLER_LINEAR_CLAMP, gl_FragCoord.xy / size).rgb;
        hdr              = mix(hdr, bloom, pc.bloomStrength);
    }
    if (pc.debugView == 4u) { // whole atlas stretched over the screen; reverse-Z: near = bright
        const vec2  size  = vec2(textureSize(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)],
                                                       uSamplers[SAMPLER_NEAREST_CLAMP]), 0));
        const float depth = SampleTextureLod(pc.debugTexture, SAMPLER_NEAREST_CLAMP, gl_FragCoord.xy / size, 0.0).r;
        outColor          = vec4(vec3(sqrt(sqrt(max(depth, 0.0)))), 1.0);
        return;
    }
    if (pc.debugView == 5u) { // Hi-Z level hizInfo.w (farthest depth per texel); dark blue: no pyramid
        FrameData frame = pc.frame;
        const uvec4     info  = frame.hizInfo;
        if (info.z == 0u) {
            outColor = vec4(0.0, 0.0, 0.15, 1.0);
            return;
        }
        const uint  level = min(info.w, info.z - 1u);
        const uvec2 size  = HiZLevelSize(info.xy, level);
        const uvec2 texel = min(uvec2(scenePixel) >> (level + 1u), size - 1u);
        const float depth = frame.hiz.d[HiZLevelOffset(info.xy, level) + texel.y * size.x + texel.x];
        outColor          = vec4(vec3(sqrt(sqrt(max(depth, 0.0)))), 1.0);
        return;
    }
    if (pc.debugView == 8u) { // motion vectors: red/green = x/y in pixels (x 1/8), black = still
        const vec2 v    = texelFetch(sampler2D(uTextures[nonuniformEXT(pc.debugTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                                     scenePixel, 0).rg;
        const vec2 size = vec2(textureSize(sampler2D(uTextures[nonuniformEXT(pc.debugTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]), 0));
        outColor = vec4(clamp(abs(v * size) / 8.0, 0.0, 1.0), 0.0, 1.0);
        return;
    }
    if (pc.debugView == 1u || pc.debugView == 2u) {
        const vec3 v = texelFetch(sampler2D(uTextures[nonuniformEXT(pc.debugTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]),
                                  scenePixel, 0).rgb;
        outColor = vec4(pc.debugView == 1u ? v.rrr : v * 0.5 + 0.5, 1.0);
        return;
    }
    if (pc.debugView == 9u) { // reflections: color x confidence (black = IBL fallback)
        const vec2 size = vec2(textureSize(sampler2D(uTextures[nonuniformEXT(pc.hdrTexture)], uSamplers[SAMPLER_NEAREST_CLAMP]), 0));
        const vec4 s    = SampleTextureLod(pc.debugTexture, SAMPLER_LINEAR_CLAMP, gl_FragCoord.xy / size, 0.0);
        hdr = s.rgb * s.a;
    }
    hdr *= pc.autoExposure != 0u ? pc.state.exposure : pc.exposure;
    vec3 ldr;
    switch (pc.tonemapper) {
    case 0u: ldr = PbrNeutral(hdr); break;
    case 1u: ldr = AcesFitted(hdr); break;
    default: ldr = clamp(hdr, 0.0, 1.0); break;
    }
    if (pc.debugView == 3u)
        ldr = LightClusterOverlay(ldr, scenePixel, sceneCoord);
    if (pc.outlineWords > 0u && OutlineEdge(scenePixel))
        ldr = mix(ldr, pc.outlineColor.rgb, pc.outlineColor.a);
    outColor = vec4(ldr, 1.0); // sRGB swapchain encodes
}
