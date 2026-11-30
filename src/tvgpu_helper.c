/*
 * tvgpu-helper: deinterlaces and scales standard-definition pictures on the TV's graphics chip.
 *
 * The TV's graphics library (libmali.so) exists only for 32-bit programs, while the converter that
 * needs this work done is a 64-bit program (its 64-bit encoder is the only one fast enough for
 * 1920x1080 at 50 pictures a second). So the graphics work lives here, in a small 32-bit program that
 * the converter's "tvgpu" filter starts. The two share a piece of memory (a file in /dev/shm):
 *
 *     [ input frame: Y, U, V planes, in_w x in_h, 4:2:0, no padding ]
 *     [ output pictures 0 and 1: Y, U, V planes each, out_w x out_h, 4:2:0, no padding ]
 *     [ output pictures 2 and 3 ]
 *
 * For each frame the filter fills the input, writes two numbers here on standard input (which field
 * makes the first picture and which the second: 0 top, 1 bottom, -1 the frame is not interlaced), and
 * later reads one byte from standard output, by which time both output pictures are in place. Frames
 * use the two pairs of output pictures in turn (first frame: 0 and 1; second: 2 and 3; third: 0 and 1),
 * so the filter can hand over the next frame before it has collected the previous one's pictures.
 *
 * For every picture:
 *   pass 1  deinterlace at the picture's own size. Lines of the field being shown are used as they
 *           are; a missing line is taken from the other field where nothing moved since the previous
 *           frame, and interpolated from the field's own lines where something did.
 *   pass 2  scale the height with a Catmull-Rom (bicubic) kernel, optionally sharpened.
 *   pass 3  scale the width the same way and pack as planar 4:2:0, four samples to an RGBA pixel, so
 *           that reading back is small and each packed row is exactly one row of a plane.
 * Nothing is shown on screen: the drawing goes to an off-screen surface (EGL pbuffer). libmali.so is
 * loaded at run time, so no OpenGL headers or libraries are needed to build.
 *
 * Usage: tvgpu-helper <in_w> <in_h> <out_w> <out_h> <sharpening 0..1> <shared file> [display]
 *        tvgpu-helper hw <out_w> <out_h> [<in_w> <in_h> [h264|mpeg2]]
 *                                            (decoded by the TV's hardware decoder, shown directly;
 *                                             compressed pictures on TVGPU_VIDEO_FD, sound on TVGPU_AUDIO_FD;
 *                                             the source is taken to be 1920x1080 H.264 unless given)
 *        tvgpu-helper unmute     (repair: take a left-over mute off the TV's video window)
 * Build: tools/tvcc -O2 -o build/tools/tvgpu-helper src/tvgpu_helper.c -ldl
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>

#define FN(ret, name, args) static ret (*name) args
FN(void *, eglGetDisplay, (void *));
FN(unsigned, eglInitialize, (void *, int *, int *));
FN(unsigned, eglBindAPI, (unsigned));
FN(unsigned, eglChooseConfig, (void *, const int *, void **, int, int *));
FN(void *, eglCreatePbufferSurface, (void *, void *, const int *));
FN(void *, eglCreateContext, (void *, void *, void *, const int *));
FN(unsigned, eglMakeCurrent, (void *, void *, void *, void *));
FN(unsigned, glGetError, (void));
FN(void, glGenTextures, (int, unsigned *));
FN(void, glBindTexture, (unsigned, unsigned));
FN(void, glActiveTexture, (unsigned));
FN(void, glTexParameteri, (unsigned, unsigned, int));
FN(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
FN(void, glTexSubImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
FN(void, glPixelStorei, (unsigned, int));
FN(void, glGenFramebuffers, (int, unsigned *));
FN(void, glBindFramebuffer, (unsigned, unsigned));
FN(void, glFramebufferTexture2D, (unsigned, unsigned, unsigned, unsigned, int));
FN(unsigned, glCheckFramebufferStatus, (unsigned));
FN(void, glViewport, (int, int, int, int));
FN(unsigned, glCreateShader, (unsigned));
FN(void, glShaderSource, (unsigned, int, const char **, const int *));
FN(void, glCompileShader, (unsigned));
FN(void, glGetShaderiv, (unsigned, unsigned, int *));
FN(void, glGetShaderInfoLog, (unsigned, int, int *, char *));
FN(unsigned, glCreateProgram, (void));
FN(void, glAttachShader, (unsigned, unsigned));
FN(void, glBindAttribLocation, (unsigned, unsigned, const char *));
FN(void, glLinkProgram, (unsigned));
FN(void, glGetProgramiv, (unsigned, unsigned, int *));
FN(void, glUseProgram, (unsigned));
FN(int, glGetUniformLocation, (unsigned, const char *));
FN(void, glUniform1i, (int, int));
FN(void, glUniform1f, (int, float));
FN(void, glUniform2f, (int, float, float));
FN(void, glEnableVertexAttribArray, (unsigned));
FN(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void *));
FN(void, glDrawArrays, (unsigned, int, int));
FN(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void *));
/* optional: for drawing straight into the display memory */
FN(void *, eglCreateImageKHR, (void *, void *, unsigned, void *, const int *));
FN(void, glEGLImageTargetTexture2DOES, (unsigned, void *));
FN(void, glFinish, (void));

static void *mali;
static int missing;
#define SYM(name) do { *(void **)&name = dlsym(mali, #name); if (!name) { fprintf(stderr, "tvgpu-helper: missing %s\n", #name); missing = 1; } } while (0)

static const char tvgpu_vs[] =
    "#version 300 es\n"
    "in vec2 a_pos;\n"
    "out vec2 v_uv;\n"
    "void main() { v_uv = a_pos * 0.5 + 0.5; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

/* pass 1: one field of the frame to a full picture at the frame's own size. r = Y, g = U, b = V.
 * u_field: 0 = the top field's picture, 1 = the bottom field's, -1 = the frame is not interlaced. */
