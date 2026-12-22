/* hdhr-fetch: brings files over HTTPS with the TV's own libcurl, as a program of its own, so that nothing in
 * that library can disturb the app.
 *
 *   hdhr-fetch <cacert.pem>      then lines on standard input:  <address> <file>
 *
 * For each line it prints 1 (the file is there, whole) or 0. Addresses come by standard input because the
 * guide's holds the HDHomeRun's access code, which has no business in a process list; nor is it logged.
 * Only https, the server's certificate is always checked, and redirects are not followed. */
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>

enum { WRITEDATA = 10001, URL = 10002, TIMEOUT = 13, USERAGENT = 10018, WRITEFUNCTION = 20011, SSL_VERIFYPEER = 64, CAINFO = 10065,
       CONNECTTIMEOUT = 78, SSL_VERIFYHOST = 81, NOSIGNAL = 99, ACCEPT_ENCODING = 10102, PROTOCOLS = 181, RESPONSE_CODE = 0x200002 };
#define MOST (8 * 1024 * 1024)
static size_t got;
static size_t take(char *p, size_t size, size_t n, void *f)
{
    got += size * n;
    return got > MOST ? 0 : fwrite(p, size, n, f);
}
int main(int argc, char **argv)
{
    static const char *NAMES[] = { "libcurl.so.4", "/basic/lib/libcurl.so.4", "libcurl.so" };
    char line[1200], url[800], file[360], part[368];
    void *lib = NULL, *c;
    void *(*init)(void);
    int (*option)(void *, int, ...), (*perform)(void *), (*info)(void *, int, ...), i, lost = 0;
    const char *(*says)(int);
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (argc < 2) return 2;
    for (i = 0; i < 3 && !lib; i++) lib = dlopen(NAMES[i], RTLD_NOW);
    if (!lib && !getenv("HDHR_FETCH_AGAIN")) {          /* the TV keeps it, and what it needs, out of the usual places */
        const char *had = getenv("LD_LIBRARY_PATH");
        char dirs[4096];
        snprintf(dirs, sizeof(dirs), "%s%s/basic/lib", had ? had : "", had && had[0] ? ":" : "");
        setenv("LD_LIBRARY_PATH", dirs, 1);
        setenv("HDHR_FETCH_AGAIN", "1", 1);
        execv("/proc/self/exe", argv);
    }
    if (!lib) { fprintf(stderr, "hdhr-fetch: %s\n", dlerror()); return 3; }
    *(void **)&init = dlsym(lib, "curl_easy_init");
    *(void **)&option = dlsym(lib, "curl_easy_setopt");
    *(void **)&perform = dlsym(lib, "curl_easy_perform");
    *(void **)&info = dlsym(lib, "curl_easy_getinfo");
    *(void **)&says = dlsym(lib, "curl_easy_strerror");
    if (!init || !option || !perform || !info || !says || !(c = init())) return 3;
    if (option(c, SSL_VERIFYPEER, 1L) || option(c, SSL_VERIFYHOST, 2L) || option(c, CAINFO, argv[1]) || option(c, PROTOCOLS, 2L /* https */)) return 3;
    option(c, NOSIGNAL, 1L); option(c, CONNECTTIMEOUT, 6L); option(c, TIMEOUT, 15L); option(c, USERAGENT, "LiveTV-HDHR");
    option(c, ACCEPT_ENCODING, ""); option(c, WRITEFUNCTION, take);
    while (fgets(line, sizeof(line), stdin)) {
        int r = -1, ok = 0;
        long code = 0;
        FILE *f;
        if (lost < 2 && sscanf(line, "%799s %359s", url, file) == 2 && !strncmp(url, "https://", 8)) {
            snprintf(part, sizeof(part), "%s.part", file);
            if ((f = fopen(part, "wb"))) {
                got = 0;
                option(c, URL, url); option(c, WRITEDATA, f);
                r = perform(c);
                info(c, RESPONSE_CODE, &code);
                ok = !ferror(f);
                ok = !fclose(f) && ok && r == 0 && code == 200 && got > 0 && !rename(part, file);
                if (!ok) { unlink(part); fprintf(stderr, "hdhr-fetch: %s (%d), answer %ld\n", r ? says(r) : "refused", r, code); }
            }
            lost = r ? lost + 1 : 0;                    /* no way through: the rest are not waited for one by one */
        }
        puts(ok ? "1" : "0");
        fflush(stdout);
    }
    return 0;
}
