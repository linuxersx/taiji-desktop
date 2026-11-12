#version 450
/* Bloom bright pass: keep what is above the threshold, half resolution. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_scene;
layout(set = 0, binding = 1) uniform Params {
    vec4 p;   /* x = threshold, y = texel w, z = texel h, w = unused */
} u;

void main()
{
    vec3 c = texture(u_scene, v_uv).rgb;
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float k = max(l - u.p.x, 0.0) / max(l, 0.0001);
    o_color = vec4(c * k, 1.0);
}
