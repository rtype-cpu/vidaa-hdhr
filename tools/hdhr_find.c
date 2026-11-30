/* hdhr_find: asks the home network for HDHomeRuns and says what happened at each step. A test for the
 * search the relay makes (relay/hdhr-relay.c, "finding the HDHomeRun").
 * Build: tools/tvcc -O2 -Wall -o build/tools/hdhr_find tools/hdhr_find.c
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>

static unsigned crc32_le(const unsigned char *p, int n)
{
    unsigned c = 0xFFFFFFFFu;
    int k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

int main(int argc, char **argv)
{
    unsigned char req[20] = { 0x00, 0x02, 0x00, 0x0c, 0x01, 0x04, 0xff, 0xff, 0xff, 0xff, 0x02, 0x04, 0xff, 0xff, 0xff, 0xff };
    struct sockaddr_in to, me;
    struct ifaddrs *list = NULL, *i;
    unsigned crc = crc32_le(req, 16);
    int s, one = 1, r, tries, found = 0;
    req[16] = crc & 255; req[17] = (crc >> 8) & 255; req[18] = (crc >> 16) & 255; req[19] = (crc >> 24) & 255;
    printf("request ends %02x%02x%02x%02x (73cc7d8f expected for the any-type request; this one asks for tuners)\n", req[16], req[17], req[18], req[19]);
    s = socket(AF_INET, SOCK_DGRAM, 0);
    printf("socket: %d (%s)\n", s, s < 0 ? strerror(errno) : "ok");
    r = setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    printf("allow broadcast: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    r = bind(s, (struct sockaddr *)&me, sizeof(me));
    printf("bind: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(65001);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    r = sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
    printf("send to everyone (255.255.255.255): %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
    if (argc > 1) {                                 /* also straight to a known address, to tell a lost request from a lost answer */
        inet_pton(AF_INET, argv[1], &to.sin_addr);
        r = sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
        printf("send straight to the given address: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
    }
    r = getifaddrs(&list);
    printf("list of networks: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
    for (i = list; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET) {
            printf("  %s: flags 0x%x%s%s\n", i->ifa_name, i->ifa_flags, (i->ifa_flags & IFF_BROADCAST) ? ", can broadcast" : "", i->ifa_broadaddr ? ", has a broadcast address" : "");
            if ((i->ifa_flags & IFF_BROADCAST) && (i->ifa_flags & IFF_UP) && i->ifa_broadaddr) {
                to.sin_addr = ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr;
                r = sendto(s, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
                printf("  send to that network's broadcast address: %d (%s)\n", r, r < 0 ? strerror(errno) : "ok");
            }
        }
    for (tries = 0; tries < 20; tries++) {
        unsigned char buf[1500];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        struct timeval tv = { 0, 50000 };
        fd_set rd;
        int n;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        if (select(s + 1, &rd, NULL, NULL, &tv) <= 0)
            continue;
        n = recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        printf("answer: %d bytes, type %02x%02x, from an address ending .%d\n", n, buf[0], buf[1], ntohl(from.sin_addr.s_addr) & 255);
        found++;
    }
    printf("%d answer(s) in one second\n", found);
    return 0;
}
