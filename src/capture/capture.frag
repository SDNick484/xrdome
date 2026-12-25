#version 330 core
// The capture's copy pass (src/capture/capture_gl.c): the window's pixels into
// xrdome's own texture, one to one. X lists rows from the top, the renderer's
// contract wants the bottom row first, so rows are flipped. A window's alpha is
// ignored: it is either undefined or means see-through on the desktop. The
// pointer's image goes over it in the same way, with its alpha.
uniform sampler2D u_src;
uniform ivec2 u_origin; // the picture's top left corner in u_src: inside a window's X
                        // border; above and left of a pointer's image
uniform int u_height;   // the picture's height
uniform bool u_alpha;   // the pointer
out vec4 o_color;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(u_src, u_origin + ivec2(p.x, u_height - 1 - p.y), 0);
    o_color = vec4(c.rgb, u_alpha ? c.a : 1.0);
}
