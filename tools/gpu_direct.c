/*
 * gpu_direct: can the TV's graphics chip draw straight into the memory the video plane shows?
 *
 * Today the graphics helper draws a picture off screen and copies it out (glReadPixels) into the
 * display memory. This probe takes display memory the same way the helper does, looks for the file
 * descriptor that stands for it (a Linux dma-buf), asks the graphics library to treat that memory as a
 * drawing target (EGL_EXT_image_dma_buf_import), draws a known pattern into it, and checks through the
 * ordinary mapping that the bytes arrived. It then times both ways of filling a picture.
 *
 * Nothing is connected to the video window and nothing is shown, unless "show" is given: then the
 * drawn pictures are put on the video plane for five seconds.
 *
 * Usage: gpu_direct <width> <height> [show]
 * Build: tools/tvcc -O2 -Wall -o build/tools/gpu_direct tools/gpu_direct.c -ldl
 */
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

#define FN(ret, name, args) static ret (*name) args
FN(void *, eglGetDisplay, (void *));
FN(unsigned, eglInitialize, (void *, int *, int *));
FN(unsigned, eglBindAPI, (unsigned));
FN(unsigned, eglChooseConfig, (void *, const int *, void **, int, int *));
FN(void *, eglCreatePbufferSurface, (void *, void *, const int *));
FN(void *, eglCreateContext, (void *, void *, void *, const int *));
FN(unsigned, eglMakeCurrent, (void *, void *, void *, void *));
FN(const char *, eglQueryString, (void *, int));
FN(int, eglGetError, (void));
FN(void *, eglCreateImageKHR, (void *, void *, unsigned, void *, const int *));
FN(void, glEGLImageTargetTexture2DOES, (unsigned, void *));
FN(const unsigned char *, glGetString, (unsigned));
FN(void, glFinish, (void));
FN(unsigned, glGetError, (void));
FN(void, glGenTextures, (int, unsigned *));
FN(void, glBindTexture, (unsigned, unsigned));
FN(void, glActiveTexture, (unsigned));
FN(void, glTexParameteri, (unsigned, unsigned, int));
FN(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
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
FN(unsigned, glCreateProgram, (void));
FN(void, glAttachShader, (unsigned, unsigned));
FN(void, glBindAttribLocation, (unsigned, unsigned, const char *));
FN(void, glLinkProgram, (unsigned));
FN(void, glGetProgramiv, (unsigned, unsigned, int *));
FN(void, glUseProgram, (unsigned));
FN(int, glGetUniformLocation, (unsigned, const char *));
FN(void, glUniform1i, (int, int));
FN(void, glUniform1f, (int, float));
FN(void, glEnableVertexAttribArray, (unsigned));
FN(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void *));
FN(void, glDrawArrays, (unsigned, int, int));
FN(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void *));

static void *mali;
static int missing;
#define SYM(name) do { *(void **)&name = dlsym(mali, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); missing = 1; } } while (0)

static const char vs[] =
    "#version 300 es\n"
    "in vec2 a_pos;\n"
    "void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

/* reads a full-size picture twice a pixel and packs it Y U Y V, as the helper's last pass does for HD;
 * the brightness is a ramp across the picture, moved along by u_shift, so the result can be checked */
static const char fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_src;\n"
    "uniform float u_shift;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  vec3 a = texelFetch(u_src, ivec2(p.x * 2, p.y), 0).rgb, b = texelFetch(u_src, ivec2(p.x * 2 + 1, p.y), 0).rgb;\n"
    "  float y = fract(float(p.x) / 256.0 + u_shift);\n"
    "  o = vec4(y, 0.5 + 0.0 * a.g, y + 0.0 * b.r, 0.5);\n"
    "}\n";

static unsigned shader(unsigned type, const char *src)
{
    unsigned sh = glCreateShader(type);
    int ok = 0;
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    glGetShaderiv(sh, 0x8B81, &ok);
    if (!ok) { fprintf(stderr, "shader did not compile\n"); exit(1); }
    return sh;
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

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
    volatile sig_atomic_t connected, allocated;
} disp;

static void release(void)
{
    if (disp.connected) {
        disp.SetMute(disp.handle, 0x80000000u);
        disp.DisconnectInput(disp.handle, 0);
        disp.SetUnMute(disp.handle, 0x80000000u);
        disp.connected = 0;
    }
    if (disp.allocated) {
        disp.Free(&disp.req.address);
        disp.allocated = 0;
    }
}
static void on_signal(int sig) { signal(sig, SIG_DFL); release(); raise(sig); }

