/*
 * a4k_speed: can the TV's graphics chip run Anime4K's networks in time, and does it compute what the PC
 * does?
 *
 * Draws nothing on screen: an off-screen drawing context, a picture of the given size (a raw file of
 * red, green, blue, alpha bytes if one is named, else a test pattern), and the chain of Anime4K passes
 * named on the command line, each chain timed over a number of runs with the chip made to finish each
 * one. With "save <file>" the last chain's result is written out as raw bytes for comparing with
 * tools/anime4k_try.py's arithmetic on the PC.
 *
 * Usage: a4k_speed <width> <height> [in <file>] [save <file>] [runs <n>] <chain> [<chain> ...]
 *        a chain is model names joined by "+": restore_s+upscale_s
 * Build: tools/tvcc -O2 -Wall -Isrc -o build/tools/a4k_speed tools/a4k_speed.c -ldl
 * Not for a release: a checking tool.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "a4k_shaders.h"

#define FN(ret, name, args) static ret (*name) args
FN(void *, eglGetDisplay, (void *));
FN(unsigned, eglInitialize, (void *, int *, int *));
FN(unsigned, eglBindAPI, (unsigned));
FN(unsigned, eglChooseConfig, (void *, const int *, void **, int, int *));
FN(void *, eglCreatePbufferSurface, (void *, void *, const int *));
FN(void *, eglCreateContext, (void *, void *, void *, const int *));
FN(unsigned, eglMakeCurrent, (void *, void *, void *, void *));
FN(const unsigned char *, glGetString, (unsigned));
FN(void, glFinish, (void));
FN(unsigned, glGetError, (void));
FN(void, glGenTextures, (int, unsigned *));
FN(void, glBindTexture, (unsigned, unsigned));
FN(void, glActiveTexture, (unsigned));
FN(void, glTexParameteri, (unsigned, unsigned, int));
FN(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
FN(void, glGenFramebuffers, (int, unsigned *));
FN(void, glBindFramebuffer, (unsigned, unsigned));
FN(void, glFramebufferTexture2D, (unsigned, unsigned, unsigned, unsigned, int));
FN(unsigned, glCheckFramebufferStatus, (unsigned));
FN(void, glViewport, (int, int, int, int));
FN(unsigned, glCreateShader, (unsigned));
FN(void, glShaderSource, (unsigned, int, const char *const *, const int *));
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
FN(void, glEnableVertexAttribArray, (unsigned));
FN(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void *));
FN(void, glDrawArrays, (unsigned, int, int));
FN(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void *));

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static const char vs_src[] =
    "#version 300 es\n"
    "in vec2 a_pos;\n"
    "out vec2 v_pos;\n"
    "void main() { v_pos = a_pos * 0.5 + 0.5; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

static unsigned shader(unsigned kind, const char *src)
{
    unsigned sh = glCreateShader(kind);
    int ok = 0;
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    glGetShaderiv(sh, 0x8B81, &ok);
    if (!ok) {
        char log[600] = "";
        glGetShaderInfoLog(sh, sizeof(log) - 1, NULL, log);
        fprintf(stderr, "a shader did not compile: %s\n", log);
        return 0;
    }
    return sh;
}

struct result {                     /* a kept result of a pass */
    char name[24];
    unsigned tex, fbo;
    int w, h;
};
struct built {
    unsigned prog;
    int out;                        /* index of its result */
    int in[A4K_MAX_BINDS];
};
static struct result res[64];
static int results;

