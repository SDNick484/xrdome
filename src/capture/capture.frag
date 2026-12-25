#version 330 core
// The capture's copy pass (src/capture/capture_gl.c): the window's pixels into
// xrdome's own texture, one to one. X lists rows from the top, the renderer's
// contract wants the bottom row first, so rows are flipped. Alpha is ignored:
// a window's is either undefined or means see-through on the desktop.
uniform sampler2D u_src;
uniform ivec2 u_origin; // the contents' top left corner in u_src (inside an X border)
uniform int u_height;   // the contents' height
out vec4 o_color;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    o_color = vec4(texelFetch(u_src, u_origin + ivec2(p.x, u_height - 1 - p.y), 0).rgb, 1.0);
}
