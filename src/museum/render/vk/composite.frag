#version 450
/* Final pass: scene + bloom, then the LVGL overlay alpha-composited on top.
 * This is the Vulkan twin of the GL composite shader. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_scene;
layout(set = 0, binding = 1) uniform sampler2D u_bloom;
layout(set = 0, binding = 2) uniform sampler2D u_overlay;
layout(set = 0, binding = 3) uniform Params {
    vec4 p;   /* x = bloom amount, y = exposure, z = fade, w = unused */
} u;

vec3 aces(vec3 c)
{
    const float a = 2.51, b = 0.03, cc = 2.43, d = 0.59, e = 0.14;
    return clamp((c * (a * c + b)) / (c * (cc * c + d) + e), 0.0, 1.0);
}

void main()
{
    vec3 c = texture(u_scene, v_uv).rgb + texture(u_bloom, v_uv).rgb * u.p.x;
    c = aces(c * u.p.y);
    c = pow(c, vec3(1.0 / 2.2));
    c *= u.p.z;
    vec4 ui = texture(u_overlay, v_uv);
    c = mix(c, ui.rgb, ui.a);
    o_color = vec4(c, 1.0);
}