static int target(const char *name, int w, int h, int fresh)
{
    int i;
    if (!fresh)
        for (i = results - 1; i >= 0; i--)
            if (!strcmp(res[i].name, name))
                return i;
    i = results++;
    snprintf(res[i].name, sizeof(res[i].name), "%s", name);
    res[i].w = w;
    res[i].h = h;
    glGenTextures(1, &res[i].tex);
    glBindTexture(0x0DE1, res[i].tex);
    glTexParameteri(0x0DE1, 0x2801, 0x2601);        /* linear, for the one pass that reads between points */
    glTexParameteri(0x0DE1, 0x2800, 0x2601);
    glTexParameteri(0x0DE1, 0x2802, 0x812F);
    glTexParameteri(0x0DE1, 0x2803, 0x812F);
    glTexImage2D(0x0DE1, 0, 0x881A /* RGBA16F */, w, h, 0, 0x1908, 0x140B /* half float */, NULL);
    glGenFramebuffers(1, &res[i].fbo);
    glBindFramebuffer(0x8D40, res[i].fbo);
    glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, res[i].tex, 0);
    if (glCheckFramebufferStatus(0x8D40) != 0x8CD5) {
        fprintf(stderr, "the chip will not draw into a half-float picture of %dx%d (status %x)\n", w, h, glCheckFramebufferStatus(0x8D40));
        exit(1);
    }
    return i;
}

static const struct a4k_pass *model(const char *name, int *count)
{
    static const struct { const char *name; const struct a4k_pass *p; int n; } all[] = {
        { "restore_s", a4k_restore_s, A4K_RESTORE_S_PASSES }, { "upscale_s", a4k_upscale_s, A4K_UPSCALE_S_PASSES },
        { "restore_m", a4k_restore_m, A4K_RESTORE_M_PASSES }, { "upscale_m", a4k_upscale_m, A4K_UPSCALE_M_PASSES },
    };
    unsigned i;
    for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        if (!strcmp(all[i].name, name)) {
            *count = all[i].n;
            return all[i].p;
        }
    return NULL;
}

