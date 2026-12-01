/* A very small web server for trying things on the TV: serves the files of one folder on
 * 127.0.0.1:<port>, with the content types an HLS player expects, byte ranges, and the header that
 * lets a page from another origin read them. One request at a time per connection; it ends by itself
 * after <minutes> (default 30).
 *   mini_httpd <port> <folder> [minutes]
 * Every request is written to stderr, which is how one sees what a player really asked for.
 * Not for a release: a checking tool. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *type_of(const char *path)
{
    const char *e = strrchr(path, '.');
    if (!e) return "application/octet-stream";
    if (!strcmp(e, ".m3u8")) return "application/vnd.apple.mpegurl";
    if (!strcmp(e, ".ts")) return "video/mp2t";
    if (!strcmp(e, ".mpd")) return "application/dash+xml";
    if (!strcmp(e, ".html")) return "text/html";
    if (!strcmp(e, ".txt")) return "text/plain";
    return "application/octet-stream";
}

static void serve(int c, const char *root)
{
    static char req[8192], buf[65536];
    char path[1024], full[1400], head[600], *p, *range;
    int n = 0, r, fd, head_only;
    long long from = 0, to = -1, size, left;
    struct stat st;
    while (n < (int)sizeof(req) - 1 && (r = read(c, req + n, sizeof(req) - 1 - n)) > 0) {
        n += r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (n <= 0) return;
    head_only = !strncmp(req, "HEAD ", 5);
    if (strncmp(req, "GET ", 4) && !head_only) {
        if (!strncmp(req, "OPTIONS ", 8))
            dprintf(c, "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: *\r\nConnection: close\r\n\r\n");
        return;
    }
    p = strchr(req, ' ') + 1;
    for (n = 0; p[n] && p[n] != ' ' && p[n] != '?' && n < (int)sizeof(path) - 1; n++)
        path[n] = p[n];
    path[n] = 0;
    range = strstr(req, "\r\nRange: bytes=");
    if (!range) range = strstr(req, "\r\nrange: bytes=");
    if (range) sscanf(range + 15, "%lld-%lld", &from, &to);
    {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        char *ua = strstr(req, "\r\nUser-Agent: "), agent[90] = "";
        if (ua) { ua += 14; for (n = 0; ua[n] && ua[n] != '\r' && n < 88; n++) agent[n] = ua[n]; agent[n] = 0; }
        fprintf(stderr, "%02d:%02d:%02d %s %s%s%s  [%s]\n", tm->tm_hour, tm->tm_min, tm->tm_sec, head_only ? "HEAD" : "GET", path,
                range ? "  range " : "", range ? "yes" : "", agent);
    }
    if (strstr(path, "..")) return;
    snprintf(full, sizeof(full), "%s%s", root, path);
    fd = open(full, O_RDONLY);
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        dprintf(c, "HTTP/1.1 404 Not Found\r\nAccess-Control-Allow-Origin: *\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        if (fd >= 0) close(fd);
        return;
    }
    size = st.st_size;
    if (to < 0 || to >= size) to = size - 1;
    if (from < 0 || from > to) from = 0;
    left = to - from + 1;
    n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\n"
                 "Access-Control-Allow-Origin: *\r\nCache-Control: no-cache\r\nConnection: close\r\n",
                 range ? "206 Partial Content" : "200 OK", type_of(path), left);
    if (range)
        n += snprintf(head + n, sizeof(head) - n, "Content-Range: bytes %lld-%lld/%lld\r\n", from, to, size);
    snprintf(head + n, sizeof(head) - n, "\r\n");
    if (write(c, head, strlen(head)) < 0) { close(fd); return; }
    if (!head_only) {
        lseek(fd, from, SEEK_SET);
        while (left > 0 && (r = read(fd, buf, left > (long long)sizeof(buf) ? sizeof(buf) : (size_t)left)) > 0) {
            if (write(c, buf, r) != r) break;
            left -= r;
        }
    }
    close(fd);
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    int s, one = 1;
    if (argc < 3) return 2;
    alarm((argc > 3 ? atoi(argv[3]) : 30) * 60);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    s = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(atoi(argv[1]));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 16) < 0) { perror("mini_httpd"); return 1; }
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        if (fork() == 0) { close(s); serve(c, argv[2]); close(c); _exit(0); }
        close(c);
    }
}
