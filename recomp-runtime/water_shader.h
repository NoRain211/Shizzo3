/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

/* Modern water, written once for HLSL, MSL and GLSL. Each presenter puts its
   language's macros and then kWaterShader after its uniforms, scene_color and
   scene_depth, and calls water_begin before the texture stages and water_shade
   after the alpha test. In the shared text a splat is written out in full and
   every float literal has a point: GLSL and MSL accept nothing shorter. */

static const char kWaterMacrosHlsl[] = R"(
#define mix lerp
#define fract frac
#define WATER(name) water_##name
#define WATER_ARGS
#define WATER_PASS
#define WATER_OUT out float
#define WATER_MUL(v, m) mul(v, m)
#define WATER_COLOR(uv) scene_color.SampleLevel(scene_sampler, uv, 0).rgb
#define WATER_DEPTH(p) (water_scene.y > 0.5 ? scene_depth_ms.Load(p, 0) : scene_depth.Load(int3(p, 0)))
#define WATER_UNROLL [unroll]
#define WATER_LOOP [loop]
)";

/* Metal has no global uniforms or textures, so every function takes them. */
static const char kWaterMacrosMsl[] = R"(
#define WATER(name) u.water_##name
#define WATER_ARGS , constant TransformUniforms &u, texture2d<float> scene_color, sampler scene_sampler, depth2d<float> scene_depth
#define WATER_PASS , u, scene_color, scene_sampler, scene_depth
#define WATER_OUT thread float &
#define WATER_MUL(v, m) ((m) * (v))
#define WATER_COLOR(uv) scene_color.sample(scene_sampler, uv, level(0.0)).rgb
#define WATER_DEPTH(p) scene_depth.read(uint2(p))
#define WATER_UNROLL
#define WATER_LOOP
)";

static const char kWaterMacrosGlsl[] = R"(
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define int2 ivec2
#define float4x4 mat4
#define atan2 atan
#define saturate(x) clamp(x, 0.0, 1.0)
#define WATER(name) u.water_##name
#define WATER_ARGS
#define WATER_PASS
#define WATER_OUT out float
#define WATER_MUL(v, m) ((m) * (v))
#define WATER_COLOR(uv) textureLod(scene_color, uv, 0.0).rgb
#define WATER_DEPTH(p) texelFetch(scene_depth, p, 0).r
#define WATER_UNROLL
#define WATER_LOOP
)";

static const char kWaterShader[] = R"(
// Eight travelling waves in world X/Z with sharp crests (exp(sin - 1)) and deep-water speeds (sqrt k); a
// current advects them and narrows their directions around it. A wave too fine for the pixel footprint fades
// out and its slope variance moves into the sun lobe's roughness, so distant water calms instead of
// shimmering. Returns the slope (xy), crest height 0..1 and the faded variance. Sizes, speeds and colors are
// tuned by eye.
float4 water_surface(float2 p, float t, float footprint, float2 flow, float k, float a) {
    float2 g = float2(0.0, 0.0);
    float h = 0.0, variance = 0.0, a0 = a;
    bool current = dot(flow, flow) > 0.0;
    float base = current ? atan2(flow.y, flow.x) : 0.0, spread = current ? 0.9 : 3.14159;
    WATER_UNROLL for (int i = 0; i < 8; ++i) {
        float angle = base + spread * sin(2.39996 * float(i) + 0.4);
        float2 d = float2(cos(angle), sin(angle));
        float fade = saturate(1.5 - k * footprint);
        float x = k * dot(d, p - flow * t) + 0.8 * sqrt(k) * t;
        float s = exp(sin(x) - 1.0);
        h += a * s * fade;
        g += (a * k * s * cos(x) * fade) * d;
        variance += 0.25 * a * a * k * k * (1.0 - fade * fade);
        k *= 1.31; a *= 0.72;
    }
    return float4(g, h / (3.6 * a0), variance);
}
// Dave Hoskins' tileable caustic.
float water_caustic(float2 xz, float t) {
    float2 p = fract(xz * 0.3) * 6.28318 - 250.0, i = p;
    float c = 1.0;
    WATER_UNROLL for (int n = 0; n < 4; ++n) {
        float tt = t * (1.0 - 3.5 / float(n + 1));
        i = p + float2(cos(tt - i.x) + sin(tt + i.y), sin(tt - i.y) + cos(tt + i.x));
        c += 1.0 / length(float2(p.x / (sin(i.x + tt) / 0.005), p.y / (cos(i.y + tt) / 0.005)));
    }
    c = 1.17 - pow(c / 4.0, 1.4);
    return saturate(pow(abs(c), 8.0));
}
float water_depth_at(float2 uv WATER_ARGS) {
    int2 size = int2(round(1.0 / WATER(flow).zw));
    int2 p = clamp(int2(uv * float2(size)), int2(0, 0), size - 1);
    return WATER_DEPTH(p);
}
float3 water_world_at(float2 uv, float d WATER_ARGS) {
    float4 w = WATER_MUL(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), WATER(inv_view_proj));
    return w.xyz / w.w;
}
float2 water_project(float3 p, WATER_OUT z WATER_ARGS) {
    float4 c = WATER_MUL(float4(p, 1.0), WATER(view_proj));
    z = c.w > 0.0 ? c.z / c.w : -1.0;
    return float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
}
// Marches a reflected ray through the scene copy's depth (screen-space reflections). strict drops a hit nearby
// that only passed behind something, such as a fighter's hair seen from below.
float3 water_trace(float3 p, float3 r, float2 pixel, bool strict, WATER_OUT hit WATER_ARGS) {
    hit = 0.0;
    float stride = 0.06, travelled = stride * fract(52.9829 * fract(dot(pixel, float2(0.06711, 0.00584))));
    float3 last = p;
    WATER_LOOP for (int i = 0; i < 24; ++i) {
        float3 q = p + r * travelled;
        float z;
        float2 uv = water_project(q, z WATER_PASS);
        if (min(uv.x, uv.y) < 0.0 || max(uv.x, uv.y) > 1.0 || z < 0.0 || z > 1.0) break;
        float scene = water_depth_at(uv WATER_PASS);
        float3 seen = water_world_at(uv, scene WATER_PASS);
        // The scene copy holds the bed under the water; a hit there is not a reflection.
        if (z > scene && seen.y > p.y - 0.02 && distance(seen, q) < 2.0 * stride + 0.05) {
            float3 a = last, b = q;
            WATER_UNROLL for (int j = 0; j < 4; ++j) {
                float3 m = 0.5 * (a + b);
                float mz;
                float2 muv = water_project(m, mz WATER_PASS);
                if (mz > water_depth_at(muv WATER_PASS)) b = m; else a = m;
            }
            uv = water_project(b, z WATER_PASS);
            float3 found = water_world_at(uv, water_depth_at(uv WATER_PASS) WATER_PASS);
            if (!strict || distance(found, b) < 0.05 + stride * stride) {
                float2 edge = saturate((0.5 - abs(uv - 0.5)) * 12.0);
                hit = edge.x * edge.y;
                return WATER_COLOR(uv);
            }
        }
        last = q; travelled += stride; stride *= 1.25;
    }
    return float3(0.0, 0.0, 0.0);
}