/* the open descriptors, as "number=what it is" lines; with show = 1 prints those not in `before` */
static int list_fds(char *list, size_t room, const char *before, int *found, int max_found)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0;
    if (list) list[0] = 0;
    if (!d) return 0;
    while ((e = readdir(d))) {
        char path[64], what[256], line[300];
        ssize_t len;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "/proc/self/fd/%s", e->d_name);
        len = readlink(path, what, sizeof(what) - 1);
        if (len < 0) continue;
        what[len] = 0;
        snprintf(line, sizeof(line), "%s=%s;", e->d_name, what);
        if (list && strlen(list) + strlen(line) < room) strcat(list, line);
        if (before && !strstr(before, line)) {
            int fd = atoi(e->d_name);
            long long size = strstr(what, "dmabuf") ? lseek64(fd, 0, SEEK_END) : -1;   /* never seek the listing itself */
            printf("  new descriptor %d: %s (size %lld)\n", fd, what, size);
            if (found && n < max_found && strstr(what, "dmabuf")) found[n++] = fd;
        }
    }
    closedir(d);
    return n;
}

int main(int argc, char **argv)
{
    static const char *const names[] = { "libmali.so", "/vendor/lib/libmali.so", "/usr/lib/libmali.so", "/system/lib/libmali.so" };
    static const int want[] = { 0x3033, 0x0001, 0x3040, 0x0040, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038 };
    static const int size[] = { 0x3057, 16, 0x3056, 16, 0x3038 };
    static const int v3[] = { 0x3098, 3, 0x3038 };
    static const float quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static char name[16] = "MI_DISP_HD0";
    static char before[8192];
    struct { char *name; unsigned zero[15]; } query;
    unsigned which[3] = { 1, 0, 0 }, connect[3] = { 1, 1, 0 }, count = 0xAAAAAAAAu;
    unsigned long long out[2] = { 0, 0 };
    void *display, *config = NULL, *surface, *context, *dfblib, *dfb = NULL, *mi, *image[2] = { NULL, NULL };
    int (*dfb_init)(int *, char ***);
    int (*dfb_create)(void **);
    int w = argc > 1 ? atoi(argv[1]) : 1920, h = argc > 2 ? atoi(argv[2]) : 1080, show = argc > 3 && !strcmp(argv[3], "show");
    int n = 0, i, r, found[8], nfound, dmabuf = -1, u_shift, ok_direct = 0, runs = 100;
    size_t picture;
    unsigned char *pixels;
    unsigned src, plain, fbo_plain, tex[2], fbo[2] = { 0, 0 }, prog;
    const char *ext;
    double t;

    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGALRM, on_signal);
    alarm(argc > 3 ? 60 : 40);                      /* never left running */
    if (w < 64 || h < 64 || w > 3840 || h > 2160 || (w & 7)) { fprintf(stderr, "size not usable\n"); return 2; }
    picture = ((size_t)w * h * 2 + 4095) & ~(size_t)4095;

    for (i = 0; i < 4 && !mali; i++)
        mali = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
    if (!mali) { fprintf(stderr, "the graphics library could not be loaded: %s\n", dlerror()); return 1; }
    SYM(eglGetDisplay); SYM(eglInitialize); SYM(eglBindAPI); SYM(eglChooseConfig); SYM(eglCreatePbufferSurface);
    SYM(eglCreateContext); SYM(eglMakeCurrent); SYM(eglQueryString); SYM(eglGetError); SYM(eglCreateImageKHR);
    SYM(glEGLImageTargetTexture2DOES); SYM(glGetString); SYM(glFinish); SYM(glGetError); SYM(glGenTextures); SYM(glBindTexture);
    SYM(glActiveTexture); SYM(glTexParameteri); SYM(glTexImage2D); SYM(glPixelStorei); SYM(glGenFramebuffers);
    SYM(glBindFramebuffer); SYM(glFramebufferTexture2D); SYM(glCheckFramebufferStatus); SYM(glViewport); SYM(glCreateShader);
    SYM(glShaderSource); SYM(glCompileShader); SYM(glGetShaderiv); SYM(glCreateProgram); SYM(glAttachShader);
    SYM(glBindAttribLocation); SYM(glLinkProgram); SYM(glGetProgramiv); SYM(glUseProgram); SYM(glGetUniformLocation);
    SYM(glUniform1i); SYM(glUniform1f); SYM(glEnableVertexAttribArray); SYM(glVertexAttribPointer); SYM(glDrawArrays);
    SYM(glReadPixels);
    if (missing) return 1;
    display = eglGetDisplay(NULL);
    if (!display || !eglInitialize(display, NULL, NULL)) { fprintf(stderr, "no display\n"); return 1; }
    eglBindAPI(0x30A0);
    if (!eglChooseConfig(display, want, &config, 1, &n) || n < 1) { fprintf(stderr, "no GPU configuration\n"); return 1; }
    surface = eglCreatePbufferSurface(display, config, size);
    context = eglCreateContext(display, config, NULL, v3);
    if (!surface || !context || !eglMakeCurrent(display, surface, surface, context)) { fprintf(stderr, "no drawing context\n"); return 1; }
    ext = eglQueryString(display, 0x3055);
    printf("graphics library says: dma-buf import %s, image base %s, texture from image %s\n",
           ext && strstr(ext, "EGL_EXT_image_dma_buf_import") ? "yes" : "NO",
           ext && strstr(ext, "EGL_KHR_image_base") ? "yes" : "NO",
           strstr((const char *)glGetString(0x1F03), "GL_OES_EGL_image") ? "yes" : "NO");

    /* the display library only works in a program that has joined the TV's graphics system */
    dfblib = dlopen("libdirectfb-1.4.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!dfblib) { fprintf(stderr, "cannot load the graphics system library\n"); return 1; }
    *(void **)&dfb_init = dlsym(dfblib, "DirectFBInit");
    *(void **)&dfb_create = dlsym(dfblib, "DirectFBCreate");
    if (!dfb_init || !dfb_create || dfb_init(NULL, NULL) != 0 || dfb_create(&dfb) != 0) { fprintf(stderr, "could not join the graphics system\n"); return 1; }
    signal(SIGTERM, on_signal); signal(SIGINT, on_signal); signal(SIGHUP, on_signal);
    signal(SIGSEGV, on_signal); signal(SIGBUS, on_signal); signal(SIGABRT, on_signal);
    mi = dlopen("libmi.so", RTLD_NOW);
    if (!mi) { fprintf(stderr, "cannot load libmi.so\n"); return 1; }
#define MI(field, sym) *(void **)&disp.field = dlsym(mi, sym)
    MI(GetHandle, "MI_DISP_GetHandle"); MI(GetConnectedNum, "MI_DISP_GetConnectedNum"); MI(ConnectInput, "MI_DISP_ConnectInput");
    MI(DisconnectInput, "MI_DISP_DisconnectInput"); MI(SetMute, "MI_DISP_SetMute"); MI(SetUnMute, "MI_DISP_SetUnMute");
    MI(Flip, "MI_DISP_Flip"); MI(ApplySetting, "MI_DISP_ApplySetting"); MI(Allocate, "MI_OS_AllocateIommuMemory");
    MI(Free, "MI_OS_FreeIommuMemory"); MI(Pa2Va, "MI_OS_Pa2NonCachedVa");
    if (!disp.GetHandle || !disp.GetConnectedNum || !disp.ConnectInput || !disp.DisconnectInput || !disp.SetMute || !disp.SetUnMute ||
        !disp.Flip || !disp.ApplySetting || !disp.Allocate || !disp.Free || !disp.Pa2Va) { fprintf(stderr, "display functions missing\n"); return 1; }
    memset(&query, 0, sizeof(query));
    query.name = name;
    r = disp.GetHandle(&query, &disp.handle);
    if (r != 0 || !disp.handle) { fprintf(stderr, "no display window (%d)\n", r); return 1; }
    r = disp.GetConnectedNum(disp.handle, which, &count);
    if (r != 0 || count != 0) { fprintf(stderr, "the video window is in use (%u connected)\n", count); return 1; }

    list_fds(before, sizeof(before), NULL, NULL, 0);
    memset(&disp.req, 0, sizeof(disp.req));
    strcpy(disp.req.tag, "disp_photo");
    disp.req.size = (unsigned)(picture * 2);
    disp.req.mapping = 1;
    r = disp.Allocate(&disp.req);
    if (r != 0 || !disp.req.address) { fprintf(stderr, "no display memory (%d)\n", r); return 1; }
    disp.allocated = 1;
    printf("display memory: %u bytes at address 0x%llx\n", disp.req.size, disp.req.address);
    printf("after taking the memory:\n");
    nfound = list_fds(NULL, 0, before, found, 8);
    list_fds(before, sizeof(before), NULL, NULL, 0);
    r = disp.Pa2Va(disp.req.address, out);
    if (r != 0 || !out[0]) { fprintf(stderr, "no pointer for the display memory (%d)\n", r); release(); return 1; }
    pixels = (unsigned char *)(size_t)out[0];
    printf("after mapping it:\n");
    i = list_fds(NULL, 0, before, found + nfound, 8 - nfound);
    nfound += i;
    printf("request block after the call, bytes 48 on:");
    for (i = 48; i < (int)sizeof(disp.req); i++) printf(" %02x", ((unsigned char *)&disp.req)[i]);
    printf("\n");
    for (i = 0; i < nfound; i++)
        if (lseek64(found[i], 0, SEEK_END) >= (long long)(picture * 2)) { dmabuf = found[i]; break; }
    printf("%d dma-buf descriptor(s) appeared; using %d\n", nfound, dmabuf);

    /* a source picture and the program */
    glGenTextures(1, &src);
    glActiveTexture(0x84C0);
    glBindTexture(0x0DE1, src);
    glTexParameteri(0x0DE1, 0x2801, 0x2600); glTexParameteri(0x0DE1, 0x2800, 0x2600);
    glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, NULL);
    prog = glCreateProgram();
    glAttachShader(prog, shader(0x8B31, vs));
    glAttachShader(prog, shader(0x8B30, fs));
    glBindAttribLocation(prog, 0, "a_pos");
    glLinkProgram(prog);
    glGetProgramiv(prog, 0x8B82, &n);
    if (!n) { fprintf(stderr, "program did not link\n"); release(); return 1; }
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "u_src"), 0);
    u_shift = glGetUniformLocation(prog, "u_shift");
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, 0x1406, 0, 0, quad);
    glPixelStorei(0x0D05, 1);
    glViewport(0, 0, w / 2, h);

    /* the present way: draw into an ordinary texture, copy out into the display memory */
    glGenTextures(1, &plain);
    glActiveTexture(0x84C1);
    glBindTexture(0x0DE1, plain);
    glTexParameteri(0x0DE1, 0x2801, 0x2600); glTexParameteri(0x0DE1, 0x2800, 0x2600);
    glTexImage2D(0x0DE1, 0, 0x8058, w / 2, h, 0, 0x1908, 0x1401, NULL);
    glGenFramebuffers(1, &fbo_plain);
    glBindFramebuffer(0x8D40, fbo_plain);
    glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, plain, 0);
    for (i = 0; i < 5; i++) { glDrawArrays(5, 0, 4); glReadPixels(0, 0, w / 2, h, 0x1908, 0x1401, pixels); }
    t = now_ms();
    for (i = 0; i < runs; i++) {
        glUniform1f(u_shift, (float)i / 256.0f);
        glDrawArrays(5, 0, 4);
        glReadPixels(0, 0, w / 2, h, 0x1908, 0x1401, pixels + (i & 1) * picture);
    }
    printf("draw and copy out (the present way), %dx%d: %.2f ms a picture\n", w, h, (now_ms() - t) / runs);

    /* the direct way: the display memory itself as the drawing target */
    if (dmabuf >= 0) {
        for (i = 0; i < 2; i++) {
            int attrs[] = { 0x3057, w / 2, 0x3056, h, 0x3271, 0x34324241 /* 'AB24': bytes R G B A */,
                            0x3272, dmabuf, 0x3273, (int)(i * picture), 0x3274, w * 2, 0x3038 };
            image[i] = eglCreateImageKHR(display, NULL, 0x3270, NULL, attrs);
            if (!image[i]) { printf("picture %d: the graphics library refused the memory (EGL error 0x%x)\n", i, eglGetError()); break; }
            glGenTextures(1, &tex[i]);
            glActiveTexture(0x84C2 + i);
            glBindTexture(0x0DE1, tex[i]);
            glTexParameteri(0x0DE1, 0x2801, 0x2600); glTexParameteri(0x0DE1, 0x2800, 0x2600);
            glEGLImageTargetTexture2DOES(0x0DE1, image[i]);
            glGenFramebuffers(1, &fbo[i]);
            glBindFramebuffer(0x8D40, fbo[i]);
            glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex[i], 0);
            r = (int)glCheckFramebufferStatus(0x8D40);
            if (r != 0x8CD5 || glGetError()) { printf("picture %d: not usable as a drawing target (status 0x%x)\n", i, r); break; }
        }
        if (i == 2) {
            int bad = 0, row, x;
            memset(pixels, 0x11, picture * 2);
            for (i = 0; i < 2; i++) {
                glBindFramebuffer(0x8D40, fbo[i]);
                glUniform1f(u_shift, i * 0.25f);
                glDrawArrays(5, 0, 4);
            }
            glFinish();
            for (i = 0; i < 2; i++)
                for (row = 0; row < h; row += h / 7)
                    for (x = 3; x < w / 2; x += w / 2 / 9) {
                        const unsigned char *p = pixels + i * picture + (size_t)row * w * 2 + (size_t)x * 4;
                        int expect = (int)((x % 256) + i * 64) % 256;
                        if (abs(p[0] - expect) > 2 || abs(p[2] - expect) > 2 || abs(p[1] - 128) > 2 || abs(p[3] - 128) > 2) {
                            if (bad < 4)
                                printf("  picture %d row %d x %d: bytes %d %d %d %d, expected %d 128 %d 128\n", i, row, x, p[0], p[1], p[2], p[3], expect, expect);
                            bad++;
                        }
                    }
            printf("drawing straight into the display memory: %s (%d of 126 checked points wrong)\n", bad ? "WRONG BYTES" : "bytes arrived as drawn", bad);
            ok_direct = !bad;
            t = now_ms();
            for (i = 0; i < runs; i++) {
                glBindFramebuffer(0x8D40, fbo[i & 1]);
                glUniform1f(u_shift, (float)i / 256.0f);
                glDrawArrays(5, 0, 4);
                glFinish();
            }
            printf("draw straight in (finished each time), %dx%d: %.2f ms a picture\n", w, h, (now_ms() - t) / runs);
        }
    } else
        printf("no descriptor for the display memory was found, so the direct way could not be tried\n");

    if (show && ok_direct) {
        /* five seconds on the video plane, the ramp sliding sideways */
        static unsigned char frame[176 + 64];
        unsigned short w16 = (unsigned short)w;
        unsigned long long ones = ~0ull, address;
        unsigned v;
        frame[0x20] = 8; frame[0x21] = 8;
        memcpy(frame + 0x22, &w16, 2); memcpy(frame + 0x24, &w16, 2);
        memcpy(frame + 0x48, &ones, 8);
        v = 50000; memcpy(frame + 0x54, &v, 4);
        v = (unsigned)w; memcpy(frame + 0x60, &v, 4);
        v = (unsigned)h; memcpy(frame + 0x64, &v, 4);
        v = 1; memcpy(frame + 0x7c, &v, 4);
        v = 1; memcpy(frame + 0x84, &v, 4);
        r = disp.ConnectInput(disp.handle, 0, connect);
        if (r > 2) printf("the display did not connect (%d)\n", r);
        else {
            disp.connected = 1;
            disp.SetMute(disp.handle, 0x80000000u);
            for (i = 0; i < 250; i++) {
                double due = now_ms() + 20.0;
                glBindFramebuffer(0x8D40, fbo[i & 1]);
                glUniform1f(u_shift, (float)i / 250.0f);
                glDrawArrays(5, 0, 4);
                glFinish();
                address = disp.req.address + (unsigned long long)(i & 1) * picture;
                memcpy(frame + 0x08, &address, 8);
                r = disp.Flip(disp.handle, frame);
                if (i == 0) {
                    int r2 = disp.ApplySetting(disp.handle), r3 = disp.SetUnMute(disp.handle, 0x80000000u);
                    printf("first picture: flip %d, apply %d, unmute %d\n", r, r2, r3);
                }
                while (now_ms() < due) usleep(1000);
            }
            printf("250 pictures shown\n");
        }
    }
    release();
    printf("released\n");
    fflush(stdout);
    _exit(0);
}
