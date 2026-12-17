#ifndef ENGINE_SHADOW_GLSL
#define ENGINE_SHADOW_GLSL
// Cascaded shadow map lookup. Requires bindless.glsl + frame.glsl.

const vec2 kPoisson16[16] = vec2[](
    vec2(-0.94201624, -0.39906216), vec2(0.94558609, -0.76890725), vec2(-0.09418410, -0.92938870),
    vec2(0.34495938, 0.29387760),   vec2(-0.91588581, 0.45771432),  vec2(-0.81544232, -0.87912464),
    vec2(-0.38277543, 0.27676845),  vec2(0.97484398, 0.75648379),   vec2(0.44323325, -0.97511554),
    vec2(0.53742981, -0.47373420),  vec2(-0.26496911, -0.41893023), vec2(0.79197514, 0.19090188),
    vec2(-0.24188840, 0.99706507),  vec2(-0.81409955, 0.91437590),  vec2(0.19984126, 0.78641367),
    vec2(0.14383161, -0.14100790));

// Per-pixel rotation of the Poisson disk (Jimenez 2014): turns banding into fine noise.
float InterleavedGradientNoise(vec2 pixel)
{
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

const vec2 kNoClampLo = vec2(-1e6);
const vec2 kNoClampHi = vec2(1e6);

// PCSS blocker search (Fernando 2005): average reverse-Z depth of the occluders (depth > receiver)
// among 16 rotated taps within `radius` (UV). Returns 0 when nothing occludes the receiver.
float ShadowBlockerDepth(uint map, vec2 center, float receiverDepth, float radius, mat2 rot, vec2 lo, vec2 hi)
{
    float sum   = 0.0;
    float count = 0.0;
    for (int i = 0; i < 16; ++i) {
        const vec2  uv    = clamp(center + rot * kPoisson16[i] * radius, lo, hi);
        const float depth = textureLod(sampler2D(uTextures[nonuniformEXT(map)], uSamplers[SAMPLER_NEAREST_CLAMP]), uv, 0.0).r;
        if (depth > receiverDepth) {
            sum += depth;
            count += 1.0;
        }
    }
    return count > 0.0 ? sum / count : 0.0;
}

// 16 rotated Poisson taps, each a 2x2 hardware comparison, inside [lo, hi]. 1 = lit.
float ShadowPcf(uint map, vec3 coord, float radius, mat2 rot, vec2 lo, vec2 hi)
{
    float lit = 0.0;
    for (int i = 0; i < 16; ++i) {
        const vec2 uv = clamp(coord.xy + rot * kPoisson16[i] * radius, lo, hi);
        lit += texture(sampler2DShadow(uTextures[nonuniformEXT(map)], uSamplers[SAMPLER_SHADOW]), vec3(uv, coord.z));
    }
    return lit / 16.0;
}

float SampleCascade(FrameData frame, uint cascade, vec3 worldPos, vec3 normal, float rotation)
{
    // Normal offset: move the receiver out of the surface by a few texels of this cascade.
    const vec3 offsetPos = worldPos + normal * (frame.shadowParams.y * frame.cascadeTexel[cascade]);
    const vec4 clip      = frame.cascadeViewProj[cascade] * vec4(offsetPos, 1.0);
    const vec3 coord     = vec3(clip.xy * 0.5 + 0.5, clip.z); // orthographic: w == 1

    const float texel  = 1.0 / float(frame.shadowInfo.x);
    const mat2  rot    = mat2(cos(rotation), sin(rotation), -sin(rotation), cos(rotation));
    const uint  map    = frame.shadowMaps[cascade];
    float       radius = frame.shadowParams.z;
    if (frame.softShadow.x > 0.0) {
        // Contact hardening: the penumbra grows with the receiver's distance to its blockers
        // (orthographic: depth difference x depth range x 2 tan(sun angle / 2)), in texels.
        const float maxRadius = frame.softShadow.y;
        const float blocker   = ShadowBlockerDepth(map, coord.xy, coord.z, maxRadius * texel, rot, kNoClampLo, kNoClampHi);
        if (blocker <= 0.0)
            return 1.0;
        const float penumbra = (blocker - coord.z) * frame.cascadeDepth[cascade] * frame.softShadow.x;
        radius               = clamp(penumbra / frame.cascadeTexel[cascade], frame.shadowParams.z, maxRadius);
    }
    return ShadowPcf(map, coord, radius * texel, rot, kNoClampLo, kNoClampHi); // the border sampler lights outside
}

// viewDepth: positive distance along the camera's view axis. Blends into the next cascade near
// each split and fades out at the end of the last one.
float SunShadow(FrameData frame, vec3 worldPos, vec3 normal, float viewDepth, vec2 pixel, out uint cascadeOut)
{
    cascadeOut = 0xFFFFFFFFu;
    const uint count = uint(frame.shadowParams.x);
    if (count == 0u)
        return 1.0;

    uint cascade = 0u;
    while (cascade < count && viewDepth > frame.cascadeSplits[cascade])
        ++cascade;
    if (cascade == count)
        return 1.0; // beyond the shadow distance
    cascadeOut = cascade;

    const float rotation = 6.2831853 * InterleavedGradientNoise(pixel);
    float       shadow   = SampleCascade(frame, cascade, worldPos, normal, rotation);

    const float sliceStart = cascade == 0u ? 0.0 : frame.cascadeSplits[cascade - 1u];
    const float sliceEnd   = frame.cascadeSplits[cascade];
    const float blendStart = sliceEnd - (sliceEnd - sliceStart) * frame.shadowParams.w;
    if (viewDepth > blendStart) {
        const float t    = smoothstep(blendStart, sliceEnd, viewDepth);
        const float next = cascade + 1u < count ? SampleCascade(frame, cascade + 1u, worldPos, normal, rotation) : 1.0;
        shadow           = mix(shadow, next, t);
    }
    return shadow;
}

// Local light shadow from the atlas: the light's view (point lights: the cube face of the major
// axis), normal offset scaled with the texel size at this distance, 16 rotated Poisson taps kept
// inside the tile. 1 = lit.
// Shadow view of a light for the offset d = position - light (point lights: cube face of the
// major axis) and the distance along that view's axis.
uint LocalShadowView(GpuLight light, vec3 d, out float axisDistance)
{
    uint index = light.shadow;
    if (light.type == LIGHT_POINT) {
        const vec3 a = abs(d);
        if (a.x >= a.y && a.x >= a.z) {
            index += d.x > 0.0 ? 0u : 1u;
            axisDistance = a.x;
        } else if (a.y >= a.z) {
            index += d.y > 0.0 ? 2u : 3u;
            axisDistance = a.y;
        } else {
            index += d.z > 0.0 ? 4u : 5u;
            axisDistance = a.z;
        }
    } else {
        axisDistance = dot(d, light.direction);
    }
    return index;
}

float LocalShadow(FrameData frame, GpuLight light, vec3 worldPos, vec3 normal, vec2 pixel)
{
    float      axisDistance;
    const uint index = LocalShadowView(light, worldPos - light.position, axisDistance);

    ShadowViewBuffer    views = frame.shadowViews;
    const GpuShadowView view  = views.v[index];
    const vec3 offsetPos = worldPos + normal * (frame.localShadowParams.x * view.params.x * max(axisDistance, 0.0));
    const vec4 clip      = view.viewProj * vec4(offsetPos, 1.0);
    if (clip.w <= 0.0)
        return 1.0;
    const vec3 ndc = clip.xyz / clip.w;
    const vec2 uv  = ndc.xy * 0.5 + 0.5; // shadow views are rendered without the Y flip
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0;

    const float texel    = 1.0 / float(frame.localShadowInfo.y);
    const vec2  lo       = view.rect.xy + 0.5 * texel;
    const vec2  hi       = view.rect.xy + view.rect.zw - 0.5 * texel;
    const vec2  center   = view.rect.xy + uv * view.rect.zw;
    const float rotation = 6.2831853 * InterleavedGradientNoise(pixel);
    const mat2  rot      = mat2(cos(rotation), sin(rotation), -sin(rotation), cos(rotation));
    const uint  map      = frame.localShadowInfo.x;
    float       radius   = frame.localShadowParams.y;
    if (view.params.y > 0.0 && ndc.z > 0.0) {
        // Contact hardening: penumbra = source radius x (receiver - blocker) / blocker distance,
        // converted to texels at the receiver (reverse-Z, infinite far: distance = near / depth).
        const float maxRadius = frame.softShadow.z;
        const float blocker   = ShadowBlockerDepth(map, center, ndc.z, maxRadius * texel, rot, lo, hi);
        if (blocker <= 0.0)
            return 1.0;
        const float receiverDist = view.params.z / ndc.z;
        const float blockerDist  = view.params.z / blocker;
        const float penumbra     = view.params.y * (receiverDist - blockerDist) / blockerDist;
        radius = clamp(penumbra / (view.params.x * receiverDist), frame.localShadowParams.y, maxRadius);
    }
    return ShadowPcf(map, vec3(center, ndc.z), radius * texel, rot, lo, hi);
}

// Single hardware-PCF taps for the volumetric fog (explicit LOD: compute; the froxel grid and its
// history average the noise). 1 = lit.
float SunShadowVolume(FrameData frame, vec3 worldPos, float viewDepth)
{
    const uint count   = uint(frame.shadowParams.x);
    uint       cascade = 0u;
    while (cascade < count && viewDepth > frame.cascadeSplits[cascade])
        ++cascade;
    if (cascade >= count)
        return 1.0;
    const vec4 clip = frame.cascadeViewProj[cascade] * vec4(worldPos, 1.0);
    return textureLod(sampler2DShadow(uTextures[nonuniformEXT(frame.shadowMaps[cascade])], uSamplers[SAMPLER_SHADOW]),
                      vec3(clip.xy * 0.5 + 0.5, clip.z), 0.0);
}

float LocalShadowVolume(FrameData frame, GpuLight light, vec3 worldPos)
{
    float               axisDistance;
    ShadowViewBuffer    views = frame.shadowViews;
    const GpuShadowView view  = views.v[LocalShadowView(light, worldPos - light.position, axisDistance)];
    const vec4          clip  = view.viewProj * vec4(worldPos, 1.0);
    if (clip.w <= 0.0)
        return 1.0;
    const vec3 ndc = clip.xyz / clip.w;
    const vec2 uv  = ndc.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0;
    return textureLod(sampler2DShadow(uTextures[nonuniformEXT(frame.localShadowInfo.x)], uSamplers[SAMPLER_SHADOW]),
                      vec3(view.rect.xy + uv * view.rect.zw, ndc.z), 0.0);
}

#endif
