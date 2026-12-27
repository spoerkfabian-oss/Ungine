#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Sprites: the picture as it is (unlit) or shaded like a rough surface that faces the viewer.
#include "bindless.glsl"
#include "sprite.glsl"
#include "fog.glsl"
#include "shading.glsl"

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) flat in uint inSprite;
layout(location = 3) in vec4 inCurrentClip;
layout(location = 4) in vec4 inPreviousClip;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outVelocity; // blended by coverage (alpha) over the opaque motion

void main()
{
    const SpriteInstance s = pc.sprites.s[inSprite];
    FrameData frame = pc.frame;
    const vec2 dx = dFdx(inUv) * s.cell.zw, dy = dFdy(inUv) * s.cell.zw; // before any discard
    vec2 cell = s.cell.xy, at = fract(inUv);
    if ((s.flags & ENGINE_SPRITE_TILES) != 0u) { // which tile is here
        const vec2 place = clamp(floor(inUv), vec2(0.0), vec2(ENGINE_TILE_CHUNK_SIZE - 1u));
        const uint index = (ENGINE_TILE_CHUNK_SIZE - 1u - uint(place.y)) * ENGINE_TILE_CHUNK_SIZE + uint(place.x); // rows from the bottom
        const uint word  = pc.tiles.t[uint(s.info.y) + index / 2u];
        const uint tile  = (index & 1u) != 0u ? word >> 16 : word & 0xffffu;
        if (tile == 0u)
            discard;
        const uint columns = uint(round(1.0 / s.cell.z));
        cell = vec2((tile - 1u) % columns, (tile - 1u) / columns) * s.cell.zw;
        if (cell.y > 1.0 - 0.5 * s.cell.w) // the image has fewer tiles
            discard;
        at = clamp(inUv - place, 0.0, 1.0);
    }
    // Inside the cell of the sheet, half a pixel away from its neighbors - of the mip level it is seen with,
    // which is not smaller than half a cell. The level is chosen here: with gradients an anisotropic sampler
    // takes several samples along the longer one, also from beyond the clamped position (the next tile).
    const bool  smoothed  = (s.flags & ENGINE_SPRITE_SMOOTH) != 0u;
    const vec2  size      = max(s.info.zw, vec2(1.0));
    const float footprint = max(max(length(dx * size), length(dy * size)), 1e-6); // pixels of the image
    const float largest   = max(0.5 * min(s.cell.z * size.x, s.cell.w * size.y), 1.0);
    const float lod       = smoothed ? log2(clamp(footprint, 1.0, largest)) : 0.0;
    const vec2  margin    = min(0.5 * exp2(ceil(lod)) / size, s.cell.zw * 0.5);
    const vec2  uv     = clamp(cell + at * s.cell.zw, cell + margin, cell + s.cell.zw - margin);
    const uint slot = frame.textureTable.slot[s.texture_];
    vec4 color;
    if (smoothed)
        color = textureLod(sampler2D(uTextures[nonuniformEXT(slot)], uSamplers[SAMPLER_LINEAR_CLAMP]), uv, lod);
    else
        color = textureLod(sampler2D(uTextures[nonuniformEXT(slot)], uSamplers[SAMPLER_NEAREST_CLAMP]), uv, 0.0);
    color *= s.color;
    if (color.a <= 0.002)
        discard;

    if ((s.flags & ENGINE_SPRITE_LIT) != 0u) {
        vec3 normal = normalize(cross(s.right, s.up));
        normal *= dot(normal, ToViewer(frame, inWorldPos)) < 0.0 ? -1.0 : 1.0;
        SurfaceSample surface;
        surface.worldPos   = inWorldPos;
        surface.geomNormal = normal;
        surface.N          = normal;
        surface.base       = clamp(color.rgb, 0.0, 1.0);
        surface.metallic   = 0.0;
        surface.roughness  = 1.0;
        surface.emissive   = vec3(0.0);
        surface.occlusion  = 1.0;
        color.rgb = ShadeSurface(frame, surface, false); // fog applied
    } else {
        color.rgb = ApplyFog(frame, color.rgb, gl_FragCoord.xy * frame.ssrParams.zw, inWorldPos);
    }
    outColor = color;
    const vec2 motion = (inCurrentClip.xy / inCurrentClip.w - inPreviousClip.xy / inPreviousClip.w) * vec2(0.5, -0.5);
    outVelocity = vec4(motion, 0.0, color.a);
}
