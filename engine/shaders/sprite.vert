#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_nonuniform_qualifier : require
// Sprites: one quad per instance (6 vertices).
#include "sprite.glsl"

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outUv; // repetitions, from the upper left corner
layout(location = 2) flat out uint outSprite;
layout(location = 3) out vec4 outCurrentClip; // motion vectors (without jitter)
layout(location = 4) out vec4 outPreviousClip;

void main()
{
    const vec2 corners[6] = vec2[](vec2(0, 0), vec2(1, 0), vec2(1, 1), vec2(0, 0), vec2(1, 1), vec2(0, 1));
    const vec2 c = corners[gl_VertexIndex % 6];
    const SpriteInstance s = pc.sprites.s[gl_InstanceIndex];

    // The chunks of a tile map share its corner: their common edges are the same points, without gaps.
    const vec2 at   = (s.flags & ENGINE_SPRITE_TILES) != 0u ? c + s.cell.xy : c;
    outWorldPos     = s.corner + s.right * at.x + s.up * at.y;
    outUv           = vec2(c.x, 1.0 - c.y) * vec2(s.motion.w, s.info.x);
    outSprite       = gl_InstanceIndex;
    gl_Position     = pc.frame.viewProj * vec4(outWorldPos, 1.0);
    outCurrentClip  = pc.frame.unjitteredViewProj * vec4(outWorldPos, 1.0);
    outPreviousClip = pc.frame.prevViewProj * vec4(outWorldPos - s.motion.xyz, 1.0);
}
