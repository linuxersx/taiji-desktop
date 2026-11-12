#version 450
/* Scene pass: one vertex stream (pos, normal, uv), push-constant model matrix. */
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;

layout(set = 0, binding = 0) uniform SceneUBO {
    mat4 view_proj;
    vec4 eye;        /* xyz = camera position */
} ubo;

layout(push_constant) uniform Push {
    mat4 model;   /* 64 bytes: the whole push range */
} pc;

layout(location = 0) out vec3 v_world;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec3 v_eye;

void main()
{
    vec4 w = pc.model * vec4(a_pos, 1.0);
    v_world = w.xyz;
    v_normal = mat3(pc.model) * a_normal;
    v_uv = a_uv;
    v_eye = ubo.eye.xyz;
    gl_Position = ubo.view_proj * w;
}
