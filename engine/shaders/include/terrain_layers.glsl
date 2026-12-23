#ifndef ENGINE_TERRAIN_LAYERS_GLSL
#define ENGINE_TERRAIN_LAYERS_GLSL
// The terrain's painted layers: splat weights and their mix (triplanar on steep slopes). Requires
// terrain.glsl.

struct TerrainLayerMix {
    vec3  base;
    vec3  normal; // world
    float metallic;
    float roughness;
    float occlusion;
};

// Splat weights (two RGBA8 maps), normalized; 0 beyond the last layer.
void TerrainWeights(TerrainBuffer t, vec2 local, out float w[8])
{
    const vec2 uv = local / t.origin.w;
    const vec4 s0 = textureLod(sampler2D(uTextures[nonuniformEXT(t.textures.y)], uSamplers[SAMPLER_LINEAR_CLAMP]), uv, 0.0);
    const vec4 s1 = textureLod(sampler2D(uTextures[nonuniformEXT(t.textures.z)], uSamplers[SAMPLER_LINEAR_CLAMP]), uv, 0.0);
    const float splat[8] = float[](s0.x, s0.y, s0.z, s0.w, s1.x, s1.y, s1.z, s1.w);
    float total = 0.0;
    for (uint i = 0u; i < 8u; ++i) {
        w[i] = i < t.info.x ? splat[i] : 0.0;
        total += w[i];
    }
    if (total < 1e-4) {
        w[0]  = 1.0;
        total = 1.0;
    }
    for (uint i = 0u; i < 8u; ++i)
        w[i] /= total;
}

// The layers' constants only, without their textures (depth prepass).
TerrainLayerMix TerrainMixConstants(TerrainBuffer t, vec3 geom, float w[8])
{
    TerrainLayerMix m = TerrainLayerMix(vec3(0.0), geom, 0.0, 0.0, 1.0);
    for (uint i = 0u; i < t.info.x; ++i) {
        m.base      += w[i] * t.layers[i].tint.rgb;
        m.metallic  += w[i] * t.layers[i].material.y;
        m.roughness += w[i] * t.layers[i].material.x;
    }
    return m;
}

// Tangent-space normal sample -> world, for a projection with axes a (u), b (v), n (normal).
vec3 ProjectedNormal(uint entry, vec2 uv, float strength, vec3 a, vec3 b, vec3 n)
{
    if (entry == TERRAIN_NO_TEXTURE)
        return n;
    vec2 xy = TerrainSample(entry, uv).xy * 2.0 - 1.0; // BC5: z reconstructed
    xy *= strength;
    const float z = sqrt(max(1.0 - dot(xy, xy), 0.0));
    return normalize(a * xy.x + b * xy.y + n * z);
}

TerrainLayerMix TerrainMix(TerrainBuffer t, vec3 p, vec3 geom, float w[8])
{
    // Triplanar on steep ground: side projections fade in below cos(triplanar start).
    const float side    = 1.0 - smoothstep(t.params.w - 0.15, t.params.w, geom.y);
    vec3        tri     = pow(abs(geom), vec3(4.0));
    tri                /= max(tri.x + tri.y + tri.z, 1e-4);
    const vec3  axes    = side > 0.0 ? mix(vec3(0.0, 1.0, 0.0), tri, side) : vec3(0.0, 1.0, 0.0);

    TerrainLayerMix m = TerrainLayerMix(vec3(0.0), vec3(0.0), 0.0, 0.0, 0.0);
    for (uint i = 0u; i < t.info.x; ++i) {
        const float wi = w[i];
        if (wi < 0.003)
            continue;
        const GpuTerrainLayer layer = t.layers[i];
        const float           scale = layer.tint.w;
        // Projections: top (x, z), side X (z, y), side Z (x, y).
        const vec2 uvs[3] = vec2[](p.xz * scale, p.zy * scale, p.xy * scale);
        vec4       albedo = vec4(0.0), orm = vec4(0.0);
        vec3       n      = vec3(0.0);
        for (int k = 0; k < 3; ++k) {
            const float pw = k == 0 ? axes.y : (k == 1 ? axes.x : axes.z);
            if (pw < 0.01)
                continue;
            const vec2 uv = uvs[k];
            albedo += pw * (layer.textures.x != TERRAIN_NO_TEXTURE ? TerrainSample(layer.textures.x, uv) : vec4(1.0));
            orm    += pw * (layer.textures.z != TERRAIN_NO_TEXTURE ? TerrainSample(layer.textures.z, uv) : vec4(1.0));
            const float sgn = k == 0 ? sign(geom.y) : (k == 1 ? sign(geom.x) : sign(geom.z));
            const vec3  an  = k == 0 ? vec3(0.0, sgn, 0.0) : (k == 1 ? vec3(sgn, 0.0, 0.0) : vec3(0.0, 0.0, sgn));
            const vec3  aa  = k == 0 ? vec3(1.0, 0.0, 0.0) : (k == 1 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0));
            const vec3  ab  = k == 0 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
            n += pw * ProjectedNormal(layer.textures.y, uv, layer.material.z, aa, ab, an);
        }
        m.base += wi * albedo.rgb * layer.tint.rgb;
        // Detail normals bend the height-field normal: the top projection was built around +Y.
        m.normal    += wi * (n + (geom - vec3(0.0, 1.0, 0.0)) * axes.y);
        m.roughness += wi * layer.material.x * orm.g;
        m.metallic  += wi * layer.material.y * orm.b;
        m.occlusion += wi * orm.r;
    }
    m.normal = normalize(dot(m.normal, m.normal) > 1e-6 ? m.normal : geom);
    return m;
}

#endif