static const char tvgpu_fs_deint[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_y, u_yp, u_u, u_v;\n"
    "uniform vec2 u_size;\n"
    "uniform float u_field, u_have_prev, u_edge, u_strict, u_film;\n"
    "out vec4 o;\n"
    "float Y(sampler2D t, int x, int y) { return texelFetch(t, ivec2(clamp(x, 0, int(u_size.x) - 1), clamp(y, 0, int(u_size.y) - 1)), 0).r; }\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  int H = int(u_size.y);\n"
    "  float y = Y(u_y, p.x, p.y);\n"
    "  float cx = (float(p.x) + 0.5) / u_size.x;\n"
    "  float cy;\n"
    "  if (u_field < 0.0) {\n"
    "    cy = (float(p.y) + 0.5) / u_size.y;\n"
    "  } else {\n"
    "    int f = int(u_field);\n"
    "    if ((p.y & 1) != f) {\n"                    /* a line this field does not have */
    "      float a = Y(u_y, p.x, p.y - 1), b = Y(u_y, p.x, p.y + 1);\n"
    "      float a2 = Y(u_y, p.x, p.y - 3), b2 = Y(u_y, p.x, p.y + 3);\n"
    "      float made = clamp((9.0 * (a + b) - (a2 + b2)) / 16.0, min(a, b) - 0.02, max(a, b) + 0.02);\n"
    /* along a slanted edge the lines above and below match best a little to the side: take the made-up
       point along that slant when it matches clearly better than straight up and down */
    "      if (u_edge > 0.5) {\n"
    "        float s0 = abs(Y(u_y, p.x - 1, p.y - 1) - Y(u_y, p.x - 1, p.y + 1)) + abs(a - b)\n"
    "                 + abs(Y(u_y, p.x + 1, p.y - 1) - Y(u_y, p.x + 1, p.y + 1));\n"
    "        float best = s0 * 0.6;\n"
    "        for (int d = -2; d <= 2; d++) {\n"
    "          if (d == 0) continue;\n"
    "          float s = abs(Y(u_y, p.x + d - 1, p.y - 1) - Y(u_y, p.x - d - 1, p.y + 1))\n"
    "                  + abs(Y(u_y, p.x + d, p.y - 1) - Y(u_y, p.x - d, p.y + 1))\n"
    "                  + abs(Y(u_y, p.x + d + 1, p.y - 1) - Y(u_y, p.x - d + 1, p.y + 1)) + 0.012 * abs(float(d));\n"
    "          if (s < best) {\n"
    "            best = s;\n"
    "            made = clamp(0.5 * (Y(u_y, p.x + d, p.y - 1) + Y(u_y, p.x - d, p.y + 1)), min(a, b) - 0.02, max(a, b) + 0.02);\n"
    "          }\n"
    "        }\n"
    "      }\n"
    "      float moved = 1.0;\n"
    "      if (u_have_prev > 0.5)\n"
    "        moved = max(max(abs(a - Y(u_yp, p.x, p.y - 1)), abs(b - Y(u_yp, p.x, p.y + 1))), abs(y - Y(u_yp, p.x, p.y)));\n"
    /* u_strict 1: quicker to call a point "moved": smaller differences count, differences beside the
       point count, and so does a woven point that sticks out beyond the lines above and below it (which
       is what combing looks like). u_strict 2: every missing line is made up, nothing is woven. */
    /* u_strict 3 (the default for direct display): as the plain test, and also: a woven point that sticks
       out beyond the lines above and below it is taken as moved when the area around it changed at all
       since the previous frame. A dark thing moving over a dark background changes each point too
       little for the plain test, and was left woven, which showed as faint lines. The area's change is
       an average over seven points, which noise does not reach the way one point's change does.
       Tuned on saved frames with tools/deint_model.py: against the plain test it removes four fifths of
       the left-over comb and leaves 99.95% of still points woven. */
    /* u_film: the frame's two fields were found to be one moment (film, or 25-a-second material, which
       much of what is broadcast is). Then the other field's lines are simply the missing lines, and
       making them up instead showed as edges that wobble between the frame's two pictures. Only a point
       that both moved and sticks far out is still made up: a caption or logo laid over such material
       can be truly interlaced. */
    "      if (u_film > 0.5) {\n"
    "        y = mix(y, made, smoothstep(0.02, 0.06, moved) * smoothstep(0.03, 0.08, max(min(a, b) - y, y - max(a, b))));\n"
    "      } else if (u_strict > 2.5) {\n"
    "        float area = 1.0;\n"
    "        if (u_have_prev > 0.5)\n"
    "          area = (abs(a - Y(u_yp, p.x, p.y - 1)) + abs(b - Y(u_yp, p.x, p.y + 1)) + abs(y - Y(u_yp, p.x, p.y))\n"
    "                + abs(Y(u_y, p.x - 2, p.y) - Y(u_yp, p.x - 2, p.y)) + abs(Y(u_y, p.x + 2, p.y) - Y(u_yp, p.x + 2, p.y))\n"
    "                + abs(Y(u_y, p.x - 4, p.y) - Y(u_yp, p.x - 4, p.y)) + abs(Y(u_y, p.x + 4, p.y) - Y(u_yp, p.x + 4, p.y))) / 7.0;\n"
    "        float comb = max(min(a, b) - y, y - max(a, b));\n"
    "        y = mix(y, made, max(smoothstep(0.02, 0.06, moved), smoothstep(0.002, 0.006, area) * smoothstep(0.002, 0.008, comb)));\n"
    "      } else if (u_strict > 0.5) {\n"
    "        if (u_have_prev > 0.5)\n"
    "          moved = max(moved, max(abs(Y(u_y, p.x - 1, p.y) - Y(u_yp, p.x - 1, p.y)), abs(Y(u_y, p.x + 1, p.y) - Y(u_yp, p.x + 1, p.y))));\n"
    "        moved = max(moved, 0.6 * max(min(a, b) - y, y - max(a, b)));\n"
    "        y = mix(y, made, u_strict > 1.5 ? 1.0 : smoothstep(0.008, 0.030, moved));\n"
    "      } else\n"
    "        y = mix(y, made, smoothstep(0.02, 0.06, moved));\n"
    "    }\n"
    /* colour is stored at half height and its lines alternate between the fields too: this field's lines,
       blended between the two nearest of them */
    "    float pos = (float(p.y) - 1.0 - 2.0 * float(f)) / 4.0;\n"
    "    float c0 = floor(pos), t = pos - c0;\n"
    "    float half_h = u_size.y * 0.5;\n"
    "    float r0 = clamp(c0 * 2.0 + float(f), float(f), half_h - 2.0 + float(f));\n"
    "    float r1 = clamp(c0 * 2.0 + 2.0 + float(f), float(f), half_h - 2.0 + float(f));\n"
    "    float u0 = texture(u_u, vec2(cx, (r0 + 0.5) / half_h)).r, u1 = texture(u_u, vec2(cx, (r1 + 0.5) / half_h)).r;\n"
    "    float v0 = texture(u_v, vec2(cx, (r0 + 0.5) / half_h)).r, v1 = texture(u_v, vec2(cx, (r1 + 0.5) / half_h)).r;\n"
    "    o = vec4(y, mix(u0, u1, t), mix(v0, v1, t), 1.0);\n"
    "    return;\n"
    "  }\n"
    "  o = vec4(y, texture(u_u, vec2(cx, cy)).r, texture(u_v, vec2(cx, cy)).r, 1.0);\n"
    "}\n";

/* The scaling is a Catmull-Rom (bicubic) kernel, done one direction at a time, which costs far fewer
 * texture reads than both at once. Each direction's four taps are three smoothed reads (a read placed
 * between two texels does the two middle taps together). */

/* pass 2: scale the height only. The target is as wide as the source and as tall as the output. */
static const char tvgpu_fs_scale[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "uniform vec2 u_size;\n"                        /* source size */
    "uniform float u_sharp;\n"
    "in vec2 v_uv;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  float x = gl_FragCoord.x / u_size.x;\n"
    "  float sp = v_uv.y * u_size.y;\n"
    "  float tp1 = floor(sp - 0.5) + 0.5;\n"
    "  float f = sp - tp1;\n"
    "  float w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
    "  float w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  float w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
    "  float w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float w12 = w1 + w2;\n"
    "  vec3 c = texture(u_src, vec2(x, (tp1 - 1.0) / u_size.y)).rgb * w0\n"
    "         + texture(u_src, vec2(x, (tp1 + w2 / w12) / u_size.y)).rgb * w12\n"
    "         + texture(u_src, vec2(x, (tp1 + 2.0) / u_size.y)).rgb * w3;\n"
    "  if (u_sharp > 0.0) {\n"
    "    vec2 d = 1.0 / u_size;\n"
    "    vec2 uv = vec2(x, v_uv.y);\n"
    "    float blur = 0.25 * (texture(u_src, uv + vec2(d.x, 0.0)).r + texture(u_src, uv - vec2(d.x, 0.0)).r\n"
    "                       + texture(u_src, uv + vec2(0.0, d.y)).r + texture(u_src, uv - vec2(0.0, d.y)).r);\n"
    "    c.r += u_sharp * clamp(texture(u_src, uv).r - blur, -0.06, 0.06);\n"
    "  }\n"
    "  o = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

/* pass 3: scale the width and pack, in one go. The output W x H picture is written as planar 4:2:0,
 * four samples to an RGBA pixel, into W/4 x (H + H/2): rows 0..H-1 hold brightness; below them U fills
 * the left half and V the right half, each at half size. Reading back is then small, and every packed
 * row is exactly one row of a plane. */
static const char tvgpu_fs_pack[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"                    /* source width x output height, r = Y, g = U, b = V */
    "uniform vec2 u_out;\n"                         /* output size */
    "uniform float u_in_w;\n"
    "out vec4 o;\n"
    "vec3 at(float out_x, float v) {\n"             /* the picture at output position out_x (in output pixels) */
    "  float sp = out_x * u_in_w / u_out.x;\n"
    "  float tp1 = floor(sp - 0.5) + 0.5;\n"
    "  float f = sp - tp1;\n"
    "  float w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
    "  float w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  float w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
    "  float w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float w12 = w1 + w2;\n"
    "  return texture(u_src, vec2((tp1 - 1.0) / u_in_w, v)).rgb * w0\n"
    "       + texture(u_src, vec2((tp1 + w2 / w12) / u_in_w, v)).rgb * w12\n"
    "       + texture(u_src, vec2((tp1 + 2.0) / u_in_w, v)).rgb * w3;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = floor(gl_FragCoord.xy);\n"
    "  if (p.y < u_out.y) {\n"
    "    float x = p.x * 4.0 + 0.5, v = (p.y + 0.5) / u_out.y;\n"
    "    o = clamp(vec4(at(x, v).r, at(x + 1.0, v).r, at(x + 2.0, v).r, at(x + 3.0, v).r), 0.0, 1.0);\n"
    "  } else {\n"
    /* colour: one sample for each 2x2 block of the picture, read on the line between its two rows */
    "    float half_w = u_out.x / 8.0;\n"
    "    float isv = step(half_w, p.x);\n"
    "    float x = (p.x - isv * half_w) * 8.0 + 1.0, v = ((p.y - u_out.y) * 2.0 + 1.0) / u_out.y;\n"
    "    vec3 a = at(x, v), b = at(x + 2.0, v), c = at(x + 4.0, v), d = at(x + 6.0, v);\n"
    "    o = clamp(isv > 0.5 ? vec4(a.b, b.b, c.b, d.b) : vec4(a.g, b.g, c.g, d.g), 0.0, 1.0);\n"
    "  }\n"
    "}\n";

static unsigned make_shader(unsigned type, const char *src)
{
    unsigned sh = glCreateShader(type);
    int ok = 0;
    char log[512] = "";
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    glGetShaderiv(sh, 0x8B81, &ok);
    if (!ok) {
        glGetShaderInfoLog(sh, sizeof(log), NULL, log);
        fprintf(stderr, "tvgpu-helper: shader did not compile: %s\n", log);
        exit(1);
    }
    return sh;
}

static unsigned make_program(const char *fs)
{
    unsigned p = glCreateProgram();
    int ok = 0;
    glAttachShader(p, make_shader(0x8B31, tvgpu_vs));
    glAttachShader(p, make_shader(0x8B30, fs));
    glBindAttribLocation(p, 0, "a_pos");
    glLinkProgram(p);
    glGetProgramiv(p, 0x8B82, &ok);
    if (!ok) {
        fprintf(stderr, "tvgpu-helper: shader program did not link\n");
        exit(1);
    }
    return p;
}

static unsigned make_texture(int unit, int w, int h, int single, int filter)
{
    unsigned t;
    glGenTextures(1, &t);
    glActiveTexture(0x84C0 + unit);
    glBindTexture(0x0DE1, t);
    glTexParameteri(0x0DE1, 0x2801, filter);
    glTexParameteri(0x0DE1, 0x2800, filter);
    glTexParameteri(0x0DE1, 0x2802, 0x812F);
    glTexParameteri(0x0DE1, 0x2803, 0x812F);
    if (single)
        glTexImage2D(0x0DE1, 0, 0x8229, w, h, 0, 0x1903, 0x1401, NULL);         /* R8 */
    else
        glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, NULL);         /* RGBA8 */
    return t;
}

static unsigned make_target(unsigned tex)
{
    unsigned fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(0x8D40, fbo);
    glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
    if (glCheckFramebufferStatus(0x8D40) != 0x8CD5) {
        fprintf(stderr, "tvgpu-helper: an off-screen target is not usable\n");
        exit(1);
    }
    return fbo;
}

/* ---- the animation effect: Anime4K (TVGPU_A4K) ----
 *
 * For cartoons and computer animation on SD channels. Anime4K (https://github.com/bloc97/Anime4K, MIT
 * licence; its shaders are in a4k_shaders.h, see there) is a pair of small neural networks written as
 * shader passes: "restore" takes out compression damage and firms up edges, "upscale" doubles the
 * picture's size. The frame is taken whole (animation is whole frames: both fields are one moment, so
 * there is nothing to deinterlace), turned into red, green and blue, put through the two networks,
 * and the doubled picture is fitted to the output and turned back for the display.
 *
 * It is made once for each frame and shown for the frame's full time: on the TV the nine passes take
 * about 25 ms (measured off screen with tools/a4k_speed.c), which fits 25 frames a second but not 50
 * pictures. So it is only for whole-frame material; real interlaced video would show comb teeth with
 * it, which is why it is the viewer's choice and not automatic. Only for sources up to 720x576. */
#include "a4k_shaders.h"

static const char a4k_vs[] =
    "#version 300 es\n"
    "in vec2 a_pos;\n"
    "out vec2 v_pos;\n"
    "void main() { v_pos = a_pos * 0.5 + 0.5; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

/* the whole frame (r = Y, g = U, b = V, as broadcast: SD matrix, video range) as red, green, blue */
static const char a4k_fs_rgb[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_pos;\n"
    "out vec4 o;\n"
    "uniform sampler2D u_src;\n"
    "void main() {\n"
    "  vec3 c = texture(u_src, v_pos).rgb;\n"
    "  float y = (c.r - 16.0 / 255.0) * (255.0 / 219.0);\n"
    "  float u = (c.g - 128.0 / 255.0) * (255.0 / 224.0), v = (c.b - 128.0 / 255.0) * (255.0 / 224.0);\n"
    "  o = vec4(clamp(vec3(y + 1.402 * v, y - 0.344136 * u - 0.714136 * v, y + 1.772 * u), 0.0, 1.0), 1.0);\n"
    "}\n";

/* the doubled picture fitted to the output and packed for the display: two picture points to a target
 * point (Y, U, Y, V), the same form and the same colour arithmetic, backwards, as the ordinary path */
static const char a4k_fs_pack[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp sampler2D;\n"
    "out vec4 o;\n"
    "uniform sampler2D u_src;\n"
    "uniform vec2 u_out;\n"
    "uniform vec2 u_xmap;\n"                        /* where the picture sits across the output: left edge, width */
    "vec3 at(float out_x, float v) {\n"
    "  if (out_x < u_xmap.x || out_x >= u_xmap.x + u_xmap.y) return vec3(0.0627, 0.5, 0.5);\n"
    "  vec3 c = clamp(texture(u_src, vec2((out_x - u_xmap.x) / u_xmap.y, v)).rgb, 0.0, 1.0);\n"
    "  float y = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;\n"
    "  return vec3(y * (219.0 / 255.0) + 16.0 / 255.0, (c.b - y) / 1.772 * (224.0 / 255.0) + 128.0 / 255.0,\n"
    "              (c.r - y) / 1.402 * (224.0 / 255.0) + 128.0 / 255.0);\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = floor(gl_FragCoord.xy);\n"
    "  float v = (p.y + 0.5) / u_out.y;\n"
    "  vec3 a = at(p.x * 2.0 + 0.5, v), b = at(p.x * 2.0 + 1.5, v);\n"
    "  o = clamp(vec4(a.r, 0.5 * (a.g + b.g), b.r, 0.5 * (a.b + b.b)), 0.0, 1.0);\n"
    "}\n";

#define A4K_UNIT 16                 /* the texture units its passes read through, clear of the ordinary ones */
static struct {
    int on, steps, results;
    unsigned p_rgb, p_pack, fbo_rgb;
    struct { char name[20]; unsigned tex, fbo; int w, h; } res[24];
    struct { unsigned prog; int out, in[A4K_MAX_BINDS]; } step[24];
    int last;                       /* the result that is the finished picture */
} a4k;

static unsigned a4k_program(const char *fs)
{
    unsigned p = glCreateProgram();
    int ok = 0;
    glAttachShader(p, make_shader(0x8B31, a4k_vs));
    glAttachShader(p, make_shader(0x8B30, fs));
    glBindAttribLocation(p, 0, "a_pos");
    glLinkProgram(p);
    glGetProgramiv(p, 0x8B82, &ok);
    return ok ? p : 0;
}

static int a4k_result(const char *name, int w, int h, int fresh, int half)
{
    int i;
    if (!fresh)
        for (i = a4k.results - 1; i >= 0; i--)
            if (!strcmp(a4k.res[i].name, name))
                return i;
    if (a4k.results >= 24)
        return -1;
    i = a4k.results++;
    snprintf(a4k.res[i].name, sizeof(a4k.res[i].name), "%s", name);
    a4k.res[i].w = w;
    a4k.res[i].h = h;
    glGenTextures(1, &a4k.res[i].tex);
    glActiveTexture(0x84C0 + A4K_UNIT + 12);
    glBindTexture(0x0DE1, a4k.res[i].tex);
    glTexParameteri(0x0DE1, 0x2801, 0x2601);
    glTexParameteri(0x0DE1, 0x2800, 0x2601);
    glTexParameteri(0x0DE1, 0x2802, 0x812F);
    glTexParameteri(0x0DE1, 0x2803, 0x812F);
    if (half)
        glTexImage2D(0x0DE1, 0, 0x881A /* RGBA16F: the networks' values go below 0 and above 1 */, w, h, 0, 0x1908, 0x140B, NULL);
    else
        glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, NULL);
    glGenFramebuffers(1, &a4k.res[i].fbo);
    glBindFramebuffer(0x8D40, a4k.res[i].fbo);
    glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, a4k.res[i].tex, 0);
    return glCheckFramebufferStatus(0x8D40) == 0x8CD5 ? i : -1;
}

/* Makes everything ready. `yuv_unit` is the texture unit holding the whole frame as Y, U, V.
 * Returns 1, or 0 if this chip cannot do it (then the ordinary path is used). */
static int a4k_setup(int in_w, int in_h, int w, int h, int yuv_unit, float shape_x, float shape_w)
{
    static const struct { const struct a4k_pass *p; int n; } model[2] = {
        { a4k_restore_s, A4K_RESTORE_S_PASSES }, { a4k_upscale_s, A4K_UPSCALE_S_PASSES } };
    int m, k, j, main_now;
    memset(&a4k, 0, sizeof(a4k));
    main_now = a4k_result("MAIN", in_w, in_h, 1, 0);
    if (main_now < 0 || !(a4k.p_rgb = a4k_program(a4k_fs_rgb)) || !(a4k.p_pack = a4k_program(a4k_fs_pack)))
        return 0;
    a4k.fbo_rgb = a4k.res[main_now].fbo;
    glUseProgram(a4k.p_rgb);
    glUniform1i(glGetUniformLocation(a4k.p_rgb, "u_src"), yuv_unit);
    for (m = 0; m < 2; m++)
        for (k = 0; k < model[m].n; k++) {
            const struct a4k_pass *p = &model[m].p[k];
            int first = -1, s = a4k.steps;
            if (s >= 24 || !(a4k.step[s].prog = a4k_program(p->fs)))
                return 0;
            glUseProgram(a4k.step[s].prog);
            for (j = 0; j < A4K_MAX_BINDS; j++)
                a4k.step[s].in[j] = -1;
            for (j = 0; j < p->binds; j++) {
                a4k.step[s].in[j] = !strcmp(p->bind[j], "MAIN") ? main_now : a4k_result(p->bind[j], 0, 0, 0, 1);
                if (a4k.step[s].in[j] < 0)
                    return 0;
                glUniform1i(glGetUniformLocation(a4k.step[s].prog, p->bind[j]), A4K_UNIT + j);
                if (strcmp(p->bind[j], "MAIN") && first < 0)
                    first = a4k.step[s].in[j];
            }
            if (first < 0)
                first = main_now;
            a4k.step[s].out = a4k_result(p->save, a4k.res[first].w * (p->twice ? 2 : 1), a4k.res[first].h * (p->twice ? 2 : 1), 1, 1);
            if (a4k.step[s].out < 0)
                return 0;
            if (!strcmp(p->save, "MAIN"))
                main_now = a4k.step[s].out;
            a4k.steps++;
        }
    a4k.last = main_now;
    glUseProgram(a4k.p_pack);
    glUniform1i(glGetUniformLocation(a4k.p_pack, "u_src"), A4K_UNIT + 11);
    glUniform2f(glGetUniformLocation(a4k.p_pack, "u_out"), (float)w, (float)h);
    glUniform2f(glGetUniformLocation(a4k.p_pack, "u_xmap"), shape_x, shape_w);
    glActiveTexture(0x84C0 + A4K_UNIT + 11);
    glBindTexture(0x0DE1, a4k.res[a4k.last].tex);
    while (glGetError())
        ;
    return 1;
}

/* from the whole frame (already in the Y, U, V texture) to the finished doubled picture; the caller
 * then draws a4k.p_pack into the display's target */
static void a4k_run(void)
{
    int s, j;
    glBindFramebuffer(0x8D40, a4k.fbo_rgb);
    glViewport(0, 0, a4k.res[0].w, a4k.res[0].h);
    glUseProgram(a4k.p_rgb);
    glDrawArrays(5, 0, 4);
    for (s = 0; s < a4k.steps; s++) {
        glBindFramebuffer(0x8D40, a4k.res[a4k.step[s].out].fbo);
        glViewport(0, 0, a4k.res[a4k.step[s].out].w, a4k.res[a4k.step[s].out].h);
        glUseProgram(a4k.step[s].prog);
        for (j = 0; j < A4K_MAX_BINDS && a4k.step[s].in[j] >= 0; j++) {
            glActiveTexture(0x84C0 + A4K_UNIT + j);
            glBindTexture(0x0DE1, a4k.res[a4k.step[s].in[j]].tex);
        }
        glDrawArrays(5, 0, 4);
    }
}


static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* ---- direct display ----
 *
 * With "display" as the seventh argument the finished pictures are not handed back for encoding: they
 * are put straight onto the TV's video plane, 50 a second by the clock, through the maker's display
 * library (libmi.so, 32-bit only). The video plane is the layer the TV's own player and tuner use; it
 * sits behind the graphics layer, which is left alone, so the TV's volume display and a see-through web
 * page in front behave as they do over any channel. No sound is carried this way.
 *
 * The recipe (worked out in the TV project, video/VIDEO-PLANE-NOTES.md): find the window "MI_DISP_HD0";
 * it must have nothing connected (the TV's own player must be stopped); take two pictures' worth of
 * memory from the "disp_photo" pool; connect; mute; hand over a picture; apply; unmute; then hand over
 * one picture every 20 ms, alternating between the two. Pictures are packed 4:2:2, bytes Y U Y V. On
 * every way out: mute, disconnect, release (a program that dies without releasing leaves its memory
 * taken until the TV restarts). */
struct disp_request {
    char tag[32];
    unsigned size;
    unsigned mapping;
    unsigned char secure;
    unsigned char pad[7];
    unsigned long long address;
    unsigned char room[64];
};

static struct {
    int (*GetHandle)(void *, unsigned *);
    int (*GetConnectedNum)(unsigned, void *, void *);
    int (*ConnectInput)(unsigned, unsigned, void *);
    int (*DisconnectInput)(unsigned, unsigned);
    int (*SetMute)(unsigned, unsigned);
    int (*SetUnMute)(unsigned, unsigned);
    int (*Flip)(unsigned, void *);
    int (*ApplySetting)(unsigned);
    int (*Allocate)(struct disp_request *);
    int (*Free)(unsigned long long *);
    int (*Pa2Va)(unsigned long long, void *);
    unsigned handle;
    struct disp_request req;
    unsigned char *pixels;
    size_t picture_size;
/* How many pictures the display memory holds, used in turn. With two, the picture being drawn was the
 * one shown until a moment ago, and "a moment ago" is not exact: the TV takes a new picture up at its
 * next refresh, up to 20 ms after it is handed over. When the hand-overs fell just after a refresh, the
 * old picture was still on screen while the picture after next was already being drawn into it: the
 * screen showed part of a later picture, then the earlier one, then the later one. Movement shifted back
 * and forth, on some channel starts and not others (it depends on how the start falls against the TV's
 * refresh), and saved pictures never showed it. With four, a picture is left alone for three hand-overs
 * after it was shown. */
#define DISP_PICTURES 4
    unsigned char frame[176 + 64];
    volatile sig_atomic_t connected, allocated, cleaning;
    int shown;
    int dmabuf;                                     /* the display memory as a descriptor, or -1 */
} disp;

static volatile sig_atomic_t stop_asked;
#ifdef TVGPU_DEBUG_TOOLS
static void on_save(int sig);                      /* further down: "save the next picture" */
static void on_record(int sig);                    /* further down: "write out the last few seconds" */
#endif

static void display_stop(void)
{
    if (disp.cleaning)
        return;
    disp.cleaning = 1;
    if (disp.connected) {
        disp.SetMute(disp.handle, 0x80000000u);
        disp.DisconnectInput(disp.handle, 0);
        /* The mute is ours to take off again. Left on, it stays on the window after we have gone and
         * hides the TV's own player's picture as well (sound, but a black screen). */
        disp.SetUnMute(disp.handle, 0x80000000u);
        disp.connected = 0;
    }
    if (disp.allocated) {
        disp.Free(&disp.req.address);
        disp.allocated = 0;
    }
}

static void on_stop(int sig) { (void)sig; stop_asked = 1; }
static void on_crash(int sig)
{
    signal(sig, SIG_DFL);
    display_stop();
    raise(sig);
}

static int display_start(int w, int h, int only_unmute)
{
    static char name[16] = "MI_DISP_HD0";
    struct { char *name; unsigned zero[15]; } query;
    unsigned which[3] = { 1, 0, 0 }, connect[3] = { 1, 1, 0 }, count = 0xAAAAAAAAu, v;
    unsigned long long out[2] = { 0, 0 }, ones = ~0ull;
    unsigned short w16 = (unsigned short)w;
    struct sigaction sa;
    void *dfblib, *dfb = NULL, *mi;
    int (*dfb_init)(int *, char ***);
    int (*dfb_create)(void **);
    static char had[1024];
    int r, fd;

    /* the display library only works in a program that has joined the TV's graphics system */
    dfblib = dlopen("libdirectfb-1.4.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!dfblib) {
        fprintf(stderr, "tvgpu-helper: cannot load the graphics system library: %s\n", dlerror());
        return -1;
    }
    *(void **)&dfb_init = dlsym(dfblib, "DirectFBInit");
    *(void **)&dfb_create = dlsym(dfblib, "DirectFBCreate");
    if (!dfb_init || !dfb_create || dfb_init(NULL, NULL) != 0 || dfb_create(&dfb) != 0) {
        fprintf(stderr, "tvgpu-helper: could not join the graphics system\n");
        return -1;
    }
    /* our own handlers, after the libraries above have set theirs; a signal must interrupt the wait
     * for the next frame so that the clean-up runs */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL); sigaction(SIGPIPE, &sa, NULL);
#ifdef TVGPU_DEBUG_TOOLS                            /* the checking tools: test builds only */
    sa.sa_handler = on_save;                        /* "save the next picture": must not break a read in progress */
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = on_record;                      /* "write out the last few seconds" */
    sigaction(SIGUSR2, &sa, NULL);
#else
    signal(SIGUSR1, SIG_IGN);
    signal(SIGUSR2, SIG_IGN);
#endif
    signal(SIGSEGV, on_crash); signal(SIGBUS, on_crash); signal(SIGILL, on_crash); signal(SIGFPE, on_crash); signal(SIGABRT, on_crash);

    mi = dlopen("libmi.so", RTLD_NOW);
    if (!mi) {
        fprintf(stderr, "tvgpu-helper: cannot load libmi.so: %s\n", dlerror());
        return -1;
    }
#define MI(field, sym) *(void **)&disp.field = dlsym(mi, sym)
    MI(GetHandle, "MI_DISP_GetHandle"); MI(GetConnectedNum, "MI_DISP_GetConnectedNum"); MI(ConnectInput, "MI_DISP_ConnectInput");
    MI(DisconnectInput, "MI_DISP_DisconnectInput"); MI(SetMute, "MI_DISP_SetMute"); MI(SetUnMute, "MI_DISP_SetUnMute");
    MI(Flip, "MI_DISP_Flip"); MI(ApplySetting, "MI_DISP_ApplySetting"); MI(Allocate, "MI_OS_AllocateIommuMemory");
    MI(Free, "MI_OS_FreeIommuMemory"); MI(Pa2Va, "MI_OS_Pa2NonCachedVa");
#undef MI
    if (!disp.GetHandle || !disp.GetConnectedNum || !disp.ConnectInput || !disp.DisconnectInput || !disp.SetMute || !disp.SetUnMute ||
        !disp.Flip || !disp.ApplySetting || !disp.Allocate || !disp.Free || !disp.Pa2Va) {
        fprintf(stderr, "tvgpu-helper: display functions missing\n");
        return -1;
    }
    memset(&query, 0, sizeof(query));
    query.name = name;
    r = disp.GetHandle(&query, &disp.handle);
    if (r != 0 || !disp.handle) {
        fprintf(stderr, "tvgpu-helper: no display window (%d)\n", r);
        return -1;
    }
    if (only_unmute) {
        /* repair: take a left-over mute off the video window, touching nothing else */
        r = disp.SetUnMute(disp.handle, 0x80000000u);
        fprintf(stderr, "tvgpu-helper: mute taken off the video window (result %d)\n", r);
        return 0;
    }
    /* On a quick channel change the previous helper may still be letting go of the window: wait for it,
     * up to three seconds, before giving up. */
    for (fd = 0; fd < 30; fd++) {
        count = 0xAAAAAAAAu;
        r = disp.GetConnectedNum(disp.handle, which, &count);
        if ((r == 0 && count == 0) || stop_asked)
            break;
        usleep(100000);
    }
    if (r != 0 || count != 0) {
        fprintf(stderr, "tvgpu-helper: the video window is in use (%u connected): the TV's own player must be stopped first\n", count);
        return -1;
    }
    disp.picture_size = ((size_t)w * h * 2 + 4095) & ~(size_t)4095;
    memset(&disp.req, 0, sizeof(disp.req));
    strcpy(disp.req.tag, "disp_photo");
    disp.req.size = (unsigned)(disp.picture_size * DISP_PICTURES);
    disp.req.mapping = 1;
    for (fd = 0; fd < 1024; fd++)
        had[fd] = fcntl(fd, F_GETFD) != -1;
    r = disp.Allocate(&disp.req);
    if (r != 0 || !disp.req.address) {
        fprintf(stderr, "tvgpu-helper: no display memory (%d)\n", r);
        return -1;
    }
    disp.allocated = 1;
    /* Taking the memory opens a descriptor for it in this program (a Linux dma-buf of exactly that
     * size). With it the graphics chip can draw straight into the memory instead of the picture being
     * copied out, which saves about 3 ms a picture at 1920x1080 (tools/gpu_direct.c is the probe). */
    disp.dmabuf = -1;
    for (fd = 0; fd < 1024 && disp.dmabuf < 0; fd++) {
        char path[40], what[64];
        ssize_t len;
        if (had[fd] || fcntl(fd, F_GETFD) == -1)
            continue;
        snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
        len = readlink(path, what, sizeof(what) - 1);
        if (len < 7 || strncmp(what, "/dmabuf", 7))
            continue;
        if (lseek(fd, 0, SEEK_END) == (off_t)disp.req.size)
            disp.dmabuf = fd;
    }
    r = disp.Pa2Va(disp.req.address, out);
    if (r != 0 || !out[0]) {
        fprintf(stderr, "tvgpu-helper: no pointer for the display memory (%d)\n", r);
        display_stop();
        return -1;
    }
    disp.pixels = (unsigned char *)(size_t)out[0];
    memset(disp.frame, 0, sizeof(disp.frame));
    disp.frame[0x20] = 8;                           /* bits per sample */
    disp.frame[0x21] = 8;
    memcpy(disp.frame + 0x22, &w16, 2);             /* line lengths */
    memcpy(disp.frame + 0x24, &w16, 2);
    memcpy(disp.frame + 0x48, &ones, 8);
    v = 50000; memcpy(disp.frame + 0x54, &v, 4);    /* pictures a second x 1000; display_rate() corrects it before the first picture */
    v = (unsigned)w; memcpy(disp.frame + 0x60, &v, 4);
    v = (unsigned)h; memcpy(disp.frame + 0x64, &v, 4);
    v = 1; memcpy(disp.frame + 0x7c, &v, 4);        /* one field: a whole picture */
    v = 1; memcpy(disp.frame + 0x84, &v, 4);
    r = disp.ConnectInput(disp.handle, 0, connect);
    if (r > 2) {
        fprintf(stderr, "tvgpu-helper: the display did not connect (%d)\n", r);
        display_stop();
        return -1;
    }
    disp.connected = 1;
    disp.SetMute(disp.handle, 0x80000000u);
    return 0;
}

/* shows picture 0 or 1 of the display memory */
/* What the display is told about the pictures' rate (pictures a second x 1000). It travels with every
 * picture handed over, so it can be set any time before the first one. */
static void display_rate(unsigned per_second_x1000)
{
    memcpy(disp.frame + 0x54, &per_second_x1000, 4);
}

/* The helper's clock, for whoever has something to show in step with the pictures (the relay, for
 * subtitles): about four times a second, one line of text in /dev/shm/tvgpu-clock, rewritten in place:
 *     <time stamp of the picture just handed to the display, microseconds> <CLOCK_MONOTONIC then, milliseconds>
 * The line always has the same length, so a reader never sees half of one. The time stamps are the
 * stream's own (what the "tvpcm" packets carry), not shifted by TVGPU_AV_OFFSET_MS. */
static int clock_fd = -1;

static void clock_publish(long long pts_us, double mono_ms)
{
    static double last;
    char line[48];
    if (mono_ms - last < 240.0)
        return;
    last = mono_ms;
    if (clock_fd < 0)
        clock_fd = open("/dev/shm/tvgpu-clock", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (clock_fd < 0)
        return;
    snprintf(line, sizeof(line), "%020lld %015.0f\n", pts_us, mono_ms);
    if (pwrite(clock_fd, line, 37, 0) != 37)
        return;
}

static void clock_remove(void)
{
    if (clock_fd >= 0)
        close(clock_fd);
    clock_fd = -1;
    unlink("/dev/shm/tvgpu-clock");
}

static void display_flip(int which)
{
    unsigned long long address = disp.req.address + (unsigned long long)which * disp.picture_size;
    memcpy(disp.frame + 0x08, &address, 8);
    int r = disp.Flip(disp.handle, disp.frame);
    if (!disp.shown) {
        int r2 = disp.ApplySetting(disp.handle), r3 = disp.SetUnMute(disp.handle, 0x80000000u);
        if (getenv("TVGPU_TIMES"))
            fprintf(stderr, "tvgpu-helper: first picture: flip %d, apply %d, unmute %d", r, r2, r3), fputc(10, stderr);
        disp.shown = 1;
    }
}

/* pass 3 for direct display: scale the width and write packed 4:2:2, two picture points to an RGBA
 * pixel (Y, U, Y, V), into a target half the output width. */
static const char tvgpu_fs_yuyv[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "uniform vec2 u_out;\n"
    "uniform float u_in_w;\n"
    "uniform vec2 u_xmap;\n"                        /* where the picture sits across the output: left edge, width */
    "out vec4 o;\n"
    "vec3 at(float out_x, float v) {\n"
    "  if (out_x < u_xmap.x || out_x >= u_xmap.x + u_xmap.y) return vec3(0.0627, 0.5, 0.5);\n"   /* black bar */
    "  float sp = (out_x - u_xmap.x) * u_in_w / u_xmap.y;\n"
    "  float tp1 = floor(sp - 0.5) + 0.5;\n"
    "  float f = sp - tp1;\n"
    "  float w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
    "  float w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  float w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
    "  float w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float w12 = w1 + w2;\n"
    "  return texture(u_src, vec2((tp1 - 1.0) / u_in_w, v)).rgb * w0\n"
    "       + texture(u_src, vec2((tp1 + w2 / w12) / u_in_w, v)).rgb * w12\n"
    "       + texture(u_src, vec2((tp1 + 2.0) / u_in_w, v)).rgb * w3;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = floor(gl_FragCoord.xy);\n"
    "  float v = (p.y + 0.5) / u_out.y;\n"
    "  vec3 a = at(p.x * 2.0 + 0.5, v), b = at(p.x * 2.0 + 1.5, v);\n"
    "  o = clamp(vec4(a.r, 0.5 * (a.g + b.g), b.r, 0.5 * (a.b + b.b)), 0.0, 1.0);\n"
    "}\n";

/* ---- picture enhancement for SD in direct display (TVGPU_ENHANCE) ----
 *
 * Four additions, all on the graphics chip, used when the source is smaller than the output:
 *   - the deinterlacer follows slanted edges when it has to make up a line (u_edge, in pass 1);
 *   - a clean-up pass at the source's own size: a light smoothing that leaves edges alone, and a blend
 *     with the previous cleaned picture wherever nothing moved, which steadies noise and compression
 *     shimmer before the scaler can enlarge them;
 *   - the width is scaled into a full-size picture of its own, converting SD colour (BT.601) to the HD
 *     colour (BT.709) that the TV assumes for a 1920x1080 picture;
 *   - the last pass sharpens as it packs, limited by the local range so that edges do not grow halos.
 */
static const char tvgpu_fs_clean[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src, u_prev;\n"
    "uniform float u_have_prev, u_nr, u_range;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  ivec2 top = textureSize(u_src, 0) - 1;\n"
    "  vec3 c = texelFetch(u_src, p, 0).rgb;\n"
    "  float acc = c.r, wsum = 1.0;\n"
    "  for (int i = 0; i < 4; i++) {\n"
    "    ivec2 off = i == 0 ? ivec2(-1, 0) : i == 1 ? ivec2(1, 0) : i == 2 ? ivec2(0, -1) : ivec2(0, 1);\n"
    "    float v = texelFetch(u_src, clamp(p + off, ivec2(0), top), 0).r;\n"
    "    float wgt = 0.6 * (1.0 - smoothstep(0.008 * u_range, 0.030 * u_range, abs(v - c.r)));\n"
    "    acc += v * wgt;\n"
    "    wsum += wgt;\n"
    "  }\n"
    "  float y = mix(c.r, acc / wsum, u_nr);\n"
    "  vec2 uv = c.gb;\n"
    "  if (u_have_prev > 0.5) {\n"
    "    vec3 q = texelFetch(u_prev, p, 0).rgb;\n"
    "    float d = abs(y - q.r);\n"
    "    float dc = max(d, max(abs(uv.x - q.g), abs(uv.y - q.b)));\n"
    "    y = mix(y, q.r, 0.5 * u_nr * (1.0 - smoothstep(0.010 * u_range, 0.035 * u_range, d)));\n"
    "    uv = mix(uv, q.gb, 0.5 * u_nr * (1.0 - smoothstep(0.010 * u_range, 0.035 * u_range, dc)));\n"
    "  }\n"
    "  o = vec4(y, uv, 1.0);\n"
    "}\n";

static const char tvgpu_fs_wide[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "uniform vec2 u_out;\n"
    "uniform float u_in_w, u_matrix;\n"
    "uniform vec2 u_xmap;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  float v = gl_FragCoord.y / u_out.y;\n"
    "  if (gl_FragCoord.x < u_xmap.x || gl_FragCoord.x >= u_xmap.x + u_xmap.y) { o = vec4(0.0627, 0.5, 0.5, 1.0); return; }\n"
    "  float sp = (gl_FragCoord.x - u_xmap.x) * u_in_w / u_xmap.y;\n"
    "  float tp1 = floor(sp - 0.5) + 0.5;\n"
    "  float f = sp - tp1;\n"
    "  float w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
    "  float w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "  float w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
    "  float w3 = f * f * (-0.5 + 0.5 * f);\n"
    "  float w12 = w1 + w2;\n"
    "  vec3 c = texture(u_src, vec2((tp1 - 1.0) / u_in_w, v)).rgb * w0\n"
    "         + texture(u_src, vec2((tp1 + w2 / w12) / u_in_w, v)).rgb * w12\n"
    "         + texture(u_src, vec2((tp1 + 2.0) / u_in_w, v)).rgb * w3;\n"
    "  if (u_matrix > 0.5) {\n"
    "    float cb = c.g - 0.5, cr = c.b - 0.5;\n"
    "    c = vec3(c.r - 0.11555 * cb - 0.20794 * cr, 0.5 + 1.01864 * cb + 0.11462 * cr, 0.5 + 0.07505 * cb + 1.02533 * cr);\n"
    "  }\n"
    "  o = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

/* the last pass with sharpening: packs Y U Y V from the full-size picture. Each brightness value is
 * pushed away from the average of four neighbours two points off (the detail of an enlarged SD picture
 * is about that coarse), by no more than keeps it inside the neighbours' own range. */
static const char tvgpu_fs_yuyv_sharp[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "uniform float u_sharp, u_limit;\n"
    "out vec4 o;\n"
    "float L(ivec2 q) { return texelFetch(u_src, clamp(q, ivec2(0), textureSize(u_src, 0) - 1), 0).r; }\n"
    "float sharpen(float e, float b, float d, float f, float h) {\n"
    "  float mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));\n"
    /* u_limit (the default): plain sharpening against the four neighbours, but the result may not leave
       the range the point and its neighbours started in, so an edge gets steeper without growing a
       bright or dark fringe (tools/enhance_try.py compares it with the alternatives on recorded
       frames: its column "5 limited"). */
    "  if (u_limit > 0.5)\n"
    "    return clamp(e + u_sharp * (e - 0.25 * (b + d + f + h)), min(e, mn), max(e, mx));\n"
    "  float lobe = max(-mn / (4.0 * mx + 0.0001), (1.0 - mx) / (4.0 * mn - 4.0001));\n"
    "  lobe = max(-0.1875, min(lobe, 0.0)) * min(u_sharp, 1.0);\n"
    "  float r = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);\n"
    /* above 1 the rest is plain, unlimited sharpening: for seeing the effect, not for watching */
    "  return r + max(u_sharp - 1.0, 0.0) * (e - 0.25 * (b + d + f + h));\n"
    "}\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  ivec2 q0 = ivec2(p.x * 2, p.y), q1 = q0 + ivec2(1, 0);\n"
    "  vec3 a = texelFetch(u_src, q0, 0).rgb, b = texelFetch(u_src, q1, 0).rgb;\n"
    "  float ya = sharpen(a.r, L(q0 + ivec2(0, -2)), L(q0 + ivec2(-2, 0)), L(q0 + ivec2(2, 0)), L(q0 + ivec2(0, 2)));\n"
    "  float yb = sharpen(b.r, L(q1 + ivec2(0, -2)), L(q1 + ivec2(-2, 0)), L(q1 + ivec2(2, 0)), L(q1 + ivec2(0, 2)));\n"
    "  o = clamp(vec4(ya, 0.5 * (a.g + b.g), yb, 0.5 * (a.b + b.b)), 0.0, 1.0);\n"
    "}\n";

/* the same when the source already has the output's size (HD): no scaling, the deinterlaced picture is
 * packed as it is. Two reads a pixel instead of the ten that the two scaling passes cost. */
static const char tvgpu_fs_yuyv_same[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  vec3 a = texelFetch(u_src, ivec2(p.x * 2, p.y), 0).rgb, b = texelFetch(u_src, ivec2(p.x * 2 + 1, p.y), 0).rgb;\n"
    "  o = vec4(a.r, 0.5 * (a.g + b.g), b.r, 0.5 * (a.b + b.b));\n"
    "}\n";

static int read_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r <= 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

/* ---- direct display with sound ----
 *
 * In direct mode the helper is the player's back end. Three things run side by side:
 *   - a reader takes each frame the filter hands over (with its time) into a queue and answers at once,
 *     so the converter is never held up by pictures waiting for their moment. Broadcasts carry the
 *     picture nearly a second ahead of its sound, so the queue holds up to about two seconds;
 *   - a sound player reads decoded sound with its times (the "tvpcm" format, on the file descriptor
 *     named by TVGPU_AUDIO_FD) and plays it through the TV's shared sound output (ALSA "tvavs"), so
 *     the TV's own volume and mute apply. What is heard right now gives the clock;
 *   - the main part draws each frame's two pictures and shows each when the sound clock reaches its
 *     time. A frame that is already late is skipped. With no sound it paces itself by the clock.
 * TVGPU_AV_OFFSET_MS shifts the pictures later (positive) or earlier against the sound. */
#define QUEUE_FRAMES 48

struct command {
    int field[2];
    long long pts_us;
};

static struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    unsigned char *data[QUEUE_FRAMES];
    struct command cmd[QUEUE_FRAMES];
    int head, count, ended;
    size_t frame_size;
    const unsigned char *shm;
} queue;

static struct {
    pthread_mutex_t lock;
    int valid;                      /* sound has started */
    long long pts_us;               /* time, in the stream, of the sound being heard at `at_ms` */
    double at_ms;
} sound_clock;

static double now_ms(void);
static int read_all(int fd, void *buf, size_t n);

/* Waits for the queue to change, but not for long: a request to stop arrives as a signal, which does
 * not wake a plain wait, and the display must be released promptly when a channel is changed. */
static void queue_wait(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += 100000000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_nsec -= 1000000000;
        t.tv_sec++;
    }
    pthread_cond_timedwait(&queue.changed, &queue.lock, &t);
}

/* stream time of the sound being heard now, or 0 with no sound yet */
static int sound_now(long long *us)
{
    int ok;
    pthread_mutex_lock(&sound_clock.lock);
    ok = sound_clock.valid;
    if (ok)
        *us = sound_clock.pts_us + (long long)((now_ms() - sound_clock.at_ms) * 1000.0);
    pthread_mutex_unlock(&sound_clock.lock);
    return ok;
}

static void *reader_thread(void *arg)
{
    struct command c;
    (void)arg;
    while (!stop_asked && read_all(0, &c, sizeof(c)) == 0) {
        int slot;
        pthread_mutex_lock(&queue.lock);
        while (queue.count == QUEUE_FRAMES && !stop_asked)
            queue_wait();
        slot = (queue.head + queue.count) % QUEUE_FRAMES;
        pthread_mutex_unlock(&queue.lock);
        memcpy(queue.data[slot], queue.shm, queue.frame_size);     /* only this thread adds, so the slot is ours */
        pthread_mutex_lock(&queue.lock);
        queue.cmd[slot] = c;
        queue.count++;
        pthread_cond_broadcast(&queue.changed);
        pthread_mutex_unlock(&queue.lock);
        if (write(1, "D", 1) != 1)
            break;
    }
    stop_asked = 1;                     /* the converter has gone: release the display now, not after the queue */
    pthread_mutex_lock(&queue.lock);
    queue.ended = 1;
    pthread_cond_broadcast(&queue.changed);
    pthread_mutex_unlock(&queue.lock);
    return NULL;
}

/* ---- a margin between sound and picture at the start of a channel ----
 *
 * Pictures are shown when the sound being heard reaches their time. That only works if each picture has
 * been decoded a little before the sound gets there. If the sound simply started the moment its first
 * piece arrived, how far ahead of it the pictures were would be left to chance: it depends on the
 * channel and on the instant the channel is joined. On some starts they are not ahead at all: every
 * picture then arrives at or after its moment, the stream's ordinary burstiness (it comes over the home
 * network) does the rest, and a quarter or more of the frames are skipped as late until the channel is
 * changed.
 *
 * So the sound now waits for the first decoded picture, and starts so that this picture's moment is a
 * fixed time away: sound from before that is passed over, and if there is not enough of it the start is
 * held back. Every start then has the same margin, and the first picture stands still for that long. */
#define START_MARGIN_MS 500
static void note(const char *fmt, ...);
/* The margin can be lost again later. When reception falters and a stretch of sound is missing while its
 * pictures are not, the sound's clock leaps ahead by that stretch and stays ahead: every picture after
 * it is late by as much (a single leap can be a third of a second, and several add up). So when
 * pictures keep arriving late, the picture loop asks for the margin back, and the sound
 * thread plays that much silence: the clock steps back, and the pictures are ahead again. */
static volatile int margin_wanted;
static volatile int first_video_known;              /* set by the picture loop with the two values below */
static volatile long long first_video_us;           /* the first decoded picture's time in the stream */
static volatile double first_video_ms;              /* when it was decoded, by the processor's clock */

/* Before the sound has started: may this piece (stream time `pts`, `us` long) be played now?
 * 1 = yes, start; 0 = pass it over. Waits here if the start has to be held back. */
static int sound_may_start(long long pts, long long us, double began_ms)
{
    long long margin_us = (getenv("TVGPU_MARGIN_MS") ? atoi(getenv("TVGPU_MARGIN_MS")) : START_MARGIN_MS) * 1000LL;
    long long ahead_us, wait_us;
    while (!first_video_known && !stop_asked && now_ms() - began_ms < 3000.0)
        usleep(5000);                               /* no picture yet: it is on its way */
    if (!first_video_known || pts == LLONG_MIN || margin_us <= 0)
        return 1;                                   /* no picture at all, or no time to go by: as before */
    if (pts + us <= first_video_us - margin_us)
        return 0;                                   /* older than the margin needs */
    /* how far the first picture's moment is from this piece, and how long that picture has been ready */
    ahead_us = first_video_us - pts;
    wait_us = margin_us - ahead_us - (long long)((now_ms() - first_video_ms) * 1000.0);
    if (wait_us > 1500000)
        wait_us = 1500000;
    if (wait_us > 0) {
        note("start: sound held back %lld ms so that pictures have their margin", wait_us / 1000);
        usleep((unsigned)wait_us);
    }
    return 1;
}

/* Fades the start (in = 1) or the end (in = 0) of a piece of sound, 16-bit stereo, over 8 ms. */
static void sound_fade(unsigned char *pcm, unsigned bytes, int in)
{
    unsigned frames = bytes / 4, n = frames < 384 ? frames : 384, i;
    short *sample = (short *)(in ? pcm : pcm + (size_t)(frames - n) * 4);
    for (i = 0; i < n; i++) {
        int gain = in ? (int)i : (int)(n - 1 - i);
        sample[i * 2] = (short)(sample[i * 2] * gain / (int)n);
        sample[i * 2 + 1] = (short)(sample[i * 2 + 1] * gain / (int)n);
    }
}

/* Is this piece of sound (stream time `pts`, `us` long) from a stretch the relay has marked as damaged?
 * A packet of the sound track lost on the way leaves the decoder a piece with a hole in it, and what it
 * makes of that can be noise at full volume. The relay sees the loss and writes down, before the decoder
 * gets there, which stretch of the stream's time cannot be trusted (relay/hdhr-relay.c, "damaged
 * sound"): "<from> <to>" in millionths of a second, a line for each of the last few, "to" -1 while the
 * stretch is still open. A small file in memory, read for every piece (a few dozen times a second). */
static int sound_damaged(long long pts, long long us)
{
    char text[256];
    const char *p;
    int fd = open("/dev/shm/hdhr-sound-faults", O_RDONLY), n;
    if (fd < 0)
        return 0;
    n = (int)read(fd, text, sizeof(text) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    text[n] = 0;
    for (p = text; *p; ) {
        long long from = 0, to = 0;
        if (sscanf(p, "%lld %lld", &from, &to) == 2) {
            if (to < 0)
                to = from + 1500000;                /* still open: no longer than this without the relay closing it */
            if (pts < to - 1000 && pts + us > from + 1000)
                return 1;
        }
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    return 0;
}

/* ---- the screen's refresh ----
 *
 * A picture handed to the display is taken up at the screen's next refresh, and the screen refreshes by
 * its own clock, not by the sound's. Pictures are handed over when the sound reaches their time, so where
 * the hand-overs fall between two refreshes is a matter of chance at the start and then drifts. When
 * they fall right on a refresh, the small unevenness of the hand-overs decides whether a picture makes
 * this refresh or the next: the screen shows one picture twice and misses the following one, again and
 * again, and movement lurches, while every picture was handed over exactly on time.
 *
 * The TV does not offer a wait for its refresh that works (both the frame buffer's and the graphics
 * system's return at once). What it does have is an interrupt that fires once a refresh, counted in
 * /proc/interrupts. Every two seconds this thread reads that file as fast as it can (a tenth of a
 * millisecond a read) until the count goes up, which gives the moment of a refresh to within that tenth;
 * two such moments give the period. From them the place of every hand-over between two refreshes is
 * known ("phase": milliseconds since the last refresh).
 */
#define REFRESH_IRQ "E_INT_IRQ_DIPW"
static volatile double refresh_expect_ms = 20.0;   /* the refresh period the display was told */
static struct {
    pthread_mutex_t lock;
    double tick_ms, period_ms;                      /* a refresh moment (processor clock) and the time between two */
    int known;
    /* what the hand-overs of the last while looked like, for the record */
    double sum_sin, sum_cos;
    int seen;
    double noted_ms;
} refresh = { PTHREAD_MUTEX_INITIALIZER, 0, 0, 0, 0, 0, 0, 0 };

static unsigned long refresh_count(int fd, char *text, int room)
{
    char *at, *line;
    unsigned long count = 0;
    int n;
    lseek(fd, 0, SEEK_SET);
    n = (int)read(fd, text, room - 1);
    if (n <= 0)
        return 0;
    text[n] = 0;
    if (!(at = strstr(text, REFRESH_IRQ)))
        return 0;
    for (line = at; line > text && line[-1] != '\n'; line--)
        ;
    if (!(line = strchr(line, ':')))
        return 0;
    for (line++; line < at; ) {                     /* the counts of every processor, added up */
        char *end;
        unsigned long v = strtoul(line, &end, 10);
        if (end == line || (*end != ' ' && *end != '\t'))
            break;
        count += v;
        line = end;
    }
    return count;
}

static void *refresh_thread(void *arg)
{
    static char text[65536];
    int fd = open("/proc/interrupts", O_RDONLY);
    (void)arg;
    if (fd < 0 || !refresh_count(fd, text, sizeof(text))) {
        note("the screen's refresh cannot be followed on this TV (no %s interrupt)", REFRESH_IRQ);
        return NULL;
    }
    while (!stop_asked) {
        unsigned long first = refresh_count(fd, text, sizeof(text)), now_count = first;
        double began = now_ms(), before = began, t = began;
        while (now_count == first && t - began < 3.0 * refresh_expect_ms) {
            before = t;
            now_count = refresh_count(fd, text, sizeof(text));
            t = now_ms();
        }
        if (now_count != first && t - before < 1.0) {      /* a read that was held up says nothing exact */
            double tick = (before + t) / 2;
            pthread_mutex_lock(&refresh.lock);
            if (refresh.tick_ms > 0) {
                double expect_ms = refresh_expect_ms, gap = tick - refresh.tick_ms, n = floor(gap / expect_ms + 0.5);
                if (n >= 1 && fabs(gap / n - expect_ms) < expect_ms * 0.01) {
                    refresh.period_ms = refresh.known ? refresh.period_ms * 0.8 + (gap / n) * 0.2 : gap / n;
                    refresh.known = 1;
                }
            }
            refresh.tick_ms = tick;
            pthread_mutex_unlock(&refresh.lock);
        }
        usleep(2000000);
    }
    close(fd);
    return NULL;
}

/* how long after a refresh the moment `at_ms` is, or -1 if the refresh is not known */
static double refresh_phase(double at_ms)
{
    double ph = -1;
    pthread_mutex_lock(&refresh.lock);
    if (refresh.known) {
        ph = fmod(at_ms - refresh.tick_ms, refresh.period_ms);
        if (ph < 0)
            ph += refresh.period_ms;
    }
    pthread_mutex_unlock(&refresh.lock);
    return ph;
}

/* a picture was handed over at `at_ms`: every ten seconds, where the hand-overs have been falling */
static void refresh_seen(double at_ms)
{
    double ph = refresh_phase(at_ms), period, mean, spread;
    if (ph < 0)
        return;
    pthread_mutex_lock(&refresh.lock);
    period = refresh.period_ms;
    pthread_mutex_unlock(&refresh.lock);
    refresh.sum_sin += sin(ph / period * 6.283185307);
    refresh.sum_cos += cos(ph / period * 6.283185307);
    refresh.seen++;
    if (!refresh.noted_ms)
        refresh.noted_ms = at_ms;
    if (at_ms - refresh.noted_ms < 10000.0)
        return;
    mean = atan2(refresh.sum_sin, refresh.sum_cos) / 6.283185307 * period;
    if (mean < 0)
        mean += period;
    /* how closely they kept together: 1 = all at the same place, 0 = all over the period */
    spread = sqrt(refresh.sum_sin * refresh.sum_sin + refresh.sum_cos * refresh.sum_cos) / refresh.seen;
    note("refresh: pictures handed over %.1f ms after a refresh of %.3f ms (kept together %.2f)", mean, period, spread);
    refresh.sum_sin = refresh.sum_cos = 0;
    refresh.seen = 0;
    refresh.noted_ms = at_ms;
}

#ifdef TVGPU_DEBUG_TOOLS
/* For finding out which place between two refreshes is the bad one: a number of milliseconds in
 * /tmp/tvgpu-phase moves every hand-over that much later (looked at once a second). Test builds only. */
static long long phase_test_us(void)
{
    static double looked_ms;
    static long long us;
    double t = now_ms();
    if (t - looked_ms > 1000.0) {
        FILE *f = fopen("/tmp/tvgpu-phase", "r");
        double ms = 0;
        long long was = us;
        looked_ms = t;
        us = f && fscanf(f, "%lf", &ms) == 1 && ms > -100 && ms < 100 ? (long long)(ms * 1000.0) : 0;
        if (f)
            fclose(f);
        if (us != was)
            note("refresh test: hand-overs moved %+.1f ms", us / 1000.0);
    }
    return us;
}
#else
static long long phase_test_us(void) { return 0; }
#endif

static void *sound_thread(void *arg)
{
    static const char *const devices[] = { "tvavs", "plug:sharespeakout" };
    int fd = *(int *)arg, i, r = -1;
    void *lib, *pcm = NULL;
    int (*pcm_open)(void **, const char *, int, int);
    int (*pcm_set_params)(void *, int, int, unsigned, unsigned, int, unsigned);
    long (*pcm_writei)(void *, const void *, unsigned long);
    int (*pcm_recover)(void *, int, int);
    int (*pcm_delay)(void *, long *);
    static unsigned char buf[192000];
    long long expect_us = 0;
    int have_expect = 0, sound_started = 0;
    double began_ms = now_ms();

    lib = dlopen("libasound.so.2", RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "tvgpu-helper: no sound library: %s\n", dlerror());
        return NULL;
    }
    *(void **)&pcm_open = dlsym(lib, "snd_pcm_open");
    *(void **)&pcm_set_params = dlsym(lib, "snd_pcm_set_params");
    *(void **)&pcm_writei = dlsym(lib, "snd_pcm_writei");
    *(void **)&pcm_recover = dlsym(lib, "snd_pcm_recover");
    *(void **)&pcm_delay = dlsym(lib, "snd_pcm_delay");
    if (!pcm_open || !pcm_set_params || !pcm_writei || !pcm_recover || !pcm_delay)
        return NULL;
    for (i = 0; i < 2 && !pcm; i++) {
        void *p = NULL;
        if (pcm_open(&p, devices[i], 0, 0) < 0)
            continue;
        /* 16-bit little-endian (2), interleaved (3), stereo, 48000 a second, about 100 ms of buffer */
        r = pcm_set_params(p, 2, 3, 2, 48000, 1, 100000);
        if (r >= 0)
            pcm = p;
    }
    if (!pcm) {
        fprintf(stderr, "tvgpu-helper: the TV's sound output could not be opened (%d)\n", r);
        return NULL;
    }
    {
        /* Against pops when reception falters. Where a stretch of sound is missing, the wave was cut off
         * in mid-swing and taken up again somewhere else, and that step is heard as a click. So one piece
         * of sound (a few hundredths of a second) is held back before it is played: if what arrives next
         * does not follow on from it, or nothing arrives, its end is faded out, and the next piece is
         * faded in. The same is done around the silence that gives pictures their margin back, and after
         * the sound output has run dry. The clock is taken from what has been played, so holding a piece
         * back changes nothing about when pictures are shown. */
        static unsigned char held[sizeof(buf)];
        unsigned held_size = 0;
        long long held_pts = 0;
        int fade_in_next = 1, ended = 0, was_damaged = 0;
        while (!ended) {
            unsigned char head[12];
            long long pts = 0;
            unsigned size = 0;
            int got = 0, follows = 1, damaged = 0;
            if (!stop_asked && read_all(fd, head, 12) == 0) {
                memcpy(&pts, head, 8);
                memcpy(&size, head + 8, 4);
                got = size <= sizeof(buf) && !(size & 3) && read_all(fd, buf, size) == 0;
            }
            if (!got)
                ended = 1;
            if (got && !sound_started) {
                if (!sound_may_start(pts, (long long)(size / 4) * 1000000 / 48000, began_ms))
                    continue;
                sound_started = 1;
                margin_wanted = 0;
            }
            if (got) {
                damaged = sound_damaged(pts != LLONG_MIN ? pts : have_expect ? expect_us : 0, (long long)(size / 4) * 1000000 / 48000);
                if (damaged && !was_damaged)
                    note("sound from a damaged stretch of the stream: silence in its place");
                was_damaged = damaged;
                /* a packet without a time, or one that follows on from the last, continues the count; a
                 * jump (a new programme stream, a gap in reception) restarts it from the packet's own time */
                follows = pts == LLONG_MIN || !have_expect || llabs(pts - expect_us) < 100000;
                if (pts == LLONG_MIN || (have_expect && llabs(pts - expect_us) < 100000))
                    pts = have_expect ? expect_us : 0;
                expect_us = pts + (long long)(size / 4) * 1000000 / 48000;
                have_expect = 1;
            }
            if (held_size) {
                unsigned done = 0;
                int cut = !got || !follows || margin_wanted || damaged;
                if (cut) {
                    sound_fade(held, held_size, 0);
                    fade_in_next = 1;
                }
                while (done < held_size && !stop_asked) {
                    unsigned long frames = (held_size - done) / 4;
                    long n, delay = 0;
                    if (frames > 960)
                        frames = 960;                       /* 20 ms at a time, so the clock is refreshed often */
                    n = pcm_writei(pcm, held + done, frames);
                    if (n < 0) {
                        if (pcm_recover(pcm, (int)n, 1) < 0)
                            return NULL;
                        sound_fade(held + done, held_size - done, 1);   /* the output had run dry: come back in softly */
                        continue;
                    }
                    done += (unsigned)n * 4;
                    if (pcm_delay(pcm, &delay) < 0 || delay < 0)
                        delay = 0;
                    pthread_mutex_lock(&sound_clock.lock);
                    /* written up to pts + done; what is being heard lags that by what still waits in the output */
                    sound_clock.pts_us = held_pts + (long long)(done / 4) * 1000000 / 48000 - (long long)delay * 1000000 / 48000;
                    sound_clock.at_ms = now_ms();
                    sound_clock.valid = 1;
                    pthread_mutex_unlock(&sound_clock.lock);
                }
                held_size = 0;
            }
            if (got && margin_wanted) {
                /* silence for the length of the margin; what is heard, and so the clock, is that much later */
                static const unsigned char quiet[960 * 4];
                int ms = getenv("TVGPU_MARGIN_MS") ? atoi(getenv("TVGPU_MARGIN_MS")) : START_MARGIN_MS, left;
                for (left = ms * 48; left > 0 && !stop_asked; ) {
                    long n = pcm_writei(pcm, quiet, left > 960 ? 960 : (unsigned long)left);
                    if (n < 0) {
                        if (pcm_recover(pcm, (int)n, 1) < 0)
                            break;
                        continue;
                    }
                    left -= (int)n;
                }
                note("sound paused %d ms: pictures had fallen behind it", ms);
                margin_wanted = 0;
                fade_in_next = 1;
            }
            if (got && damaged) {
                memset(buf, 0, size);               /* silence for its length, so the clock runs on */
                fade_in_next = 1;
            }
            if (got) {
                if (fade_in_next && !damaged)
                    sound_fade(buf, size, 1);
                if (!damaged)
                    fade_in_next = 0;
                memcpy(held, buf, size);
                held_size = size;
                held_pts = pts;
            }
        }
    }
    return NULL;
}

/* ---- a running record of anything irregular ----
 *
 * An occasional stutter cannot be caught by looking after the fact. So everything irregular in the timing
 * is written down as it happens, with the time of day, in the same log as the rest (stderr; the relay
 * keeps it in /tmp/hdhr-direct.log): a frame skipped, an uneven gap between pictures, a picture shown
 * late, a jump in the stream's times or in the sound clock, a wait for the decoder, a change of mind
 * about the kind of material. At most a dozen lines a second, so a bad patch cannot flood the log.
 */
#include <stdarg.h>
static void note(const char *fmt, ...)
{
    static time_t second;
    static int lines;
    struct timespec t;
    struct tm tm;
    char text[200];
    va_list ap;
    clock_gettime(CLOCK_REALTIME, &t);
    if (t.tv_sec != second) {
        second = t.tv_sec;
        lines = 0;
    }
    if (++lines > 12)
        return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    localtime_r(&t.tv_sec, &tm);
    fprintf(stderr, "tvgpu-helper: note %02d:%02d:%02d.%03d %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(t.tv_nsec / 1000000), text);
#ifdef TVGPU_DEBUG_TOOLS
    {
        /* The relay's log starts afresh at every channel change. A second copy that carries on across
         * channels (in memory, started again when it passes 2 MB) lets a whole evening be looked back on. */
        static FILE *all;
        if (!all) {
            all = fopen("/tmp/tvgpu-notes.log", "a");
            if (all && ftell(all) > 2 * 1024 * 1024) {
                fclose(all);
                all = fopen("/tmp/tvgpu-notes.log", "w");
            }
        }
        if (all) {
            fprintf(all, "%02d:%02d:%02d.%03d %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(t.tv_nsec / 1000000), text);
            fflush(all);
        }
    }
#endif
}

/* ---- telling film-style frames from interlaced ones ----
 *
 * A frame's two fields are either two moments 20 ms apart (interlaced video) or one moment (film and
 * 25-a-second material). On a coarse grid of points on bottom-field lines this pass measures how far the
 * point sticks out beyond the top-field lines above and below it, once with this frame's own value and
 * once with the previous frame's value at the same place, and whether the point changed between the
 * frames. Summed over the points that changed: for interlaced video the two sums are alike (both
 * pairings are 20 ms apart); for one-moment frames the first is far smaller (0.01 to 0.3 of the second,
 * measured on saved frames). The target is small, so reading it back costs little.
 */
static const char tvgpu_fs_film[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_y, u_yp;\n"
    "uniform vec2 u_step;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 g = ivec2(gl_FragCoord.xy);\n"
    "  ivec2 p = ivec2(g.x * int(u_step.x) + int(u_step.x) / 2, (g.y * int(u_step.y) + int(u_step.y) / 2) | 1);\n"
    "  float now = texelFetch(u_y, p, 0).r, old = texelFetch(u_yp, p, 0).r;\n"
    "  float a = texelFetch(u_y, p + ivec2(0, -1), 0).r, b = texelFetch(u_y, p + ivec2(0, 1), 0).r;\n"
    "  float lo = min(a, b), hi = max(a, b);\n"
    "  o = vec4(4.0 * max(max(lo - now, now - hi), 0.0), 4.0 * max(max(lo - old, old - hi), 0.0),\n"
    "           abs(now - old) > 0.016 ? 1.0 : 0.0, 1.0);\n"
    "}\n";

static struct {
    unsigned prog, fbo, tex;
    int u_y, u_yp, w, h;
    unsigned char *pixels;
    float score;                                    /* 0 = interlaced video, 1 = one-moment frames; eased */
    int film, frames, film_frames;
} film;

static void film_setup(int in_w, int in_h)
{
    int sx = in_w > 1000 ? 16 : 8, sy = in_h > 700 ? 16 : 8;
    film.w = in_w / sx;
    film.h = in_h / sy - 1;
    film.pixels = malloc((size_t)film.w * film.h * 4);
    film.tex = make_texture(13, film.w, film.h, 0, 0x2600);
    film.fbo = make_target(film.tex);
    film.prog = make_program(tvgpu_fs_film);
    glUseProgram(film.prog);
    film.u_y = glGetUniformLocation(film.prog, "u_y");
    film.u_yp = glGetUniformLocation(film.prog, "u_yp");
    glUniform2f(glGetUniformLocation(film.prog, "u_step"), (float)sx, (float)sy);
}

/* measures the frame now in brightness texture unit `cur` against the one before it; returns 1 while
 * the material is judged to be one-moment frames */
static int film_measure(int cur)
{
    unsigned now = 0, old = 0, n = 0;
    int i, count = film.w * film.h;
    if (!film.pixels)
        return 0;
    glBindFramebuffer(0x8D40, film.fbo);
    glViewport(0, 0, film.w, film.h);
    glUseProgram(film.prog);
    glUniform1i(film.u_y, cur);
    glUniform1i(film.u_yp, cur ^ 1);
    glDrawArrays(5, 0, 4);
    glReadPixels(0, 0, film.w, film.h, 0x1908, 0x1401, film.pixels);
    for (i = 0; i < count; i++)
        if (film.pixels[i * 4 + 2]) {
            now += film.pixels[i * 4];
            old += film.pixels[i * 4 + 1];
            n++;
        }
    /* a judgement needs enough of the picture to have changed; a still picture leaves it as it was */
    if (n >= (unsigned)count / 200 && old > 8 * n / 4) {
        float ratio = (float)now / (float)old;
        film.score = 0.75f * film.score + 0.25f * (ratio < 0.45f ? 1.0f : ratio > 0.7f ? 0.0f : film.score);
    }
    if (film.score > 0.6f)
        film.film = 1;
    else if (film.score < 0.4f)
        film.film = 0;
    film.frames++;
    film.film_frames += film.film;
    return film.film;
}

#ifdef TVGPU_DEBUG_TOOLS                            /* the checking tools: test builds only */
/* ---- saving pictures for checking ----
 *
 * `kill -USR1 <this program>` saves the next finished picture exactly as it was handed to the display,
 * so that deinterlacing, scaling and enhancement can be judged on a PC instead of from a photo of the
 * screen. A number in /tmp/tvgpu-save (1 to 8) asks for that many pictures in a row, since wrong field
 * order and judder only show from one picture to the next. Files go to /tmp (memory, not the TV's
 * small storage):
 *     /tmp/tvgpu-shot-<set>-<n>-f<field>-<width>x<height>.yuyv   the picture, packed Y U Y V (field: 0 top, 1 bottom)
 *     /tmp/tvgpu-shot-<set>-src-<y|u|v>-<k>-<width>x<height>.pgm   the decoded frames the pictures were
 *                                                       made from, one file a plane (hardware decoding)
 * Nothing is done until asked. When asked, the picture is read back from the graphics chip after it has
 * been shown (a few milliseconds; reading the display memory itself would be far slower, it is
 * uncached) and written to the file by a thread of its own.
 */
static volatile sig_atomic_t save_asked;
static void on_save(int sig) { (void)sig; save_asked = 1; }

struct save_job {
    char name[96];
    unsigned char *data;
    size_t size;
    int grey_w, grey_h;                             /* not 0: data is RGBA, of which the red goes out as a PGM */
};

static void *save_thread(void *arg)
{
    struct save_job *j = arg;
    FILE *f = fopen(j->name, "wb");
    if (f) {
        if (j->grey_w) {
            size_t i, n = (size_t)j->grey_w * j->grey_h;
            fprintf(f, "P5\n%d %d\n255\n", j->grey_w, j->grey_h);
            for (i = 0; i < n; i++)
                j->data[i] = j->data[i * 4];
            fwrite(j->data, 1, n, f);
        } else
            fwrite(j->data, 1, j->size, f);
        fclose(f);
        fprintf(stderr, "tvgpu-helper: saved %s\n", j->name);
    }
    free(j->data);
    free(j);
    return NULL;
}

/* reads back w x h RGBA pixels from the drawing target `fbo` and has them written to a file */
static void save_target(unsigned fbo, int w, int h, const char *name, int grey)
{
    struct save_job *j = calloc(1, sizeof(*j));
    pthread_t t;
    pthread_attr_t at;
    if (!j)
        return;
    j->size = (size_t)w * h * 4;
    j->data = malloc(j->size);
    if (!j->data) {
        free(j);
        return;
    }
    snprintf(j->name, sizeof(j->name), "%s", name);
    if (grey) {
        j->grey_w = w;
        j->grey_h = h;
    }
    glBindFramebuffer(0x8D40, fbo);
    glReadPixels(0, 0, w, h, 0x1908, 0x1401, j->data);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, save_thread, j) != 0) {
        free(j->data);
        free(j);
    }
}
#endif

/* ---- hardware decoding ("hw" mode) ----
 *
 * For HD the software decoder in the converter was the largest cost left (about one of the four
 * cores). In this mode the converter only takes the stream apart: it passes the compressed pictures on
 * untouched, each with its time (the same framing as the sound: 8 bytes of time, 4 of length, the
 * data), on the descriptor named by TVGPU_VIDEO_FD. This program hands them to the TV's hardware
 * decoder (/dev/video1, a standard V4L2 decoder; the recipe is from the TV project's video/hwdec.c):
 *
 *   - all buffers are dma-bufs from the TV's memory pools: stream data from "mtk_vdec_es", pictures
 *     from "mtk_vdec_fb";
 *   - every picture buffer must be queued with a second, "general" buffer (from "mtk_shm_buf_vdec"),
 *     whose descriptor goes in the reserved field: without it the driver refuses the buffer;
 *   - decoded pictures come out in showing order (after the first few of a stream), in MediaTek's
 *     block layout: brightness in blocks 16 wide and 32 high, then colour (U and V in turn) in blocks
 *     16 bytes wide and 16 high, in one run of bytes.
 *
 * The graphics chip reads a decoded picture where it lies (the buffer imported as a one-byte-a-texel
 * picture 1920 wide) and unpacks it into the same three textures a software-decoded frame is uploaded
 * to, so everything after that is unchanged. Compressed pictures wait in a queue here (broadcasts send
 * a picture about a second before its sound); the decoder is only given more while fewer than
 * HW_READY decoded pictures are waiting to be shown.
 */
#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>

#define HW_IN 4
#define HW_IN_SIZE (2u << 20)
#define HW_OUT_MAX 16
#define HW_PACKETS 192
#define HW_READY 4

struct hw_heap_request {
    unsigned long long len;
    unsigned fd, fd_flags;
    unsigned long long heap_flags;
};
#define HW_HEAP_ALLOC _IOWR('H', 0x0, struct hw_heap_request)

static struct {
    int fd, video_fd;
    struct { int fd; void *start; int free_; } in[HW_IN];
    struct { int fd, general; unsigned len; unsigned tex; } out[HW_OUT_MAX];
    int nout, capture_on;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    struct { long long pts; unsigned size; unsigned char *data; } pkt[HW_PACKETS];
    int pkt_head, pkt_count;
    struct { int index; long long pts; int field; } ready[HW_OUT_MAX];
    int ready_head, ready_count;
    volatile sig_atomic_t failed;
    int opened;
    long long last_pts;
    int have_last;
    unsigned prog, fbo_y[2], fbo_u, fbo_v;
    int u_what;
    int in_w, in_h;                                 /* the picture size expected (from the command line) */
    int row, ysize;                                 /* bytes in a row of the decoder's picture; bytes of brightness */
    int pitch;                                      /* the width the buffer is imported at for the graphics chip */
    int coffset;                                    /* where the colour starts in the buffer */
    unsigned codec;
    void *display;
    int fed, got, dropped;
} hw;

#ifdef TVGPU_DEBUG_TOOLS                            /* the checking tools: test builds only */
/* ---- the last few seconds, kept ----
 *
 * A fault that comes and goes is over by the time anyone can ask for a capture. So the decoded frames
 * of the last few seconds are kept in memory all the time, exactly as the decoder made them (a plain
 * copy of each frame's bytes when its buffer goes back to the decoder: under a millisecond for SD).
 * `kill -USR2` writes them out, oldest first, to /tmp/tvgpu-rec.bin: a text line
 * "TVREC <width> <height> <row bytes> <colour offset> <bytes a frame> <frames>", then for each frame its
 * time (8 bytes, microseconds), its field order (4 bytes: 0 top first, 1 bottom first, -1 whole) and
 * its bytes. tools/rec.py fetches and unpacks them. SD only unless TVGPU_RECORD_HD is set (HD frames
 * are five times the size, so far fewer fit and copying them costs more).
 */
static struct {
    unsigned char *mem;
    long long *pts;
    int *field;
    void *map[HW_OUT_MAX];
    int n, at, count;
    size_t fsize;
    volatile sig_atomic_t dumping;
} rec;
static volatile sig_atomic_t rec_asked;
static void on_record(int sig) { (void)sig; rec_asked = 1; }

static void rec_setup(void)
{
    if (getenv("TVGPU_NOREC") || (hw.in_h > 576 && !getenv("TVGPU_RECORD_HD")))
        return;
    rec.fsize = (size_t)hw.coffset + hw.ysize / 2;
    rec.n = hw.in_h > 576 ? 40 : 150;
    rec.mem = malloc(rec.fsize * rec.n);
    rec.pts = calloc(rec.n, sizeof(*rec.pts));
    rec.field = calloc(rec.n, sizeof(*rec.field));
    if (!rec.mem || !rec.pts || !rec.field)
        rec.mem = NULL;
}

static void rec_keep(int index, const struct command *c)
{
    if (!rec.mem || rec.dumping)
        return;
    if (!rec.map[index]) {
        rec.map[index] = mmap(NULL, rec.fsize, PROT_READ, MAP_SHARED, hw.out[index].fd, 0);
        if (rec.map[index] == MAP_FAILED) {
            rec.map[index] = NULL;
            rec.mem = NULL;                         /* cannot read the decoder's memory: no recording */
            return;
        }
    }
    memcpy(rec.mem + (size_t)rec.at * rec.fsize, rec.map[index], rec.fsize);
    rec.pts[rec.at] = c->pts_us;
    rec.field[rec.at] = c->field[0];
    rec.at = (rec.at + 1) % rec.n;
    if (rec.count < rec.n)
        rec.count++;
}

static void *rec_thread(void *arg)
{
    FILE *f = fopen("/tmp/tvgpu-rec.tmp", "wb");
    int i, first = (rec.at - rec.count + rec.n) % rec.n;
    (void)arg;
    if (f) {
        fprintf(f, "TVREC %d %d %d %d %u %d\n", hw.in_w, hw.in_h, hw.row, hw.coffset, (unsigned)rec.fsize, rec.count);
        for (i = 0; i < rec.count; i++) {
            int k = (first + i) % rec.n;
            fwrite(&rec.pts[k], 8, 1, f);
            fwrite(&rec.field[k], 4, 1, f);
            fwrite(rec.mem + (size_t)k * rec.fsize, 1, rec.fsize, f);
        }
        fclose(f);
        rename("/tmp/tvgpu-rec.tmp", "/tmp/tvgpu-rec.bin");
        note("the last %d frames written to /tmp/tvgpu-rec.bin", rec.count);
    }
    rec.dumping = 0;
    return NULL;
}

static void rec_dump(void)
{
    pthread_t t;
    pthread_attr_t at;
    if (!rec.mem || rec.dumping || !rec.count)
        return;
    rec.dumping = 1;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, rec_thread, NULL) != 0)
        rec.dumping = 0;
}
#endif

static const char tvgpu_fs_unpack[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform sampler2D u_buf;\n"
    "uniform int u_what;\n"                         /* 0 brightness at full size, 1 U and 2 V at half size */
    "uniform int u_row, u_ysize, u_pitch;\n"                 /* bytes in a picture row; bytes of brightness */
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  int a;\n"
    "  if (u_what == 0)\n"
    "    a = (p.y / 32) * (u_row * 32) + (p.x / 16) * 512 + (p.y % 32) * 16 + (p.x % 16);\n"
    "  else\n"
    "    a = u_ysize + (p.y / 16) * (u_row * 16) + (p.x / 8) * 256 + (p.y % 16) * 16 + (p.x % 8) * 2 + (u_what - 1);\n"
    "  o = vec4(texelFetch(u_buf, ivec2(a % u_pitch, a / u_pitch), 0).r, 0.0, 0.0, 1.0);\n"
    "}\n";

static int hw_heap(const char *heap, unsigned len)
{
    char path[96];
    struct hw_heap_request r;
    int h, ret;
    snprintf(path, sizeof(path), "/dev/dma_heap/%s", heap);
    h = open(path, O_RDWR);
    if (h < 0)
        return -1;
    memset(&r, 0, sizeof(r));
    r.len = (len + 4095) & ~4095u;
    r.fd_flags = O_RDWR | O_CLOEXEC;
    ret = ioctl(h, HW_HEAP_ALLOC, &r);
    close(h);
    return ret < 0 ? -1 : (int)r.fd;
}

static void hw_fail(const char *what)
{
    fprintf(stderr, "tvgpu-helper: hardware decoder: %s (%s)\n", what, strerror(errno));
    hw.failed = 1;
    stop_asked = 1;
}

static void hw_wait(void)                           /* with hw.lock held: until something changes, or 100 ms */
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += 100000000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_nsec -= 1000000000;
        t.tv_sec++;
    }
    pthread_cond_timedwait(&hw.changed, &hw.lock, &t);
}

/* takes the compressed pictures from the converter into the queue */
static int hw_first_noted;

static void *hw_reader(void *arg)
{
    (void)arg;
    for (;;) {
        unsigned char head[12];
        long long pts;
        unsigned size;
        unsigned char *data;
        if (read_all(hw.video_fd, head, 12) != 0)
            break;
        memcpy(&pts, head, 8);
        memcpy(&size, head + 8, 4);
        if (size == 0 || size > 16u << 20)
            break;                                  /* lost our place in the stream */
        data = malloc(size);
        if (!data || read_all(hw.video_fd, data, size) != 0)
            break;
        if (!hw_first_noted) {
            hw_first_noted = 1;
            note("start: first video arrives from the converter");
        }
        if (size > HW_IN_SIZE) {                    /* larger than a decoder buffer: cannot be a picture */
            free(data);
            continue;
        }
        pthread_mutex_lock(&hw.lock);
        while (hw.pkt_count == HW_PACKETS && !stop_asked)
            hw_wait();
        if (!stop_asked) {
            int at = (hw.pkt_head + hw.pkt_count) % HW_PACKETS;
            hw.pkt[at].pts = pts;
            hw.pkt[at].size = size;
            hw.pkt[at].data = data;
            hw.pkt_count++;
            pthread_cond_broadcast(&hw.changed);
        }
        pthread_mutex_unlock(&hw.lock);
        if (stop_asked)
            break;
    }
    stop_asked = 1;                                 /* the converter has gone: nothing more will come */
    return NULL;
}

/* hands a picture buffer (back) to the decoder */
static int hw_release(int index)
{
    struct v4l2_buffer b;
    struct v4l2_plane pl[1];
    memset(&b, 0, sizeof(b));
    memset(pl, 0, sizeof(pl));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_DMABUF;
    b.index = index;
    b.m.planes = pl;
    b.length = 1;
    pl[0].m.fd = hw.out[index].fd;
    pl[0].length = hw.out[index].len;
    b.reserved = (unsigned)hw.out[index].general;
    return ioctl(hw.fd, VIDIOC_QBUF, &b);
}

/* the decoder has seen the start of the stream and says what its pictures are like */
static void hw_pictures_start(void)
{
    struct v4l2_format fo;
    struct v4l2_requestbuffers rb;
    struct v4l2_control c;
    int i, type, min = 6;
    memset(&fo, 0, sizeof(fo));
    fo.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(hw.fd, VIDIOC_G_FMT, &fo) < 0) { hw_fail("reading the picture layout failed"); return; }
    /* The decoder's picture is the stream's size rounded up to whole blocks (1920x1088 for 1080 lines; 736x576 for 720x576;
     * the width goes up to a multiple of 32). Brightness takes rows of blocks 32 high, so its bytes are row x height rounded
     * up to 32; the colour follows straight after. */
    hw.row = (int)fo.fmt.pix_mp.width;
    hw.ysize = hw.row * (int)((fo.fmt.pix_mp.height + 31) & ~31u);
    hw.pitch = (hw.row + 63) & ~63;
    /* The colour does not start straight after the brightness but at the next 8192-byte boundary. For
     * 1920x1088 the brightness ends on one; for other sizes it does not (736x576 ends 2048 bytes
     * short), and colour read from the wrong place shows as a colour ghost to one side. The rule holds
     * for every size tried: docs/sixty.md lists them. */
    hw.coffset = (hw.ysize + 8191) & ~8191;
    fprintf(stderr, "tvgpu-helper: hardware decoder: pictures are %ux%u, layout %.4s, %u bytes\n",
            fo.fmt.pix_mp.width, fo.fmt.pix_mp.height, (const char *)&fo.fmt.pix_mp.pixelformat, fo.fmt.pix_mp.plane_fmt[0].sizeimage);
    if (hw.in_w == 0) {
        /* The source's size was not given (0 0): it is the stream's own. The decoder's picture is that
         * size rounded up to whole blocks, so the part that is really picture is asked for; if the
         * decoder will not say, the rounded size is used, less the eight spare lines of a 1080-line one. */
        struct v4l2_selection sel;
        int w = (int)fo.fmt.pix_mp.width, h = (int)fo.fmt.pix_mp.height == 1088 ? 1080 : (int)fo.fmt.pix_mp.height;
        const char *how = "from the decoder's picture size";
        int t, kinds[2] = { V4L2_BUF_TYPE_VIDEO_CAPTURE, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
        for (t = 0; t < 2; t++) {
            memset(&sel, 0, sizeof(sel));
            sel.type = kinds[t];
            sel.target = V4L2_SEL_TGT_COMPOSE;
            if (ioctl(hw.fd, VIDIOC_G_SELECTION, &sel) == 0 && sel.r.width >= 16 && sel.r.height >= 16 &&
                sel.r.width <= fo.fmt.pix_mp.width && sel.r.height <= fo.fmt.pix_mp.height &&
                sel.r.width + 63 >= fo.fmt.pix_mp.width && sel.r.height + 31 >= fo.fmt.pix_mp.height) {
                w = (int)sel.r.width;
                h = (int)sel.r.height;
                how = "as the decoder reports the visible part";
                break;
            }
        }
        hw.in_w = w & ~1;
        hw.in_h = h & ~1;
        fprintf(stderr, "tvgpu-helper: hardware decoder: the stream's pictures are %dx%d (%s)\n", hw.in_w, hw.in_h, how);
    }
    if ((int)fo.fmt.pix_mp.width < hw.in_w || (int)fo.fmt.pix_mp.width > hw.in_w + 63 || (fo.fmt.pix_mp.width & 15) || (int)fo.fmt.pix_mp.height < hw.in_h || (int)fo.fmt.pix_mp.height > hw.in_h + 31 ||
        fo.fmt.pix_mp.num_planes != 1 || fo.fmt.pix_mp.pixelformat != v4l2_fourcc('M', '2', '1', 'S') ||
        fo.fmt.pix_mp.plane_fmt[0].sizeimage < (unsigned)(hw.coffset + hw.ysize / 2)) {
        fprintf(stderr, "tvgpu-helper: hardware decoder: not the %dx%d M21S pictures expected: stopping\n", hw.in_w, hw.in_h);
        hw.failed = 1;
        stop_asked = 1;
        return;
    }
    memset(&c, 0, sizeof(c));
    c.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    if (ioctl(hw.fd, VIDIOC_G_CTRL, &c) == 0)
        min = c.value;
    hw.nout = min + HW_READY + 2;
    if (hw.nout > HW_OUT_MAX)
        hw.nout = HW_OUT_MAX;
    memset(&rb, 0, sizeof(rb));
    rb.count = hw.nout;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(hw.fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 1) { hw_fail("asking for picture buffers failed"); return; }
    if ((int)rb.count < hw.nout)
        hw.nout = rb.count;
    for (i = 0; i < hw.nout; i++) {
        hw.out[i].len = fo.fmt.pix_mp.plane_fmt[0].sizeimage;
        hw.out[i].fd = hw_heap("mtk_vdec_fb", hw.out[i].len);
        hw.out[i].general = hw_heap("mtk_shm_buf_vdec", 1u << 20);
        if (hw.out[i].fd < 0 || hw.out[i].general < 0) { hw_fail("no memory for a picture buffer"); return; }
        if (hw_release(i) < 0) { hw_fail("giving a picture buffer failed"); return; }
    }
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(hw.fd, VIDIOC_STREAMON, &type) < 0) { hw_fail("starting the picture side failed"); return; }
    hw.capture_on = 1;
#ifdef TVGPU_DEBUG_TOOLS
    rec_setup();                                    /* without it nothing is kept, and no memory is taken for it */
#endif
    note("started: %dx%d source, hardware decoding", hw.in_w, hw.in_h);
    fprintf(stderr, "tvgpu-helper: hardware decoder running, %d picture buffers\n", hw.nout);
}

/* feeds the decoder and collects what it finishes */
static void *hw_thread(void *arg)
{
    (void)arg;
    while (!stop_asked) {
        struct pollfd pfd = { hw.fd, POLLIN | POLLPRI | POLLERR, 0 };
        int i;
        for (;;) {                                  /* give it more to do, while few pictures are waiting */
            long long pts = 0;
            unsigned size = 0;
            unsigned char *data = NULL;
            struct v4l2_buffer b;
            struct v4l2_plane pl[1];
            for (i = 0; i < HW_IN && !hw.in[i].free_; i++)
                ;
            if (i == HW_IN)
                break;
            pthread_mutex_lock(&hw.lock);
            if (hw.pkt_count > 0 && hw.ready_count < HW_READY) {
                pts = hw.pkt[hw.pkt_head].pts;
                size = hw.pkt[hw.pkt_head].size;
                data = hw.pkt[hw.pkt_head].data;
                hw.pkt_head = (hw.pkt_head + 1) % HW_PACKETS;
                hw.pkt_count--;
                pthread_cond_broadcast(&hw.changed);
            }
            pthread_mutex_unlock(&hw.lock);
            if (!data)
                break;
            memcpy(hw.in[i].start, data, size);
            free(data);
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.index = i;
            b.m.planes = pl;
            b.length = 1;
            pl[0].m.fd = hw.in[i].fd;
            pl[0].length = HW_IN_SIZE;
            pl[0].bytesused = size;
            if (pts > 0) {
                b.timestamp.tv_sec = (long)(pts / 1000000);
                b.timestamp.tv_usec = (long)(pts % 1000000);
            }
            if (ioctl(hw.fd, VIDIOC_QBUF, &b) < 0) { hw_fail("handing over stream data failed"); return NULL; }
            hw.in[i].free_ = 0;
            hw.fed++;
        }
        poll(&pfd, 1, 5);
        if (pfd.revents & POLLPRI) {
            struct v4l2_event ev;
            while (ioctl(hw.fd, VIDIOC_DQEVENT, &ev) == 0) {
                if (ev.type != V4L2_EVENT_SOURCE_CHANGE)
                    continue;
                if (hw.capture_on) {
                    fprintf(stderr, "tvgpu-helper: hardware decoder: the picture size changed mid-stream: stopping\n");
                    hw.failed = 1;
                    stop_asked = 1;
                    return NULL;
                }
                hw_pictures_start();
                if (hw.failed)
                    return NULL;
            }
        }
        for (;;) {                                  /* used stream buffers come back */
            struct v4l2_buffer b;
            struct v4l2_plane pl[1];
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.m.planes = pl;
            b.length = 1;
            if (ioctl(hw.fd, VIDIOC_DQBUF, &b) < 0)
                break;
            if (b.index < HW_IN)
                hw.in[b.index].free_ = 1;
        }
        while (hw.capture_on) {                     /* decoded pictures come out */
            struct v4l2_buffer b;
            struct v4l2_plane pl[1];
            memset(&b, 0, sizeof(b));
            memset(pl, 0, sizeof(pl));
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            b.memory = V4L2_MEMORY_DMABUF;
            b.m.planes = pl;
            b.length = 1;
            if (ioctl(hw.fd, VIDIOC_DQBUF, &b) < 0)
                break;
            if ((int)b.index >= hw.nout)
                continue;
            if (!pl[0].bytesused) {                 /* an empty one: nothing to show, give it straight back */
                hw_release(b.index);
                continue;
            }
            pthread_mutex_lock(&hw.lock);
            if (hw.ready_count < HW_OUT_MAX) {
                int at = (hw.ready_head + hw.ready_count) % HW_OUT_MAX;
                hw.ready[at].index = b.index;
                hw.ready[at].pts = (long long)b.timestamp.tv_sec * 1000000 + b.timestamp.tv_usec;
                hw.ready[at].field = b.field;
                hw.ready_count++;
                hw.got++;
            }
            pthread_cond_broadcast(&hw.changed);
            pthread_mutex_unlock(&hw.lock);
        }
    }
    return NULL;
}

/* ---- the stream's picture rate ----
 *
 * Nothing tells the helper how many pictures a second a channel sends, and it differs by country: 25
 * frames (50 fields) where broadcasts follow the 50 Hz mains, 29.97 frames (59.94 fields) elsewhere, and
 * either may send whole frames 50 or 59.94 times a second instead (720p). The decoder's own time stamps
 * say it: the time from one frame to the next is the frame period. Every timing follows from that
 * (nothing is fixed at 40 ms or 20 ms):
 *   rate.frame_us     one frame to the next
 *   rate.pictures     pictures shown for each frame: 2 for interlaced frames (one for each field) and
 *                     for slow whole frames (25 or 29.97 a second: shown twice), 1 for whole frames
 *                     coming 50 or 59.94 times a second
 *   rate.step_us      one shown picture to the next
 *   rate.display      what the TV's display is told, pictures a second x 1000: 50000 or 59940
 * It starts as 25 interlaced frames a second, which is what the helper was built on, and is set from the
 * first two frames before the first picture is shown; after that it is only corrected when several
 * frames in a row agree on something else. Streams made from film send some frames for three fields'
 * time and some for two: the shorter step is the period, and the longer frames simply stay on screen.
 * TVGPU_RATE (frames a second, for example 29.97) fixes it instead, for tests. */
static struct {
    long long frame_us, step_us;
    int pictures;
    unsigned display;
    int fixed, known;
    long long recent[8];
    int n_recent;
} rate = { 40000, 20000, 2, 50000, 0, 0, { 0 }, 0 };

/* the frame period a step between two frames stands for: the nearest broadcast rate, or 0 for none */
static long long rate_snap(long long d)
{
    static const long long known[] = { 16683, 20000, 33367, 40000, 41708 };
    int i;
    for (i = 0; i < 5; i++)
        if (d > known[i] - known[i] / 40 && d < known[i] + known[i] / 40)
            return known[i];
    return 0;
}

static void rate_set(long long frame_us)
{
    rate.frame_us = frame_us;
    rate.pictures = frame_us < 30000 ? 1 : 2;       /* frames coming 50 or 59.94 times a second are whole frames */
    rate.step_us = frame_us / rate.pictures;
    rate.display = rate.step_us > 18500 ? 50000 : 59940;
    if (getenv("TVGPU_DISPLAY_RATE"))
        rate.display = (unsigned)atoi(getenv("TVGPU_DISPLAY_RATE"));
    rate.known = 1;
}

/* one more step between frames: has the stream settled on a period other than the one in use? */
static long long rate_watch(long long d)
{
    long long best = 0;
    int i, k;
    rate.recent[rate.n_recent++ % 8] = rate_snap(d);
    for (i = 0; i < 8 && i < rate.n_recent; i++) {
        int same = 0;
        if (!rate.recent[i])
            continue;
        for (k = 0; k < 8 && k < rate.n_recent; k++)
            same += rate.recent[k] == rate.recent[i];
        if (same >= 3 && (!best || rate.recent[i] < best))
            best = rate.recent[i];
    }
    return best;
}

/* The time stamps of the pictures after the one just taken: up to `want` of them, waiting up to about
 * 250 ms for the decoder to have them. Returns how many. */
static int hw_peek(long long *pts, int want)
{
    double from = now_ms();
    int have = 0, i;
    pthread_mutex_lock(&hw.lock);
    while (hw.ready_count < want && !stop_asked && now_ms() - from < 250.0)
        hw_wait();
    for (i = 0; i < want && i < hw.ready_count; i++)
        pts[have++] = hw.ready[(hw.ready_head + i) % HW_OUT_MAX].pts;
    pthread_mutex_unlock(&hw.lock);
    return have;
}

/* the next picture to show: its times and which buffer it is in. -1 when there will be no more. */
static int hw_next(struct command *c, int *index)
{
    for (;;) {
        int idx, field;
        long long pts;
        pthread_mutex_lock(&hw.lock);
        while (hw.ready_count == 0 && !stop_asked)
            hw_wait();
        if (stop_asked) {
            pthread_mutex_unlock(&hw.lock);
            return -1;
        }
        idx = hw.ready[hw.ready_head].index;
        pts = hw.ready[hw.ready_head].pts;
        field = hw.ready[hw.ready_head].field;
        hw.ready_head = (hw.ready_head + 1) % HW_OUT_MAX;
        hw.ready_count--;
        pthread_mutex_unlock(&hw.lock);
        if (pts == 0 && hw.have_last)
            pts = hw.last_pts + rate.frame_us;
        /* At the start of a stream the decoder puts out a few pictures that belong before the first
         * complete one; they are out of order and broken. Anything not later than the last is dropped. */
        if (hw.have_last && pts <= hw.last_pts && hw.last_pts - pts < 2000000) {
            hw_release(idx);
            hw.dropped++;
            continue;
        }
        hw.last_pts = pts;
        hw.have_last = 1;
        c->pts_us = pts;
        if (field == V4L2_FIELD_NONE)
            c->field[0] = c->field[1] = -1;
        else if (field == V4L2_FIELD_INTERLACED_BT || field == V4L2_FIELD_SEQ_BT) {
            c->field[0] = 1;
            c->field[1] = 0;
        } else {
            c->field[0] = 0;
            c->field[1] = 1;
        }
        *index = idx;
        return 0;
    }
}

/* the graphics chip unpacks the decoded picture into the frame textures (brightness `cur`, U, V) */
static int hw_unpack(int index, int cur)
{
    if (!hw.out[index].tex) {
        /* The buffer is only a run of bytes to the shader, so the width it is imported at need not be the
         * picture's row length: the graphics library refused 736 (SD), and takes a multiple of 64. */
        int attrs[] = { 0x3057, hw.pitch, 0x3056, (hw.coffset + hw.ysize / 2 + hw.pitch - 1) / hw.pitch, 0x3271, 0x20203852 /* 'R8  ': one byte a texel */,
                        0x3272, hw.out[index].fd, 0x3273, 0, 0x3274, hw.pitch, 0x3038 };
        void *image = eglCreateImageKHR(hw.display, NULL, 0x3270, NULL, attrs);
        if (!image) {
            fprintf(stderr, "tvgpu-helper: hardware decoder: the graphics chip refused a picture buffer\n");
            hw.failed = 1;
            stop_asked = 1;
            return -1;
        }
        glGenTextures(1, &hw.out[index].tex);
        glActiveTexture(0x84CC);
        glBindTexture(0x0DE1, hw.out[index].tex);
        glTexParameteri(0x0DE1, 0x2801, 0x2600);
        glTexParameteri(0x0DE1, 0x2800, 0x2600);
        glEGLImageTargetTexture2DOES(0x0DE1, image);
    }
    glActiveTexture(0x84CC);
    glBindTexture(0x0DE1, hw.out[index].tex);
    glUseProgram(hw.prog);
    glUniform1i(glGetUniformLocation(hw.prog, "u_row"), hw.row);
    glUniform1i(glGetUniformLocation(hw.prog, "u_pitch"), hw.pitch);
    glUniform1i(glGetUniformLocation(hw.prog, "u_ysize"), hw.coffset);
    glBindFramebuffer(0x8D40, hw.fbo_y[cur]);
    glViewport(0, 0, hw.in_w, hw.in_h);
    glUniform1i(hw.u_what, 0);
    glDrawArrays(5, 0, 4);
    glBindFramebuffer(0x8D40, hw.fbo_u);
    glViewport(0, 0, hw.in_w / 2, hw.in_h / 2);
    glUniform1i(hw.u_what, 1);
    glDrawArrays(5, 0, 4);
    glBindFramebuffer(0x8D40, hw.fbo_v);
    glUniform1i(hw.u_what, 2);
    glDrawArrays(5, 0, 4);
    return 0;
}

static unsigned hw_target(unsigned tex)
{
    unsigned fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(0x8D40, fbo);
    glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
    return glCheckFramebufferStatus(0x8D40) == 0x8CD5 ? fbo : 0;
}

static int hw_open(int in_w, int in_h, const char *codec);

/* The part of starting the decoder that draws: the program that unpacks its pictures and the frame
 * textures as targets. Opens the decoder too, unless that was done first to learn the source's size. */
static int hw_start(void *display, const unsigned *ty, unsigned tu, unsigned tv, int in_w, int in_h, const char *codec)
{
    hw.display = display;
    *(void **)&eglCreateImageKHR = dlsym(mali, "eglCreateImageKHR");
    *(void **)&glEGLImageTargetTexture2DOES = dlsym(mali, "glEGLImageTargetTexture2DOES");
    *(void **)&glFinish = dlsym(mali, "glFinish");
    if (!eglCreateImageKHR || !glEGLImageTargetTexture2DOES || !glFinish) {
        fprintf(stderr, "tvgpu-helper: the graphics library cannot take in outside memory\n");
        return -1;
    }
    hw.prog = make_program(tvgpu_fs_unpack);
    glUseProgram(hw.prog);
    glUniform1i(glGetUniformLocation(hw.prog, "u_buf"), 12);
    hw.u_what = glGetUniformLocation(hw.prog, "u_what");
    hw.fbo_y[0] = hw_target(ty[0]);
    hw.fbo_y[1] = hw_target(ty[1]);
    hw.fbo_u = hw_target(tu);
    hw.fbo_v = hw_target(tv);
    if (!hw.fbo_y[0] || !hw.fbo_y[1] || !hw.fbo_u || !hw.fbo_v) {
        fprintf(stderr, "tvgpu-helper: the frame textures cannot be drawn into\n");
        return -1;
    }
    return hw.opened ? 0 : hw_open(in_w, in_h, codec);
}

/* The part that does not draw: the decoder itself and the two threads that feed it and collect from it.
 * in_w and in_h are the source's size, or 0 0 to take it from the stream (hw.in_w and hw.in_h are then
 * set once the decoder has seen the start of the stream: wait for hw.capture_on). */
static int hw_open(int in_w, int in_h, const char *codec)
{
    struct v4l2_format fi;
    struct v4l2_requestbuffers rb;
    struct v4l2_event_subscription sub;
    pthread_t reader, decoder;
    int i, type;

    hw.opened = 1;
    hw.in_w = in_w;
    hw.in_h = in_h;
    hw.codec = codec && !strcmp(codec, "mpeg2") ? V4L2_PIX_FMT_MPEG2 : V4L2_PIX_FMT_H264;
    hw.video_fd = getenv("TVGPU_VIDEO_FD") ? atoi(getenv("TVGPU_VIDEO_FD")) : -1;
    if (hw.video_fd < 0) {
        fprintf(stderr, "tvgpu-helper: hardware decoding needs TVGPU_VIDEO_FD\n");
        return -1;
    }
    hw.fd = open("/dev/video1", O_RDWR | O_NONBLOCK);
    if (hw.fd < 0) {
        fprintf(stderr, "tvgpu-helper: cannot open the hardware decoder: %s\n", strerror(errno));
        return -1;
    }
    memset(&fi, 0, sizeof(fi));
    fi.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    fi.fmt.pix_mp.pixelformat = hw.codec;
    fi.fmt.pix_mp.num_planes = 1;
    fi.fmt.pix_mp.plane_fmt[0].sizeimage = HW_IN_SIZE;
    if (ioctl(hw.fd, VIDIOC_S_FMT, &fi) < 0) { hw_fail("setting the stream kind failed"); return -1; }
    memset(&sub, 0, sizeof(sub));
    sub.type = V4L2_EVENT_SOURCE_CHANGE;
    if (ioctl(hw.fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) { hw_fail("asking to be told the picture size failed"); return -1; }
    memset(&rb, 0, sizeof(rb));
    rb.count = HW_IN;
    rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    rb.memory = V4L2_MEMORY_DMABUF;
    if (ioctl(hw.fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < HW_IN) { hw_fail("asking for stream buffers failed"); return -1; }
    for (i = 0; i < HW_IN; i++) {
        hw.in[i].fd = hw_heap("mtk_vdec_es", HW_IN_SIZE);
        hw.in[i].start = hw.in[i].fd < 0 ? MAP_FAILED : mmap(NULL, HW_IN_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, hw.in[i].fd, 0);
        if (hw.in[i].start == MAP_FAILED) { hw_fail("no memory for a stream buffer"); return -1; }
        hw.in[i].free_ = 1;
    }
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (ioctl(hw.fd, VIDIOC_STREAMON, &type) < 0) { hw_fail("starting the stream side failed"); return -1; }
    hw.failed = 0;
    pthread_mutex_init(&hw.lock, NULL);
    pthread_cond_init(&hw.changed, NULL);
    pthread_create(&reader, NULL, hw_reader, NULL);
    pthread_create(&decoder, NULL, hw_thread, NULL);
    return 0;
}

static void hw_stop(void)
{
    int type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (hw.fd <= 0)
        return;
    ioctl(hw.fd, VIDIOC_STREAMOFF, &type);
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    ioctl(hw.fd, VIDIOC_STREAMOFF, &type);
    close(hw.fd);
    hw.fd = -1;
    fprintf(stderr, "tvgpu-helper: hardware decoder: %d pieces in, %d pictures out, %d dropped at the start\n", hw.fed, hw.got, hw.dropped);
}

int main(int argc, char **argv)
{
    static const char *const names[] = { "libmali.so", "/vendor/lib/libmali.so", "/usr/lib/libmali.so", "/system/lib/libmali.so" };
    static const int want[] = { 0x3033, 0x0001, 0x3040, 0x0040, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038 };
    static const int size[] = { 0x3057, 16, 0x3056, 16, 0x3038 };
    double size_from = 0;
    int size_pending = 0;
    static const int v3[] = { 0x3098, 3, 0x3038 };
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    int in_w, in_h, w, h, fd, count = 0, cur = 0, have_prev = 0, i;
    float sharp;
    size_t in_size, out_size;
    unsigned char *shm, *out;
    void *display, *config = NULL, *surface, *context;
    unsigned ty[2], tu, tv, t_deint, t_tall, t_pack, fbo_deint, fbo_tall, fbo_pack, p_deint, p_scale, p_pack;
    int u_y, u_yp, u_field, u_have_prev;
    int fields[2], frame_no = 0;
    struct command command;
    int direct = argc > 7 && !strcmp(argv[7], "display"), next = 0, same_size = 0;
    unsigned t_yuyv, fbo_yuyv = 0, p_yuyv = 0, fbo_out[DISP_PICTURES] = { 0 };
    int straight = 0;                               /* the graphics chip draws into the display memory itself */
    int hw_mode = argc >= 4 && !strcmp(argv[1], "hw"), hw_index = -1;
    const char *hw_codec = hw_mode && argc > 6 ? argv[6] : "h264";
#ifdef TVGPU_DEBUG_TOOLS
    int save_left = 0, save_set = 0, save_n = 0, save_srcn = 0;
#endif
    int u_film = -1, is_film = 0, rec_film = 0;
    float shape_x = 0.0f, shape_w = 0.0f;
    long long rec_pts = 0, rec_clock_us = 0;
    double rec_clock_ms = 0, rec_flip_ms = 0, flip_max = 0, flip_sum = 0;
    int dropped_late = 0;                           /* pictures left out because they had missed their place */
#ifdef TVGPU_DEBUG_TOOLS
    long long save_src_pts = -1;
#endif
    int enhance = 0, ck = 0, have_clean = 0, u_scale_src = -1, u_clean_src = -1, u_clean_prev = -1, u_clean_have = -1;
    unsigned t_clean[2], fbo_clean[2] = { 0, 0 }, t_full, fbo_full = 0, p_clean = 0, p_wide = 0, p_sharp = 0;
    int timing = getenv("TVGPU_TIMES") != NULL, frames = 0;
    double t_wait = 0, t_up = 0, t_draw = 0, t_read = 0, t0 = now_ms(), t1, t2, t3;

    if (argc == 2 && !strcmp(argv[1], "unmute"))
        return display_start(0, 0, 1) < 0;
    if (hw_mode) {
        static char *as_if[] = { "tvgpu-helper", "1920", "1080", NULL, NULL, "0", "", "display", NULL };
        as_if[3] = argv[2];
        as_if[4] = argv[3];
        if (argc > 5) {                             /* the source's size, when it is not 1920x1080 */
            as_if[1] = argv[4];
            as_if[2] = argv[5];
        }
        argv = as_if;
        argc = 8;
        direct = 1;
        if (atoi(as_if[1]) == 0 || atoi(as_if[2]) == 0) {
            /* The source's size is not given (0 0): the decoder is started first and asked. Broadcasts
             * come in many sizes (1920x1080, 1280x720, 720x576, 704x480 ...) and the channel list does
             * not say which. Everything that follows is then set up for the size it reports. */
            if (hw_open(0, 0, hw_codec) < 0)
                return 1;
            size_from = now_ms();
            size_pending = 1;                       /* waited for below, once the graphics chip is ready */
        }
    }
    if (argc < 7) {
        fprintf(stderr, "usage: tvgpu-helper <in_w> <in_h> <out_w> <out_h> <sharpening> <shared file>\n");
        return 2;
    }
    for (i = 0; i < 4 && !mali; i++)
        mali = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
    if (!mali) {
        fprintf(stderr, "tvgpu-helper: the graphics library could not be loaded: %s\n", dlerror());
        return 1;
    }
    SYM(eglGetDisplay); SYM(eglInitialize); SYM(eglBindAPI); SYM(eglChooseConfig); SYM(eglCreatePbufferSurface);
    SYM(eglCreateContext); SYM(eglMakeCurrent); SYM(glGetError); SYM(glGenTextures); SYM(glBindTexture); SYM(glActiveTexture);
    SYM(glTexParameteri); SYM(glTexImage2D); SYM(glTexSubImage2D); SYM(glPixelStorei); SYM(glGenFramebuffers);
    SYM(glBindFramebuffer); SYM(glFramebufferTexture2D); SYM(glCheckFramebufferStatus); SYM(glViewport); SYM(glCreateShader);
    SYM(glShaderSource); SYM(glCompileShader); SYM(glGetShaderiv); SYM(glGetShaderInfoLog); SYM(glCreateProgram);
    SYM(glAttachShader); SYM(glBindAttribLocation); SYM(glLinkProgram); SYM(glGetProgramiv); SYM(glUseProgram);
    SYM(glGetUniformLocation); SYM(glUniform1i); SYM(glUniform1f); SYM(glUniform2f); SYM(glEnableVertexAttribArray);
    SYM(glVertexAttribPointer); SYM(glDrawArrays); SYM(glReadPixels);
    if (missing)
        return 1;
    display = eglGetDisplay(NULL);
    if (!display || !eglInitialize(display, NULL, NULL)) {
        fprintf(stderr, "tvgpu-helper: no display\n");
        return 1;
    }
    eglBindAPI(0x30A0);
    if (!eglChooseConfig(display, want, &config, 1, &count) || count < 1) {
        fprintf(stderr, "tvgpu-helper: no GPU configuration\n");
        return 1;
    }
    surface = eglCreatePbufferSurface(display, config, size);
    context = eglCreateContext(display, config, NULL, v3);
    if (!surface || !context || !eglMakeCurrent(display, surface, surface, context)) {
        fprintf(stderr, "tvgpu-helper: no off-screen drawing context\n");
        return 1;
    }
    if (size_pending) {
        /* The channel's first pictures take a second or so to come; the graphics chip was made ready in that
         * time instead of after it. Now the decoder's answer is waited for. */
        static char sw[12], sh[12];
        while (!hw.capture_on && !hw.failed && !stop_asked && now_ms() - size_from < 15000.0)
            usleep(2000);
        if (!hw.capture_on || hw.failed || stop_asked) {
            fprintf(stderr, "tvgpu-helper: the decoder did not report the stream's picture size: stopping\n");
            hw_stop();
            return 1;
        }
        snprintf(sw, sizeof(sw), "%d", hw.in_w);
        snprintf(sh, sizeof(sh), "%d", hw.in_h);
        argv[1] = sw;
        argv[2] = sh;
        fprintf(stderr, "tvgpu-helper: source size from the decoder after %.0f ms\n", now_ms() - size_from);
    }
    in_w = atoi(argv[1]); in_h = atoi(argv[2]); w = atoi(argv[3]); h = atoi(argv[4]);
    sharp = (float)atof(argv[5]);
    if (in_w < 16 || in_h < 16 || w < 16 || h < 16 || (w & 7) || (h & 1) || (in_w & 1) || (in_h & 1)) {
        fprintf(stderr, "tvgpu-helper: sizes not usable\n");
        return 2;
    }
    in_size = (size_t)in_w * in_h * 3 / 2;
    out_size = (size_t)w * h * 3 / 2;
    fd = hw_mode ? -1 : open(argv[6], O_RDWR);
    shm = fd < 0 ? MAP_FAILED : mmap(NULL, in_size + 4 * out_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (shm == MAP_FAILED && !hw_mode) {
        fprintf(stderr, "tvgpu-helper: the shared memory could not be opened\n");
        return 1;
    }
    out = shm + in_size;


    ty[0] = make_texture(0, in_w, in_h, 1, 0x2600);
    ty[1] = make_texture(1, in_w, in_h, 1, 0x2600);
    tu = make_texture(2, in_w / 2, in_h / 2, 1, 0x2601);
    tv = make_texture(3, in_w / 2, in_h / 2, 1, 0x2601);
    t_deint = make_texture(4, in_w, in_h, 0, 0x2601);
    fbo_deint = make_target(t_deint);
    t_tall = make_texture(5, in_w, h, 0, 0x2601);          /* scaled in height only; read smoothed by pass 3 */
    fbo_tall = make_target(t_tall);
    t_pack = make_texture(6, w / 4, h + h / 2, 0, 0x2600);
    fbo_pack = make_target(t_pack);
    p_deint = make_program(tvgpu_fs_deint);
    p_scale = make_program(tvgpu_fs_scale);
    p_pack = make_program(tvgpu_fs_pack);
    glUseProgram(p_deint);
    u_y = glGetUniformLocation(p_deint, "u_y");
    u_yp = glGetUniformLocation(p_deint, "u_yp");
    u_field = glGetUniformLocation(p_deint, "u_field");
    u_have_prev = glGetUniformLocation(p_deint, "u_have_prev");
    glUniform1i(glGetUniformLocation(p_deint, "u_u"), 2);
    glUniform1i(glGetUniformLocation(p_deint, "u_v"), 3);
    glUniform2f(glGetUniformLocation(p_deint, "u_size"), (float)in_w, (float)in_h);
    glUseProgram(p_scale);
    glUniform1i(glGetUniformLocation(p_scale, "u_src"), 4);
    glUniform2f(glGetUniformLocation(p_scale, "u_size"), (float)in_w, (float)in_h);
    glUniform1f(glGetUniformLocation(p_scale, "u_sharp"), sharp);
    glUseProgram(p_pack);
    glUniform1i(glGetUniformLocation(p_pack, "u_src"), 5);
    glUniform2f(glGetUniformLocation(p_pack, "u_out"), (float)w, (float)h);
    glUniform1f(glGetUniformLocation(p_pack, "u_in_w"), (float)in_w);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, 0x1406, 0, 0, quad);
    glPixelStorei(0x0CF5, 1);
    glPixelStorei(0x0D05, 1);
    (void)tu; (void)tv; (void)t_tall;
    if (direct) {
        t_yuyv = make_texture(7, w / 2, h, 0, 0x2600);
        fbo_yuyv = make_target(t_yuyv);
        same_size = in_w == w && in_h == h && sharp <= 0.0f;
        p_yuyv = make_program(same_size ? tvgpu_fs_yuyv_same : tvgpu_fs_yuyv);
        glUseProgram(p_yuyv);
        glUniform1i(glGetUniformLocation(p_yuyv, "u_src"), same_size ? 4 : 5);
        /* The picture's shape on screen. Normally it fills the output's width (16:9). TVGPU_SHAPE=43 is
         * for 4:3 programmes, which would otherwise be stretched: the picture is made 4:3 in the middle
         * with black bars at the sides. (Not for a source already at the output's size.) */
        if (getenv("TVGPU_SHAPE") && atoi(getenv("TVGPU_SHAPE")) == 43 && !same_size) {
            shape_w = (float)((h * 4 / 3) & ~1);
            shape_x = (float)((w - (int)shape_w) / 2);
        } else {
            shape_w = (float)w;
            shape_x = 0.0f;
        }
        if (!same_size) {
            glUniform2f(glGetUniformLocation(p_yuyv, "u_out"), (float)w, (float)h);
            glUniform1f(glGetUniformLocation(p_yuyv, "u_in_w"), (float)in_w);
            glUniform2f(glGetUniformLocation(p_yuyv, "u_xmap"), shape_x, shape_w);
        }
        glUseProgram(p_deint);                      /* the motion test for direct display: see the shader */
        glUniform1f(glGetUniformLocation(p_deint, "u_strict"), getenv("TVGPU_DEINT") ? (float)atoi(getenv("TVGPU_DEINT")) : in_h <= 576 ? 3.0f : 0.0f);   /* HD: not until its cost is measured */
        /* Off unless asked for (TVGPU_FILM): judging the whole frame at once is wrong for pictures that mix
         * the two kinds. On a picture with a 25-a-second close-up or ticker and an interlaced presenter the
         * judgement flips several times a second, and whenever it says "one moment" the presenter's moving
         * arms are woven and show comb teeth. It would have to be decided region by region to be used by
         * default. */
        if (getenv("TVGPU_FILM"))
            film_setup(in_w, in_h);
        u_film = glGetUniformLocation(p_deint, "u_film");
        enhance = getenv("TVGPU_ENHANCE") != NULL && !same_size;
        if (getenv("TVGPU_A4K") && !same_size && in_w <= 768 && in_h <= 576) {
            double from = now_ms();
            if (a4k_setup(in_w, in_h, w, h, 4, shape_x, shape_w)) {
                a4k.on = 1;
                enhance = 0;                        /* one effect or the other */
                fprintf(stderr, "tvgpu-helper: animation effect (Anime4K) ready in %.0f ms: %d passes, %dx%d\n",
                        now_ms() - from, a4k.steps, a4k.res[a4k.last].w, a4k.res[a4k.last].h);
            } else {
                a4k.on = 0;
                fprintf(stderr, "tvgpu-helper: the animation effect could not be set up on this chip: the ordinary picture is shown\n");
            }
        }
        if (enhance) {
            float nr = getenv("TVGPU_NR") ? (float)atof(getenv("TVGPU_NR")) : 0.7f;
            float sh = getenv("TVGPU_SHARP") ? (float)atof(getenv("TVGPU_SHARP")) : 0.6f;
            int edge = getenv("TVGPU_EDGE") ? atoi(getenv("TVGPU_EDGE")) : 1;
            int matrix = getenv("TVGPU_MATRIX") ? atoi(getenv("TVGPU_MATRIX")) : in_h <= 576;
            int strict = getenv("TVGPU_DEINT") ? atoi(getenv("TVGPU_DEINT")) : in_h <= 576 ? 3 : 0;
            float range = getenv("TVGPU_NR_RANGE") ? (float)atof(getenv("TVGPU_NR_RANGE")) : 1.0f;
            t_clean[0] = make_texture(9, in_w, in_h, 0, 0x2601);
            fbo_clean[0] = make_target(t_clean[0]);
            t_clean[1] = make_texture(10, in_w, in_h, 0, 0x2601);
            fbo_clean[1] = make_target(t_clean[1]);
            t_full = make_texture(11, w, h, 0, 0x2600);
            fbo_full = make_target(t_full);
            p_clean = make_program(tvgpu_fs_clean);
            glUseProgram(p_clean);
            u_clean_src = glGetUniformLocation(p_clean, "u_src");
            u_clean_prev = glGetUniformLocation(p_clean, "u_prev");
            u_clean_have = glGetUniformLocation(p_clean, "u_have_prev");
            glUniform1i(u_clean_src, 4);
            glUniform1f(glGetUniformLocation(p_clean, "u_nr"), nr);
            glUniform1f(glGetUniformLocation(p_clean, "u_range"), range);
            p_wide = make_program(tvgpu_fs_wide);
            glUseProgram(p_wide);
            glUniform1i(glGetUniformLocation(p_wide, "u_src"), 5);
            glUniform2f(glGetUniformLocation(p_wide, "u_out"), (float)w, (float)h);
            glUniform1f(glGetUniformLocation(p_wide, "u_in_w"), (float)in_w);
            glUniform1f(glGetUniformLocation(p_wide, "u_matrix"), (float)matrix);
            glUniform2f(glGetUniformLocation(p_wide, "u_xmap"), shape_x, shape_w);
            p_sharp = make_program(tvgpu_fs_yuyv_sharp);
            glUseProgram(p_sharp);
            glUniform1i(glGetUniformLocation(p_sharp, "u_src"), 11);
            glUniform1f(glGetUniformLocation(p_sharp, "u_sharp"), sh);
            glUniform1f(glGetUniformLocation(p_sharp, "u_limit"), getenv("TVGPU_LIMIT") ? (float)atof(getenv("TVGPU_LIMIT")) : 1.0f);
            glUseProgram(p_deint);
            glUniform1f(glGetUniformLocation(p_deint, "u_edge"), (float)edge);
            glUniform1f(glGetUniformLocation(p_deint, "u_strict"), (float)strict);
            glUseProgram(p_scale);
            u_scale_src = glGetUniformLocation(p_scale, "u_src");
            if (timing)
                fprintf(stderr, "tvgpu-helper: enhancement on: edge deinterlacing %d, strictness %d, clean-up %.2f (range %.1f), sharpening %.2f, SD-to-HD colour %d\n",
                        edge, strict, nr, range, sh, matrix);
        }
    }
    if (glGetError()) {
        fprintf(stderr, "tvgpu-helper: the off-screen drawing could not be set up\n");
        return 1;
    }
    if (direct)
        note("start: graphics ready, connecting to the video window");
    if (direct && display_start(w, h, 0) < 0)
        return 1;
    if (direct)
        note("start: video window connected");
    if (direct && disp.dmabuf >= 0 && !getenv("TVGPU_COPY")) {
        /* the two display pictures as drawing targets: packed Y U Y V is one RGBA pixel for every two
         * picture points, so each is an RGBA picture of half the width */
        *(void **)&eglCreateImageKHR = dlsym(mali, "eglCreateImageKHR");
        *(void **)&glEGLImageTargetTexture2DOES = dlsym(mali, "glEGLImageTargetTexture2DOES");
        *(void **)&glFinish = dlsym(mali, "glFinish");
        for (i = 0; i < DISP_PICTURES && eglCreateImageKHR && glEGLImageTargetTexture2DOES && glFinish; i++) {
            int attrs[] = { 0x3057, w / 2, 0x3056, h, 0x3271, 0x34324241 /* 'AB24': bytes R G B A */,
                            0x3272, disp.dmabuf, 0x3273, (int)(i * disp.picture_size), 0x3274, w * 2, 0x3038 };
            void *image = eglCreateImageKHR(display, NULL, 0x3270, NULL, attrs);
            unsigned t;
            if (!image)
                break;
            glGenTextures(1, &t);
            glActiveTexture(0x84C8);
            glBindTexture(0x0DE1, t);
            glTexParameteri(0x0DE1, 0x2801, 0x2600);
            glTexParameteri(0x0DE1, 0x2800, 0x2600);
            glEGLImageTargetTexture2DOES(0x0DE1, image);
            glGenFramebuffers(1, &fbo_out[i]);
            glBindFramebuffer(0x8D40, fbo_out[i]);
            glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, t, 0);
            if (glCheckFramebufferStatus(0x8D40) != 0x8CD5 || glGetError())
                break;
        }
        straight = i == DISP_PICTURES;
        while (glGetError())
            ;
    }
    if (direct && timing)
        fprintf(stderr, "tvgpu-helper: pictures are %s\n", straight ? "drawn straight into the display memory" : "copied out to the display memory");
    if (!hw_mode && write(1, "R", 1) != 1)                  /* ready */
        return 1;

    if (direct) {
        /* the player loop: see "direct display with sound" above */
        pthread_t reader, sound;
        static int audio_fd = -1;
        long long offset_us = getenv("TVGPU_AV_OFFSET_MS") ? atoll(getenv("TVGPU_AV_OFFSET_MS")) * 1000 : 0;
        long long free_base_us = 0;                         /* pacing with no sound: stream time shown at free_base_ms */
        double free_base_ms = 0, first_frame_ms = 0;
        int shown = 0, skipped = 0, with_sound = 0;
        int no_still = getenv("TVGPU_NO_STILL") != NULL;    /* for comparing: wait for the clock as before */
        double late_from_ms = 0, margin_asked_ms = 0;       /* for asking for the margin back: see "a margin" */
        int late_count = 0;
        double draw_ms = 0, t_draw = 0;                     /* upload, drawing and read-back, per picture shown */

        if (getenv("TVGPU_RATE") && atof(getenv("TVGPU_RATE")) >= 10.0) {      /* a test: the rate is given, not found */
            rate_set((long long)(1e6 / atof(getenv("TVGPU_RATE")) + 0.5));
            rate.fixed = 1;
            display_rate(rate.display);
        }
        pthread_mutex_init(&queue.lock, NULL);
        pthread_cond_init(&queue.changed, NULL);
        pthread_mutex_init(&sound_clock.lock, NULL);
        queue.frame_size = in_size;
        queue.shm = shm;
        for (i = 0; i < QUEUE_FRAMES && !hw_mode; i++)
            if (!(queue.data[i] = malloc(in_size))) {
                display_stop();
                return 1;
            }
        if (getenv("TVGPU_AUDIO_FD")) {
            audio_fd = atoi(getenv("TVGPU_AUDIO_FD"));
            pthread_create(&sound, NULL, sound_thread, &audio_fd);
        }
        if (!hw_mode)
            pthread_create(&reader, NULL, reader_thread, NULL);
        else if (hw_start(display, ty, tu, tv, in_w, in_h, hw_codec) < 0) {
            display_stop();
            return 1;
        }

        for (;;) {
            struct command c;
            unsigned char *data;
            long long clock_us = 0;
            int have_clock, late = 0;
            int still = 0;                              /* the first picture of a channel: shown at once */

            if (hw_mode) {
                double asked = now_ms();
                if (hw_next(&c, &hw_index) < 0)
                    break;
                data = NULL;
                if (shown > 100 && now_ms() - asked > 60.0)
                    note("waited %.0f ms for the decoder's next picture", now_ms() - asked);
            } else {
                pthread_mutex_lock(&queue.lock);
                while (queue.count == 0 && !queue.ended && !stop_asked)
                    queue_wait();
                if (queue.count == 0 || stop_asked) {
                    pthread_mutex_unlock(&queue.lock);
                    break;
                }
                c = queue.cmd[queue.head];
                data = queue.data[queue.head];
                pthread_mutex_unlock(&queue.lock);
            }
            if (!first_frame_ms) {
                first_frame_ms = now_ms();
                first_video_us = c.pts_us + offset_us;
                first_video_ms = first_frame_ms;
                first_video_known = 1;              /* the sound was waiting for this: see "a margin" above */
                note("start: first decoded picture in hand");
            }
            /* The picture rate: from the first two frames, before anything is shown (see "the stream's
             * picture rate"); later only when several frames agree on another. */
            if (hw_mode && !rate.fixed) {
                long long step = 0, found = 0, after[3];
                if (!rate.known) {
                    /* the shortest step among this frame and the three after it: the decoder's first few
                     * pictures at the start of a stream can be out of order, so one step alone is not trusted */
                    int n = hw_peek(after, 3), k, j;
                    long long t[4];
                    /* Put in order of time first: joining a live channel mid-stream, the pictures can come
                     * out as "this one, then one 80 ms earlier", and steps taken in arrival order then
                     * find nothing. Neighbours in time are one frame apart whatever order they arrived
                     * in. */
                    t[0] = c.pts_us;
                    for (k = 0; k < n; k++)
                        t[k + 1] = after[k];
                    for (k = 1; k <= n; k++)
                        for (j = k; j > 0 && t[j] < t[j - 1]; j--) {
                            long long x = t[j];
                            t[j] = t[j - 1];
                            t[j - 1] = x;
                        }
                    for (k = 1; k <= n; k++) {
                        long long s = rate_snap(t[k] - t[k - 1]);
                        if (s && (!found || s < found))
                            found = s;
                    }
                    if (!found) {
                        note("picture rate not found from the first frames (%d seen, first step %lld ms): taken as 25 a second for now",
                             n, n ? (after[0] - c.pts_us) / 1000 : 0);
                        rate.known = 1;                     /* stays as it began; the frames that follow may correct it */
                    }
                } else if (rec_pts && c.pts_us > rec_pts) {
                    step = c.pts_us - rec_pts;
                    found = rate_watch(step);
                }
                if (found && (found != rate.frame_us || !rate.known)) {
                    int was = rate.known;
                    rate_set(found);
                    note("%s: %.2f frames a second (%s), %d picture%s a frame, display told %.2f", was ? "the picture rate changed" : "picture rate",
                         1e6 / (double)rate.frame_us, c.field[0] < 0 ? "whole frames" : "interlaced", rate.pictures, rate.pictures == 1 ? "" : "s",
                         rate.display / 1000.0);
                    display_rate(rate.display);
                    if (rate.display > 0) {
                        static pthread_t refresh_tid;
                        static int refresh_started;
                        refresh_expect_ms = 1000000.0 / (double)rate.display;
                        pthread_mutex_lock(&refresh.lock);
                        refresh.known = 0;
                        refresh.tick_ms = 0;
                        pthread_mutex_unlock(&refresh.lock);
                        if (!refresh_started && pthread_create(&refresh_tid, NULL, refresh_thread, NULL) == 0)
                            refresh_started = 1;
                    }
                }
            }
            if (rec_pts && rate.known) {
                long long step = c.pts_us - rec_pts, f = rate.frame_us;
                /* a frame held for three fields instead of two (film carried in an interlaced stream) is normal */
                if ((step < f - f / 20 || step > f + f / 20) && (step < f * 3 / 2 - f / 20 || step > f * 3 / 2 + f / 20))
                    note("the stream's time stepped by %lld ms from one frame to the next (%.1f expected)", step / 1000, (double)f / 1000.0);
            }
            rec_pts = c.pts_us;
            {
                /* the sound clock against the processor's clock, frame to frame */
                long long ck;
                double at = now_ms();
                if (audio_fd >= 0 && sound_now(&ck)) {
                    if (rec_clock_ms > 0) {
                        double slip = (double)(ck - rec_clock_us) / 1000.0 - (at - rec_clock_ms);
                        if (slip > 12.0 || slip < -12.0)
                            note("the sound clock moved %+.0f ms against the processor's clock", slip);
                    }
                    rec_clock_us = ck;
                    rec_clock_ms = at;
                }
            }

            /* Wait until this frame is nearly due: about 40 ms ahead, the time two pictures take to draw.
             * The clock is the sound being heard; until sound starts (or with none, after 3 s) the
             * pictures run by the processor's clock from the first one. */
            for (;;) {
                long long wait_us;
                if (!shown && !no_still) {
                    /* A channel's first picture is due about a second after its first sound (broadcasts send
                     * the picture ahead of its time). Rather than a black screen for that second, it is shown
                     * now and stands still until its moment comes; the pictures after it keep to the clock. */
                    still = 1;
                    break;
                }
                have_clock = audio_fd >= 0 && sound_now(&clock_us);
                if (!have_clock) {
                    if (audio_fd >= 0 && now_ms() - first_frame_ms < 3000) {
                        usleep(5000);                       /* sound is on its way */
                        if (stop_asked)
                            break;
                        continue;
                    }
                    if (!free_base_ms) {
                        free_base_ms = now_ms() + 80;
                        free_base_us = c.pts_us;
                    }
                    clock_us = free_base_us + (long long)((now_ms() - free_base_ms) * 1000.0);
                } else
                    with_sound = 1;
                wait_us = c.pts_us + offset_us - clock_us - (a4k.on ? 70000 : 40000);   /* the animation effect takes longer to draw */
                if (wait_us > 2000000 || wait_us < -2000000) {
                    /* far off: the stream's times jumped. Take this frame as "now". */
                    free_base_ms = now_ms() + 40;
                    free_base_us = c.pts_us;
                    if (have_clock)
                        break;
                    continue;
                }
                if (wait_us <= 0) {
                    late = wait_us < -100000;               /* more than 60 ms past its moment */
                    if (late) {
                        note("frame skipped: it was %lld ms past its moment", (-wait_us - 40000) / 1000);
                        /* twelve late frames inside two seconds is not a passing hiccup: the margin has gone */
                        if (now_ms() - late_from_ms > 2000.0) {
                            late_from_ms = now_ms();
                            late_count = 0;
                        }
                        if (++late_count >= 12 && now_ms() - margin_asked_ms > 5000.0 && have_clock) {
                            margin_wanted = 1;
                            margin_asked_ms = now_ms();
                            late_count = 0;
                        }
                    }
                    break;
                }
                usleep(wait_us > 10000 ? 10000 : (unsigned)wait_us);
                if (stop_asked)
                    break;
            }
            if (stop_asked)
                break;

            /* the frame goes to the graphics chip even when it is skipped: the next one's deinterlacing
             * compares against it */
            cur ^= 1;
            t_draw = now_ms();
            if (hw_mode) {
                if (hw_unpack(hw_index, cur) < 0)
                    break;
            } else {
                glActiveTexture(0x84C0 + cur);
                glBindTexture(0x0DE1, ty[cur]);
                glTexSubImage2D(0x0DE1, 0, 0, 0, in_w, in_h, 0x1903, 0x1401, data);
                glActiveTexture(0x84C2);
                glTexSubImage2D(0x0DE1, 0, 0, 0, in_w / 2, in_h / 2, 0x1903, 0x1401, data + (size_t)in_w * in_h);
                glActiveTexture(0x84C3);
                glTexSubImage2D(0x0DE1, 0, 0, 0, in_w / 2, in_h / 2, 0x1903, 0x1401, data + (size_t)in_w * in_h * 5 / 4);
            }
            is_film = have_prev && c.field[0] >= 0 ? film_measure(cur) : 0;
            if (is_film != rec_film && shown > 0)
                note(is_film ? "material now judged one-moment frames (shown whole)" : "material now judged interlaced");
            rec_film = is_film;
            for (i = 0; i < rate.pictures && !late && !stop_asked && !(still && i > 0) && !(a4k.on && i > 0); i++) {
                long long phase_us = phase_test_us();
                long long due_us = c.pts_us + offset_us + i * rate.step_us + phase_us, now_us = 0;
                glBindFramebuffer(0x8D40, fbo_deint);
                glViewport(0, 0, in_w, in_h);
                glUseProgram(p_deint);
                glUniform1i(u_y, cur);
                glUniform1i(u_yp, cur ^ 1);
                glUniform1f(u_field, a4k.on ? -1.0f : (float)c.field[i]);
                glUniform1f(u_have_prev, (float)have_prev);
                glUniform1f(u_film, (float)is_film);
                glDrawArrays(5, 0, 4);
                if (a4k.on)
                    a4k_run();
                if (enhance) {
                    /* clean-up at the source's size, against the previous cleaned picture */
                    glBindFramebuffer(0x8D40, fbo_clean[ck]);
                    glUseProgram(p_clean);
                    glUniform1i(u_clean_prev, 9 + (ck ^ 1));
                    glUniform1f(u_clean_have, (float)have_clean);
                    glDrawArrays(5, 0, 4);
                }
                if (!same_size && !a4k.on) {
                    glBindFramebuffer(0x8D40, fbo_tall);
                    glViewport(0, 0, in_w, h);
                    glUseProgram(p_scale);
                    if (enhance)
                        glUniform1i(u_scale_src, 9 + ck);
                    glDrawArrays(5, 0, 4);
                }
                if (enhance) {
                    glBindFramebuffer(0x8D40, fbo_full);
                    glViewport(0, 0, w, h);
                    glUseProgram(p_wide);
                    glDrawArrays(5, 0, 4);
                    ck ^= 1;
                    have_clean = 1;
                }
                glBindFramebuffer(0x8D40, straight ? fbo_out[next] : fbo_yuyv);
                glViewport(0, 0, w / 2, h);
                glUseProgram(a4k.on ? a4k.p_pack : enhance ? p_sharp : p_yuyv);
                glDrawArrays(5, 0, 4);
                if (straight)
                    glFinish();                             /* the picture must be complete before it is shown */
                else
                    glReadPixels(0, 0, w / 2, h, 0x1908, 0x1401, disp.pixels + next * disp.picture_size);
                draw_ms += now_ms() - t_draw;
                /* shown when the clock reaches its time */
                for (;;) {
                    if (still)
                        break;
                    if (audio_fd >= 0 && sound_now(&now_us))
                        ;
                    else
                        now_us = free_base_us + (long long)((now_ms() - free_base_ms) * 1000.0);
                    if (now_us >= due_us || due_us - now_us > 500000 || stop_asked)
                        break;
                    usleep(due_us - now_us > 4000 ? 4000 : (unsigned)(due_us - now_us));
                }
                {
                    double before = now_ms(), took;
                    int drop = 0;
                    /* One picture a refresh, never more. The display shows the pictures it is handed
                     * one a refresh, in the order they came. Handed two within one refresh (catching up
                     * after the clock has stepped, say, when two would go out a few milliseconds apart),
                     * it has one more waiting than before, and stays that way: nothing ever takes one
                     * out again except a refresh in which no picture comes. After that has happened a
                     * few times the picture on screen is one that is already being drawn over, and
                     * movement goes back and forth until the channel is changed.
                     * So a full refresh period is kept between any two hand-overs (the period as
                     * measured from the screen, where it is known). A picture that is late goes out
                     * late, and those after it as late again; nothing is squeezed in to catch up. When
                     * the lateness reaches a whole refresh, one picture is left out, and the next is on
                     * time. */
                    if (rec_flip_ms > 0 && !getenv("TVGPU_NO_SPACING")) {
                        double period = refresh_expect_ms, earliest, late_ms;
                        pthread_mutex_lock(&refresh.lock);
                        if (refresh.known)
                            period = refresh.period_ms;
                        pthread_mutex_unlock(&refresh.lock);
                        earliest = rec_flip_ms + period - 0.3;
                        late_ms = (now_us - due_us) / 1000.0 + (earliest > before ? earliest - before : 0);
                        if (!still && shown > 100 && late_ms >= period && late_ms < 400) {
                            dropped_late++;
                            drop = 1;
                        } else if (earliest > before && earliest - before < 80) {
                            usleep((unsigned)((earliest - before) * 1000.0));
                            before = now_ms();
                        }
                    }
                    if (drop)
                        continue;                           /* not handed over: its display buffer is used for the next */
                    display_flip(next);
                    took = now_ms() - before;
                    if (!shown)
                        note("start: first picture on screen");
                    if (rec_flip_ms > 0 && shown > 100 && (before - rec_flip_ms > rate.step_us * 0.00135 || before - rec_flip_ms < rate.step_us * 0.00065))
                        note("%.0f ms between two pictures (%.0f expected)", before - rec_flip_ms, rate.step_us / 1000.0);
                    if (!still)                             /* the still is ahead of its time: it says nothing of the clock */
                        clock_publish(due_us - offset_us - phase_us, before);
                    if (!still)
                        refresh_seen(before);
                    if (shown > 100 && now_us - due_us > 9000 + (long long)(refresh_expect_ms * 1000.0) && now_us - due_us < 400000)   /* up to a refresh is the wait for its place */
                        note("picture shown %lld ms after its time", (now_us - due_us) / 1000);
                    if (shown > 100 && took > 6.0)
                        note("handing a picture to the display took %.0f ms", took);
                    rec_flip_ms = before;
                    if (took > flip_max)
                        flip_max = took;
                    flip_sum += took;
                }
#ifdef TVGPU_DEBUG_TOOLS
                if (save_asked) {                           /* asked to save pictures: how many? */
                    FILE *f = fopen("/tmp/tvgpu-save", "r");
                    save_asked = 0;
                    save_left = 1;
                    if (f) {
                        if (fscanf(f, "%d", &save_left) != 1 || save_left < 1)
                            save_left = 1;
                        if (save_left > 8)
                            save_left = 8;
                        fclose(f);
                    }
                    save_set++;
                    save_n = 0;
                    save_srcn = 0;
                    save_src_pts = -1;
                }
                if (save_left > 0 && hw_mode && save_src_pts != c.pts_us) {
                    /* the decoded frame these pictures are made from, once for each frame */
                    char name[96];
                    snprintf(name, sizeof(name), "/tmp/tvgpu-shot-%d-src-y-%d-%dx%d.pgm", save_set, save_srcn, in_w, in_h);
                    save_target(hw.fbo_y[cur], in_w, in_h, name, 1);
                    snprintf(name, sizeof(name), "/tmp/tvgpu-shot-%d-src-u-%d-%dx%d.pgm", save_set, save_srcn, in_w / 2, in_h / 2);
                    save_target(hw.fbo_u, in_w / 2, in_h / 2, name, 1);
                    snprintf(name, sizeof(name), "/tmp/tvgpu-shot-%d-src-v-%d-%dx%d.pgm", save_set, save_srcn, in_w / 2, in_h / 2);
                    save_target(hw.fbo_v, in_w / 2, in_h / 2, name, 1);
                    save_srcn++;
                    save_src_pts = c.pts_us;
                }
                if (save_left > 0) {
                    char name[96];
                    snprintf(name, sizeof(name), "/tmp/tvgpu-shot-%d-%d-f%d-%dx%d.yuyv", save_set, save_n++, c.field[i], w, h);
                    save_target(straight ? fbo_out[next] : fbo_yuyv, w / 2, h, name, 0);
                    save_left--;
                }
#endif
                t_draw = now_ms();
                next = (next + 1) % DISP_PICTURES;
                shown++;
            }
            if (late)
                skipped++;
            have_prev = 1;

            if (hw_mode) {
                /* the decoder gets its buffer back once the graphics chip has really read it */
                if (late || !straight)
                    glFinish();
#ifdef TVGPU_DEBUG_TOOLS
                rec_keep(hw_index, &c);
                if (rec_asked) {
                    rec_asked = 0;
                    rec_dump();
                }
#endif
                hw_release(hw_index);
            } else {
                pthread_mutex_lock(&queue.lock);
                queue.head = (queue.head + 1) % QUEUE_FRAMES;
                queue.count--;
                pthread_cond_broadcast(&queue.changed);
                pthread_mutex_unlock(&queue.lock);
            }
            if (timing && (shown + skipped * 2) % 500 < 2 && shown)
                fprintf(stderr, "tvgpu-helper: %d pictures shown, %d frames skipped as late and %d pictures left out, %s, %d waiting, %.1f ms a picture, %d%% one-moment frames\n",
                        shown, skipped, dropped_late, with_sound ? "timed by the sound" : "timed by the clock (no sound)", hw_mode ? hw.pkt_count : queue.count,
                        draw_ms / shown, film.frames ? film.film_frames * 100 / film.frames : 0);
            if (timing && (shown + skipped * 2) % 500 < 2 && shown) {
                fprintf(stderr, "tvgpu-helper: handing over a picture took %.2f ms on average, %.1f at most\n", flip_sum / shown, flip_max);
                flip_max = 0;
            }
        }
        if (hw_mode)
            hw_stop();
        display_stop();
        clock_remove();
        fprintf(stderr, "tvgpu-helper: ended; %d pictures shown, %d frames skipped as late, %s\n", shown, skipped,
                with_sound ? "timed by the sound" : "timed by the clock (no sound)");
        _exit(0);
    }

    while (read_all(0, &command, sizeof(command)) == 0) {
        fields[0] = command.field[0];
        fields[1] = command.field[1];
        t1 = now_ms();
        t_wait += t1 - t0;
        cur ^= 1;
        glActiveTexture(0x84C0 + cur);
        glBindTexture(0x0DE1, ty[cur]);
        glTexSubImage2D(0x0DE1, 0, 0, 0, in_w, in_h, 0x1903, 0x1401, shm);
        glActiveTexture(0x84C2);
        glTexSubImage2D(0x0DE1, 0, 0, 0, in_w / 2, in_h / 2, 0x1903, 0x1401, shm + (size_t)in_w * in_h);
        glActiveTexture(0x84C3);
        glTexSubImage2D(0x0DE1, 0, 0, 0, in_w / 2, in_h / 2, 0x1903, 0x1401, shm + (size_t)in_w * in_h * 5 / 4);
        t2 = now_ms();
        t_up += t2 - t1;
        for (i = 0; i < 2; i++) {
            unsigned char *o = out + ((frame_no & 1) * 2 + i) * out_size;
            t2 = now_ms();
            glBindFramebuffer(0x8D40, fbo_deint);
            glViewport(0, 0, in_w, in_h);
            glUseProgram(p_deint);
            glUniform1i(u_y, cur);
            glUniform1i(u_yp, cur ^ 1);
            glUniform1f(u_field, (float)fields[i]);
            glUniform1f(u_have_prev, (float)have_prev);
            glDrawArrays(5, 0, 4);
            glBindFramebuffer(0x8D40, fbo_tall);
            glViewport(0, 0, in_w, h);
            glUseProgram(p_scale);
            glDrawArrays(5, 0, 4);
            glBindFramebuffer(0x8D40, fbo_pack);
            glViewport(0, 0, w / 4, h + h / 2);
            glUseProgram(p_pack);
            glDrawArrays(5, 0, 4);
            /* Each packed row is one row of brightness, or one of U beside one of V. The brightness rows
             * are the plane exactly as wanted. The colour rows are read into a spare area and split. */
            glReadPixels(0, 0, w / 4, h, 0x1908, 0x1401, o);
            t3 = now_ms();
            t_draw += t3 - t2;
            {
                static unsigned char *both;
                int y;
                if (!both)
                    both = malloc((size_t)w * (h / 2));
                glReadPixels(0, h, w / 4, h / 2, 0x1908, 0x1401, both);
                for (y = 0; y < h / 2; y++) {
                    memcpy(o + (size_t)w * h + (size_t)y * (w / 2), both + (size_t)y * w, w / 2);
                    memcpy(o + (size_t)w * h * 5 / 4 + (size_t)y * (w / 2), both + (size_t)y * w + w / 2, w / 2);
                }
            }
            t_read += now_ms() - t3;
        }
        have_prev = 1;
        frame_no++;
        t0 = now_ms();
        if (timing && ++frames % 250 == 0)
            fprintf(stderr, "tvgpu-helper: per frame in, ms: waiting for the next %.1f, upload %.1f; per picture: draw and first read %.1f, colour read and split %.1f\n",
                    t_wait / frames, t_up / frames, t_draw / frames / 2, t_read / frames / 2);
        if (stop_asked || write(1, "D", 1) != 1)            /* done */
            break;
    }
    if (direct)
        display_stop();
    return 0;
}
