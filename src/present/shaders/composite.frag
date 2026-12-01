#version 450
/* 2D UI composite: upload the LVGL overlay and draw the flowing focus frame.
 * There is no 3D scene any more. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 0, binding = 0) uniform sampler2D u_overlay;
layout(set = 0, binding = 1) uniform Params {
    vec4 p;       /* x = fade */
    vec4 focus;   /* x,y,w,h of the focus rect (pixels, top-left origin) */
    vec4 focus2;  /* x = on, y = phase, z = radius, w = unused */
    vec4 view;    /* x,y = screen size in pixels */
} u;

vec3 hsv2rgb(vec3 c)
{
    vec3 p = abs(fract(c.xxx + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

void main()
{
    vec4 ui = texture(u_overlay, v_uv);
    vec3 c = ui.rgb * ui.a;

    if (u.focus2.x > 0.5) {
        vec2 size = u.view.xy;
        vec2 p = vec2(v_uv.x * size.x, v_uv.y * size.y);
        float inset = 3.0;
        vec2 ctr = u.focus.xy + u.focus.zw * 0.5;
        vec2 half_sz = max(u.focus.zw * 0.5 - vec2(inset), vec2(1.0));
        float radius = min(u.focus2.z - inset + 1.0, min(half_sz.x, half_sz.y));
        float half_w = 2.4;
        float cov = 0.0;
        for (int sy = 0; sy < 2; sy++) {
            for (int sx = 0; sx < 2; sx++) {
                vec2 q = abs(p + vec2(float(sx), float(sy)) * 0.5 - 0.25 - ctr) -
                         half_sz + vec2(radius);
                float sd = length(max(q, vec2(0.0))) +
                           min(max(q.x, q.y), 0.0) - radius;
                cov += 1.0 - smoothstep(half_w - 0.5, half_w + 0.5, abs(sd));
            }
        }
        float band = cov * 0.25;
        if (band > 0.001) {
            float ang = atan(p.y - ctr.y, p.x - ctr.x);
            float hue = fract(ang / 6.2831853 + u.focus2.y);
            c = mix(c, hsv2rgb(vec3(hue, 0.9, 1.0)), band * 0.97);
        }
    }
    o_color = vec4(c * u.p.x, 1.0);
}