int main(int argc, char **argv)
{
    static const char *const names[] = { "libmali.so", "/vendor/lib/libmali.so", "/usr/lib/libmali.so", "/system/lib/libmali.so" };
    static const int want[] = { 0x3033, 0x0001, 0x3040, 0x0040, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038 };
    static const int size[] = { 0x3057, 16, 0x3056, 16, 0x3038 };
    static const int v3[] = { 0x3098, 3, 0x3038 };
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    void *mali = NULL, *display, *config, *surface, *context;
    const char *in_file = NULL, *save_file = NULL;
    int w, h, runs = 30, i, n = 0, arg, missing = 0;
    unsigned vs, in_tex;
    unsigned char *pixels;

    if (argc < 4) {
        fprintf(stderr, "usage: a4k_speed <width> <height> [in <file>] [save <file>] [runs <n>] <chain> ...\n");
        return 2;
    }
    w = atoi(argv[1]);
    h = atoi(argv[2]);
    for (i = 0; i < 4 && !mali; i++)
        mali = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
    if (!mali) {
        fprintf(stderr, "no graphics library: %s\n", dlerror());
        return 1;
    }
#define SYM(name) do { *(void **)&name = dlsym(mali, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); missing = 1; } } while (0)
    SYM(eglGetDisplay); SYM(eglInitialize); SYM(eglBindAPI); SYM(eglChooseConfig); SYM(eglCreatePbufferSurface);
    SYM(eglCreateContext); SYM(eglMakeCurrent); SYM(glGetString); SYM(glFinish); SYM(glGetError); SYM(glGenTextures);
    SYM(glBindTexture); SYM(glActiveTexture); SYM(glTexParameteri); SYM(glTexImage2D); SYM(glGenFramebuffers);
    SYM(glBindFramebuffer); SYM(glFramebufferTexture2D); SYM(glCheckFramebufferStatus); SYM(glViewport); SYM(glCreateShader);
    SYM(glShaderSource); SYM(glCompileShader); SYM(glGetShaderiv); SYM(glGetShaderInfoLog); SYM(glCreateProgram);
    SYM(glAttachShader); SYM(glBindAttribLocation); SYM(glLinkProgram); SYM(glGetProgramiv); SYM(glUseProgram);
    SYM(glGetUniformLocation); SYM(glUniform1i); SYM(glEnableVertexAttribArray); SYM(glVertexAttribPointer); SYM(glDrawArrays);
    SYM(glReadPixels);
    if (missing)
        return 1;
    display = eglGetDisplay(NULL);
    if (!display || !eglInitialize(display, NULL, NULL) || !eglBindAPI(0x30A0) || !eglChooseConfig(display, want, &config, 1, &n) || n < 1) {
        fprintf(stderr, "no off-screen drawing\n");
        return 1;
    }
    surface = eglCreatePbufferSurface(display, config, size);
    context = eglCreateContext(display, config, NULL, v3);
    if (!surface || !context || !eglMakeCurrent(display, surface, surface, context)) {
        fprintf(stderr, "no drawing context\n");
        return 1;
    }
    printf("chip: %s; half-float drawing: %s\n", (const char *)glGetString(0x1F01),
           strstr((const char *)glGetString(0x1F03), "EXT_color_buffer_half_float") ? "listed" : "not listed");

    /* the picture to work on */
    pixels = malloc((size_t)w * h * 4 * 4);
    for (i = 0; i < w * h; i++) {
        int x = i % w, y = i / w;
        pixels[i * 4] = (unsigned char)(x * 255 / w);
        pixels[i * 4 + 1] = (unsigned char)(((x / 16 + y / 16) & 1) * 200 + 20);
        pixels[i * 4 + 2] = (unsigned char)(y * 255 / h);
        pixels[i * 4 + 3] = 255;
    }
    for (arg = 3; arg + 1 < argc; arg += 2) {
        if (!strcmp(argv[arg], "in"))
            in_file = argv[arg + 1];
        else if (!strcmp(argv[arg], "save"))
            save_file = argv[arg + 1];
        else if (!strcmp(argv[arg], "runs"))
            runs = atoi(argv[arg + 1]);
        else
            break;
    }
    if (in_file) {
        FILE *f = fopen(in_file, "rb");
        if (!f || fread(pixels, 4, (size_t)w * h, f) != (size_t)w * h) {
            fprintf(stderr, "%s could not be read as %dx%d\n", in_file, w, h);
            return 1;
        }
        fclose(f);
    }
    glGenTextures(1, &in_tex);
    glBindTexture(0x0DE1, in_tex);
    glTexParameteri(0x0DE1, 0x2801, 0x2601);
    glTexParameteri(0x0DE1, 0x2800, 0x2601);
    glTexParameteri(0x0DE1, 0x2802, 0x812F);
    glTexParameteri(0x0DE1, 0x2803, 0x812F);
    glTexImage2D(0x0DE1, 0, 0x8058 /* RGBA8 */, w, h, 0, 0x1908, 0x1401, pixels);
    vs = shader(0x8B31, vs_src);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, 0x1406, 0, 0, quad);

    for (; arg < argc; arg++) {
        static struct built pass[40];
        char chain[200], *m;
        int passes = 0, main_now, k, fetches = 0;
        double t0, t1, built_ms;
        snprintf(chain, sizeof(chain), "%s", argv[arg]);
        results = 0;
        /* result 0 stands for the picture as given */
        snprintf(res[0].name, sizeof(res[0].name), "MAIN");
        res[0].tex = in_tex;
        res[0].fbo = 0;
        res[0].w = w;
        res[0].h = h;
        results = 1;
        main_now = 0;
        t0 = now_ms();
        for (m = strtok(chain, "+"); m; m = strtok(NULL, "+")) {
            int count = 0;
            const struct a4k_pass *p = model(m, &count);
            if (!p) {
                fprintf(stderr, "no model called %s\n", m);
                return 2;
            }
            for (k = 0; k < count; k++) {
                struct built *b = &pass[passes++];
                unsigned fs = shader(0x8B30, p[k].fs);
                int ok = 0, j, first = -1;
                if (!vs || !fs)
                    return 1;
                b->prog = glCreateProgram();
                glAttachShader(b->prog, vs);
                glAttachShader(b->prog, fs);
                glBindAttribLocation(b->prog, 0, "a_pos");
                glLinkProgram(b->prog);
                glGetProgramiv(b->prog, 0x8B82, &ok);
                if (!ok) {
                    fprintf(stderr, "a pass of %s did not link\n", m);
                    return 1;
                }
                glUseProgram(b->prog);
                for (j = 0; j < A4K_MAX_BINDS; j++)
                    b->in[j] = -1;
                for (j = 0; j < p[k].binds; j++) {
                    b->in[j] = !strcmp(p[k].bind[j], "MAIN") ? main_now : target(p[k].bind[j], 0, 0, 0);
                    glUniform1i(glGetUniformLocation(b->prog, p[k].bind[j]), j);
                    if (strcmp(p[k].bind[j], "MAIN") && first < 0)
                        first = b->in[j];
                    fetches += strstr(p[k].fs, "go_0(-1.0, -1.0)") ? 9 : 1;
                }
                if (first < 0)
                    first = main_now;
                /* a pass that saves MAIN makes a new picture; the old one is still read by this pass */
                b->out = target(p[k].save, res[first].w * (p[k].twice ? 2 : 1), res[first].h * (p[k].twice ? 2 : 1), 1);
                if (!strcmp(p[k].save, "MAIN"))
                    main_now = b->out;
            }
        }
        glFinish();
        built_ms = now_ms() - t0;
        for (i = -3; i < runs; i++) {               /* three runs to warm up, then the timed ones */
            if (i == 0) {
                glFinish();
                t0 = now_ms();
            }
            for (k = 0; k < passes; k++) {
                int j;
                glBindFramebuffer(0x8D40, res[pass[k].out].fbo);
                glViewport(0, 0, res[pass[k].out].w, res[pass[k].out].h);
                glUseProgram(pass[k].prog);
                for (j = 0; j < A4K_MAX_BINDS && pass[k].in[j] >= 0; j++) {
                    glActiveTexture(0x84C0 + j);
                    glBindTexture(0x0DE1, res[pass[k].in[j]].tex);
                }
                glDrawArrays(5, 0, 4);
            }
            glFinish();
        }
        t1 = now_ms();
        printf("%-24s %2d passes, %3d picture reads a point, result %dx%d: %.1f ms a picture (shaders made ready in %.0f ms)%s\n",
               argv[arg], passes, fetches, res[main_now].w, res[main_now].h, (t1 - t0) / runs, built_ms, glGetError() ? "  [the chip reported an error]" : "");
        if (save_file && arg == argc - 1) {
            /* the result is half-float; drawn once more into ordinary bytes to read it out */
            static const char copy_fs[] =
                "#version 300 es\nprecision highp float;\nprecision highp sampler2D;\nin vec2 v_pos;\nout vec4 o;\nuniform sampler2D t;\n"
                "void main() { o = clamp(texture(t, v_pos), 0.0, 1.0); }\n";
            unsigned prog = glCreateProgram(), tex, fbo;
            int ow = res[main_now].w, oh = res[main_now].h;
            unsigned char *out = malloc((size_t)ow * oh * 4);
            FILE *f;
            glAttachShader(prog, vs);
            glAttachShader(prog, shader(0x8B30, copy_fs));
            glBindAttribLocation(prog, 0, "a_pos");
            glLinkProgram(prog);
            glGenTextures(1, &tex);
            glActiveTexture(0x84C0);
            glBindTexture(0x0DE1, tex);
            glTexImage2D(0x0DE1, 0, 0x8058, ow, oh, 0, 0x1908, 0x1401, NULL);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(0x8D40, fbo);
            glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
            glViewport(0, 0, ow, oh);
            glUseProgram(prog);
            glBindTexture(0x0DE1, res[main_now].tex);
            glUniform1i(glGetUniformLocation(prog, "t"), 0);
            glDrawArrays(5, 0, 4);
            glReadPixels(0, 0, ow, oh, 0x1908, 0x1401, out);
            if ((f = fopen(save_file, "wb"))) {
                fwrite(out, 4, (size_t)ow * oh, f);
                fclose(f);
                printf("saved %s (%dx%d)\n", save_file, ow, oh);
            }
        }
    }
    return 0;
}