// The kinds of RecompD3dWater, in water_sun.w from 1: creek, film, shore, street, floor.
struct Water {
    float3 n, v, specular, scatter;
    float fresnel, crest;
};
// The rippled surface at world position p. tilt is the game's own ripple, from the mesh; fog is 1 near, 0 far.
Water water_begin(float3 p, float2 tilt, float footprint, float fog WATER_ARGS) {
    Water s;
    float kind = WATER(sun).w;
    bool creek = kind < 1.5, wet = kind > 3.5;
    float4 w = water_surface(p.xz, WATER(eye).w, footprint, WATER(flow).xy,
        creek ? 7.0 : wet ? 4.0 : 1.6, creek ? 0.03 : wet ? 0.002 : 0.05);
    w.xy -= tilt;
    s.n = normalize(float3(-w.x, 1.0, -w.y));
    s.v = normalize(WATER(eye).xyz - p);
    float3 hv = normalize(s.v + WATER(sun).xyz);
    float nv = max(dot(s.n, s.v), 0.001), nh = saturate(dot(s.n, hv));
    s.fresnel = 0.02 + 0.98 * pow(1.0 - nv, 5.0);
    float a2 = 0.002 + 2.0 * w.w, dn = nh * nh * (a2 - 1.0) + 1.0;
    float sun_fresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(s.v, hv)), 5.0);
    s.specular = WATER(sun_color).rgb * (4.0 * a2 / (3.14159 * dn * dn) * sun_fresnel *
        saturate(dot(s.n, WATER(sun).xyz)) / (4.0 * nv) * fog);
    float back = pow(saturate(dot(normalize(-s.v.xz + 0.0001), normalize(WATER(sun).xz + 0.0001))), 4.0);
    s.crest = saturate(w.z);
    s.scatter = WATER(sun_color).rgb * (s.crest * s.crest * (0.3 + 0.7 * back));
    return s;
}
// Where the creek's reflection texture is looked up: the game's texgen, off the rippled normal.
float2 water_mirror(Water s, float4x4 transform WATER_ARGS) {
    float3 r = WATER_MUL(float4(reflect(-s.v, s.n), 0.0), WATER(view)).xyz;
    return WATER_MUL(float4(r, 1.0), transform).xy;
}
// The finished water, premultiplied. shaded is the game's own color for this draw and coverage its vertex alpha.
float4 water_shade(Water s, float4 shaded, float coverage, float3 p, float2 pixel, float fog WATER_ARGS) {
    float kind = WATER(sun).w;
    bool scene = WATER(scene).x > 0.5;
    float3 r = reflect(-s.v, s.n), third = float3(0.333, 0.333, 0.333);
    // Steep ripple normals can bounce the view ray under the surface.
    r = normalize(float3(r.x, max(r.y, 0.02), r.z));
    float2 uv = pixel * WATER(flow).zw;
    float hit = 0.0;
    if (kind > 3.5) {
        // DOATEC HK's street and floor and ICE CAVE's ice are drawn already, blended over a mirrored scene, so
        // their alpha says where the puddles and the polish are. This lays over them what the trace finds, such as the
        // fighters, whom the game does not mirror.
        float puddle = saturate((1.0 - saturate(shaded.a)) * (kind < 4.5 ? 3.0 : 2.5));
        float grazing = pow(1.0 - saturate(s.v.y), 5.0);
        float3 traced = float3(0.0, 0.0, 0.0);
        // Starts clear of the ground, which the scene copy holds too.
        if (scene && fog > 0.02) traced = water_trace(p + float3(0.0, 0.03, 0.0), r, pixel, true, hit WATER_PASS);
        float mirror = puddle * (0.45 + 0.55 * grazing);
        if (kind > 4.5) mirror = 0.7 * mirror + 0.12 * (1.0 - puddle) * (0.05 + 0.95 * grazing);
        mirror *= hit * smoothstep(0.02, 0.12, fog);
        return float4(traced * mirror, mirror);
    }
    if (kind > 1.5) {
        // Without the scene copy the beach keeps the game's additive layer.
        if (!scene) return float4(shaded.rgb * shaded.a, 0.0);
        // The beach keeps the game's picture. What lies under the surface (the sand by day, the mirrored
        // rocks and sun at dusk) shows through, bent by the waves; the layer's own ripple texture goes on top.
        bool film = kind < 2.5;
        float cover = saturate(coverage * (film ? 3.0 : 4.0));
        float3 tilt = WATER_MUL(float4(s.n.x, 0.0, s.n.z, 0.0), WATER(view)).xyz;
        float2 bent = uv + float2(tilt.x, -tilt.y - 0.6 * tilt.z) * (film ? 0.06 : 0.3) * cover;
        float3 bed = water_world_at(bent, water_depth_at(bent WATER_PASS) WATER_PASS);
        if (bed.y > p.y + 0.02) { bent = uv; bed = water_world_at(uv, water_depth_at(uv WATER_PASS) WATER_PASS); }
        float3 color = WATER_COLOR(bent);
        float3 traced = water_trace(p, r, pixel, false, hit WATER_PASS);
        float light = dot(color, third), glint = 0.5 * light;
        if (film) {
            color *= 1.0 + 1.5 * water_caustic(bed.xz, WATER(eye).w) * WATER(sun_color).rgb;
            color *= exp(-float3(0.3, 0.06, 0.04) * (0.02 + 0.12 * cover) / max(s.v.y, 0.15));
            float3 sky = mix(WATER(sky).rgb, WATER(sky).rgb * float3(0.55, 0.7, 1.0), saturate(r.y));
            color = mix(color, mix(sky, traced, hit), min(s.fresnel, 0.14));
            glint = 0.4;
        } else {
            // The mirrored scene is already a reflection: only what it lacks, such as the fighters, is added
            // where it is dark.
            color = mix(color, traced, hit * clamp(s.fresnel, 0.1, 0.6) * saturate(1.0 - light));
        }
        color += min(s.specular, float3(0.8, 0.8, 0.8)) * glint;
        return float4(color * cover + shaded.rgb * shaded.a, cover);
    }
    float cover = saturate(shaded.a);
    float3 mirror = shaded.rgb * 0.9;
    float3 body = dot(WATER(sky).rgb, third) * float3(0.02, 0.05, 0.04);
    float3 under = body;
    float depth = 10.0, opacity = 0.5 + 0.5 * s.fresnel;
    if (scene) {
        float3 bed = water_world_at(uv, water_depth_at(uv WATER_PASS) WATER_PASS);
        depth = p.y - bed.y;
        float2 bent = uv + s.n.xz * 0.03 * saturate(depth);
        float3 bent_bed = water_world_at(bent, water_depth_at(bent WATER_PASS) WATER_PASS);
        if (bent_bed.y > p.y) { bent = uv; bent_bed = bed; }
        float3 bed_color = WATER_COLOR(bent);
        float3 through = exp(-float3(1.2, 0.55, 0.7) * distance(bent_bed, p));
        under = bed_color * through + body * (1.0 - through);
        float3 traced = water_trace(p, r, pixel, false, hit WATER_PASS);
        mirror = mix(mirror, traced, hit);
        opacity = 1.0;
    }
    // Still water seen from a fighting-game camera reflects more than a rippled Schlick term gives; the
    // floor stands in for the calmer surface between waves.
    float reflectance = max(s.fresnel, 0.55);
    float3 color = mix(under + body * s.scatter * 3.0, mirror, reflectance) + s.specular;
    float foam = saturate(1.0 - depth / 0.06) * saturate(0.4 + s.crest);
    color = mix(color, float3(1.1, 1.1, 1.1) * dot(WATER(sky).rgb, third) + 0.2 * WATER(sun_color).rgb, 0.8 * foam);
    float alpha = cover * max(opacity * saturate(depth / 0.02), 0.8 * foam);
    return float4(color * alpha, alpha);
}
)";
