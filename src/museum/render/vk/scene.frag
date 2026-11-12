#version 450
/* Scene pass fragment shader: mirrors the GL backend's material model so the
 * two backends stay visually identical. */
layout(location = 0) in vec3 v_world;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec3 v_eye;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 1) uniform sampler2D u_tex;

layout(set = 0, binding = 2) uniform MaterialUBO {
    vec4 albedo;      /* rgb + opacity */
    vec4 emissive;    /* rgb */
    vec4 params;      /* x = roughness, y = glass, z = unlit, w = valpha */
    vec4 flags;       /* x = has_texture, y = additive, z = fog, w = exposure */
    vec4 light_dir[3];   /* xyz = direction towards light, w = intensity */
    vec4 light_col[3];
    vec4 spot_pos;       /* xyz + range */
    vec4 spot_dir;       /* xyz + intensity */
    vec4 spot_params;    /* x = inner cos, y = outer cos, z = opacity */
} m;

vec3 tonemap(vec3 c)
{
    /* ACES approximation (same curve as the GL composite). */
    const float a = 2.51, b = 0.03, cc = 2.43, d = 0.59, e = 0.14;
    return clamp((c * (a * c + b)) / (c * (cc * c + d) + e), 0.0, 1.0);
}

void main()
{
    vec4 tex = texture(u_tex, v_uv);
    vec3 base = m.albedo.rgb * (m.flags.x > 0.5 ? tex.rgb : vec3(1.0));
    float tex_a = (m.flags.x > 0.5) ? tex.a : 1.0;
    float alpha = m.albedo.a * tex_a * (m.params.w > 0.5 ? v_uv.x * v_uv.y : 1.0);
    if (alpha <= 0.002) discard;

    vec3 n = normalize(v_normal);
    vec3 v = normalize(v_eye - v_world);
    if (dot(n, v) < 0.0) n = -n;

    vec3 col = m.emissive.rgb;
    if (m.params.z < 0.5) {
        vec3 lit = vec3(0.0);
        for (int i = 0; i < 3; ++i) {
            vec3 l = normalize(m.light_dir[i].xyz);
            float ndl = max(dot(n, l), 0.0);
            lit += m.light_col[i].rgb * m.light_dir[i].w * (0.55 + 0.45 * ndl);
        }
        /* Overhead spot with inner/outer cone. */
        vec3 to_spot = m.spot_pos.xyz - v_world;
        float dist = length(to_spot);
        vec3 sl = to_spot / max(dist, 0.0001);
        float cone = smoothstep(m.spot_params.y, m.spot_params.x, dot(-sl, normalize(m.spot_dir.xyz)));
        float atten = clamp(1.0 - dist / max(m.spot_pos.w, 0.0001), 0.0, 1.0);
        lit += m.spot_dir.w * cone * atten;
        col += base * lit;
        /* Cheap specular for the glossy parts. */
        float gloss = 1.0 - m.params.x;
        vec3 h = normalize(normalize(m.light_dir[0].xyz) + v);
        col += vec3(pow(max(dot(n, h), 0.0), mix(8.0, 96.0, gloss)) * gloss * 0.6);
        if (m.params.y > 0.5) {
            float fres = pow(1.0 - max(dot(n, v), 0.0), 3.0);
            col += base * fres * 0.9;
            alpha = clamp(alpha + fres * 0.5, 0.0, 1.0);
        }
    } else {
        col += base;
    }

    /* Fog towards the header colour (matches the clear gradient). */
    if (m.flags.z > 0.0) {
        float d = clamp((length(v_eye - v_world) - 3.0) / 12.0, 0.0, 1.0);
        col = mix(col, vec3(0.086, 0.082, 0.14), d * m.flags.z * 0.75);
    }

    col *= m.flags.w;
    o_color = vec4(tonemap(col), alpha);
}
