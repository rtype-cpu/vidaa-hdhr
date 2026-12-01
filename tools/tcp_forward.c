/* Forwards connections from <listen address>:<port> to 127.0.0.1:<to port>, one thread pair per
 * connection, and exits after <seconds>. For one test: letting the TV's own DLNA renderer reach the
 * relay (which listens on 127.0.0.1 only). A checking tool, not part of a release.
 *
 *   tcp-forward <listen address> <listen port> <to port> <seconds>
 */
#include <arpa/inet.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct pair { int from, to; };

static void *pump(void *p)
{
    struct pair *q = p;
    char buf[65536];
    int n;
    while ((n = read(q->from, buf, sizeof(buf))) > 0)
        if (write(q->to, buf, n) != n)
            break;
    shutdown(q->to, SHUT_WR);
    shutdown(q->from, SHUT_RD);
    free(q);
    return NULL;
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    int l, one = 1, to_port;
    if (argc < 5)
        return 2;
    to_port = atoi(argv[3]);
    signal(SIGPIPE, SIG_IGN);
    alarm(atoi(argv[4]));
    l = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(atoi(argv[2]));
    a.sin_addr.s_addr = inet_addr(argv[1]);
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(l, 8) < 0) {
        perror("bind");
        return 1;
    }
    for (;;) {
        int c = accept(l, NULL, NULL), s;
        struct sockaddr_in t;
        pthread_t th;
        struct pair *p1, *p2;
        if (c < 0)
            continue;
        s = socket(AF_INET, SOCK_STREAM, 0);
        memset(&t, 0, sizeof(t));
        t.sin_family = AF_INET;
        t.sin_port = htons(to_port);
        t.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (struct sockaddr *)&t, sizeof(t)) < 0) {
            close(c);
            close(s);
            continue;
        }
        p1 = malloc(sizeof(*p1)); p1->from = c; p1->to = s;
        p2 = malloc(sizeof(*p2)); p2->from = s; p2->to = c;
        pthread_create(&th, NULL, pump, p1); pthread_detach(th);
        pthread_create(&th, NULL, pump, p2); pthread_detach(th);
    }
}
