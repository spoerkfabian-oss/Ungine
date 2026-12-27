#ifndef ENGINE_SPRITE_GLSL
#define ENGINE_SPRITE_GLSL
// Sprites (sprite.vert, sprite.frag). Mirrors GpuSprite and SpritePush (SpriteBatch.h / .cpp).
#include "frame.glsl"

struct SpriteInstance {
    vec3 corner;  // lower left
    uint texture_; // texture table entry
    vec3 right;
    uint flags;
    vec3 up;
    float padding;
    vec4 cell;   // of the image: left, top, width, height
    vec4 color;
    vec4 motion; // xyz: way since the last frame, w: repetitions in x
    vec4 info;   // x: repetitions in y, zw: pixels of the image
};

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer SpriteBuffer {
    SpriteInstance s[];
};

layout(push_constant) uniform SpritePush {
    FrameData    frame;
    SpriteBuffer sprites;
} pc;

#endif
