#version 460
#extension GL_EXT_buffer_reference : require
// A custom material seen flat on a square, 2 x 2 pixels for its whole texture: its average color for
// bounced light (GiRenderer). Runs with the material's own lit fragment shader.
#include "frame.glsl"

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer GiCardBuffer { uvec2 c[]; }; // draw record, cell

layout(push_constant) uniform GiCardPush {
    FrameData    frame; // aoInfo.z chooses what the fragment shader gives (shading.glsl)
    GiCardBuffer cards;
    uint         offset; // 0: color + glow, 1: glow (the cell to the right)
    uint         size;   // image, texels per side
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec4 outTangent;
layout(location = 4) flat out uint outMaterial;
layout(location = 5) flat out uint outEntity;
layout(location = 6) flat out uint outLodFade;
layout(location = 7) out vec4 outCurrentClip;
layout(location = 8) out vec4 outPreviousClip;
layout(location = 9) flat out vec3 outObjectPosition;

void main()
{
    const uvec2       card = pc.cards.c[gl_InstanceIndex];
    const GpuDraw     draw = pc.frame.draws.d[card.x];
    const GpuInstance inst = pc.frame.instances.i[draw.instance];
    const vec2 corners[6]  = vec2[](vec2(0.0), vec2(1.0, 0.0), vec2(1.0), vec2(0.0), vec2(1.0), vec2(0.0, 1.0));
    const vec2 uv          = corners[gl_VertexIndex];
    const uint perRow      = pc.size / 4u;
    const vec2 texel       = vec2((card.y % perRow) * 4u + pc.offset * 2u, (card.y / perRow) * 2u) + uv * 2.0;
    gl_Position       = vec4(texel / float(pc.size) * 2.0 - 1.0, 0.0, 1.0);
    outObjectPosition = inst.model[3].xyz;
    outWorldPos       = inst.model[3].xyz + vec3(uv.x, 0.0, uv.y);
    outNormal         = vec3(0.0, 1.0, 0.0);
    outTangent        = vec4(1.0, 0.0, 0.0, 1.0);
    outUV             = uv;
    outMaterial       = draw.params;
    outEntity         = 0u;
    outLodFade        = 0u;
    outCurrentClip = outPreviousClip = gl_Position;
}
