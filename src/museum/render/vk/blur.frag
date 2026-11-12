#version 450
/* Separable 9-tap gaussian; direction comes from the push constant. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(push_constant) uniform Push {
    vec2 dir;
} pc;

void main()
{
    const float w[5] = float[](0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
    vec3 sum = texture(u_src, v_uv).rgb * w[0];
    for (int i = 1; i < 5; ++i) {
        vec2 o = pc.dir * float(i);
        sum += texture(u_src, v_uv + o).rgb * w[i];
        sum += texture(u_src, v_uv - o).rgb * w[i];
    }
    o_color = vec4(sum, 1.0);
}
