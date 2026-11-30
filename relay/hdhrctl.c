/* The HDHomeRun's control protocol. See hdhrctl.h.
 *
 * A request and its answer are one packet each:
 *     type (2 bytes, high first)   4 = get or set, 5 = the answer
 *     length of what follows, not counting the check (2 bytes, high first)
 *     items: tag (1 byte), length (1 byte; or 2 for 128 and over: low seven bits with the top bit set,
 *            then the rest), value
 *     check: CRC-32 of everything before it, low byte first (the same check as the discovery packet)
 * Items: 3 = the name, 4 = the value, 5 = an error message, 0x15 = the lock key (4 bytes, high first).
 * Names and values are text ending in a zero byte.
 */
#include "hdhrctl.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static char own_address[32];                       /* this machine's address on the connection last made */

static unsigned long crc32_le(const unsigned char *p, size_t n)
{
    unsigned long c = 0xFFFFFFFFul;
    int k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320ul & (0ul - (c & 1ul)));
    }
    return ~c & 0xFFFFFFFFul;
}

static size_t put_item(unsigned char *p, int tag, const void *data, size_t n)
{
    size_t at = 0;
    p[at++] = (unsigned char)tag;
    if (n < 128)
        p[at++] = (unsigned char)n;
    else {
        p[at++] = (unsigned char)(0x80 | (n & 0x7F));
        p[at++] = (unsigned char)(n >> 7);
    }
    memcpy(p + at, data, n);
    return at + n;
}

/* waits until the socket can be read (or written), up to the time left */
static int ready(int s, int for_write, int ms)
{
    struct timeval tv;
    fd_set f;
    if (ms < 1)
        ms = 1;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    FD_ZERO(&f);
    FD_SET(s, &f);
    return select(s + 1, for_write ? NULL : &f, for_write ? &f : NULL, NULL, &tv) > 0;
}

static int exchange(const char *host, const char *name, const char *value, unsigned long lock,
                    char *out, size_t room, int timeout_ms)
{
    unsigned char pkt[3072], in[3072];
    struct sockaddr_in a;
    size_t body = 0, have = 0, need = 0;
    unsigned long crc;
    int s, err = 0, result = -1;
    socklen_t len = sizeof(err);

    if (room)
        out[0] = 0;
    if (strlen(name) > 200 || (value && strlen(value) > 2400))
        return -1;
    body += put_item(pkt + 4 + body, 3, name, strlen(name) + 1);
    if (value)
        body += put_item(pkt + 4 + body, 4, value, strlen(value) + 1);
    if (lock) {
        unsigned char k[4];
        k[0] = (unsigned char)(lock >> 24); k[1] = (unsigned char)(lock >> 16); k[2] = (unsigned char)(lock >> 8); k[3] = (unsigned char)lock;
        body += put_item(pkt + 4 + body, 0x15, k, 4);
    }
    pkt[0] = 0; pkt[1] = 4;
    pkt[2] = (unsigned char)(body >> 8); pkt[3] = (unsigned char)body;
    crc = crc32_le(pkt, 4 + body);
    pkt[4 + body] = (unsigned char)crc; pkt[5 + body] = (unsigned char)(crc >> 8);
    pkt[6 + body] = (unsigned char)(crc >> 16); pkt[7 + body] = (unsigned char)(crc >> 24);

    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(HDHRCTL_PORT);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1)
        return -1;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        if (errno != EINPROGRESS || !ready(s, 1, timeout_ms) ||
            getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0)
            goto done;
    }
    {
        struct sockaddr_in me;
        socklen_t ml = sizeof(me);
        if (getsockname(s, (struct sockaddr *)&me, &ml) == 0)
            inet_ntop(AF_INET, &me.sin_addr, own_address, sizeof(own_address));
    }
    if (send(s, pkt, 8 + body, 0) != (ssize_t)(8 + body))
        goto done;
    while (have < 4 || have < need) {
        ssize_t n;
        if (!ready(s, 0, timeout_ms))
            goto done;
        n = recv(s, in + have, sizeof(in) - have, 0);
        if (n <= 0)
            goto done;
        have += (size_t)n;
        if (have >= 4) {
            need = 8 + (((size_t)in[2] << 8) | in[3]);
            if (need > sizeof(in))
                goto done;
        }
    }
    crc = crc32_le(in, need - 4);
    if (in[1] != 5 || in[need - 4] != (crc & 255) || in[need - 3] != ((crc >> 8) & 255) ||
        in[need - 2] != ((crc >> 16) & 255) || in[need - 1] != ((crc >> 24) & 255))
        goto done;
    {
        size_t i = 4, end = need - 4;
        result = 0;
        while (i + 2 <= end) {
            int tag = in[i];
            size_t n = in[i + 1];
            i += 2;
            if (n & 0x80) {
                if (i >= end)
                    break;
                n = (n & 0x7F) | ((size_t)in[i++] << 7);
            }
            if (i + n > end)
                break;
            if ((tag == 4 || tag == 5) && room) {
                size_t take = n < room - 1 ? n : room - 1;
                memcpy(out, in + i, take);
                out[take] = 0;                          /* the text has its own closing zero as well */
                if (tag == 5)
                    result = 1;
            }
            i += n;
        }
    }
done:
    close(s);
    return result;
}

int hdhrctl_get(const char *host, const char *name, char *out, size_t room, int timeout_ms)
{
    return exchange(host, name, NULL, 0, out, room, timeout_ms);
}

int hdhrctl_set(const char *host, const char *name, const char *value, unsigned long lock,
                char *out, size_t room, int timeout_ms)
{
    return exchange(host, name, value, lock, out, room, timeout_ms);
}

int hdhrctl_add_pids(const char *host, const char *tuner, const unsigned *pids, int count,
                     unsigned long key, char *message, size_t room, int timeout_ms)
{
    unsigned char want[8192 / 8];                   /* one bit for each of the 8192 packet numbers */
    char name[64], now[2048], next[2400];
    const char *p;
    int r, i, lo, at = 0;

    if (room)
        message[0] = 0;
    if (strlen(tuner) > 20)
        return -1;
    snprintf(name, sizeof(name), "/%s/filter", tuner);
    r = hdhrctl_get(host, name, now, sizeof(now), timeout_ms);
    if (r != 0) {
        if (r == 1 && room)
            snprintf(message, room, "%s", now);
        return r;
    }
    /* the filter is a list like "0x0000 0x0107 0x0910-0x0912": mark what it passes now, add ours */
    memset(want, 0, sizeof(want));
    for (p = now; *p; ) {
        char *end;
        unsigned long a, b;
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        a = strtoul(p, &end, 16);
        if (end == p)
            break;
        b = a;
        if (*end == '-') {
            p = end + 1;
            b = strtoul(p, &end, 16);
        }
        for (; a <= b && a < 8192; a++)
            want[a >> 3] |= (unsigned char)(1 << (a & 7));
        p = end;
    }
    for (i = 0, r = 1; i < count; i++)
        if (pids[i] < 8192) {
            if (!(want[pids[i] >> 3] & (1 << (pids[i] & 7))))
                r = 0;                              /* something to add */
            want[pids[i] >> 3] |= (unsigned char)(1 << (pids[i] & 7));
        }
    if (r)
        return 0;                                   /* it passes them all already */
    for (i = 0, lo = -1; i <= 8192 && at < (int)sizeof(next) - 16; i++) {
        int on = i < 8192 && (want[i >> 3] & (1 << (i & 7)));
        if (on && lo < 0)
            lo = i;
        if (!on && lo >= 0) {
            at += snprintf(next + at, sizeof(next) - (size_t)at, lo == i - 1 ? "%s0x%04x" : "%s0x%04x-0x%04x", at ? " " : "", (unsigned)lo, (unsigned)(i - 1));
            lo = -1;
        }
    }
    /* The stream holds the tuner's lock and a set is refused ("resource locked by ..."): open it. */
    snprintf(name, sizeof(name), "/%s/lockkey", tuner);
    r = hdhrctl_set(host, name, "force", 0, now, sizeof(now), timeout_ms);
    if (r != 0) {
        if (r == 1 && room)
            snprintf(message, room, "%s", now);
        return r;
    }
    snprintf(name, sizeof(name), "/%s/filter", tuner);
    r = hdhrctl_set(host, name, next, 0, now, sizeof(now), timeout_ms);
    if (room)
        snprintf(message, room, "%s", now);
    if (key) {
        /* Locked again, with our own key, whether or not the filter was taken: left unlocked, the box
         * gives this tuner to the next request for a channel and cuts this stream off. */
        char num[24], got[128];
        snprintf(num, sizeof(num), "%lu", key);
        snprintf(name, sizeof(name), "/%s/lockkey", tuner);
        if (hdhrctl_set(host, name, num, 0, got, sizeof(got), timeout_ms) != 0 && r == 0 && room)
            snprintf(message, room, "the filter was set but the tuner could not be locked again: %s", got);
    }
    return r;
}

int hdhrctl_release(const char *host, const char *tuner, unsigned long key, int timeout_ms)
{
    char name[64], got[128];
    int r;
    if (strlen(tuner) > 20)
        return -1;
    snprintf(name, sizeof(name), "/%s/lockkey", tuner);
    r = hdhrctl_set(host, name, "none", key, got, sizeof(got), timeout_ms);
    /* with the wrong key the box answers without an error and simply leaves the lock on: look */
    if (r == 0 && strcmp(got, "none"))
        r = 1;
    return r;
}

int hdhrctl_release_stale(const char *host, int tuners, int timeout_ms)
{
    char name[64], lock[128], target[256];
    int i, opened = 0;
    for (i = 0; i < tuners; i++) {
        snprintf(name, sizeof(name), "/tuner%d/lockkey", i);
        if (hdhrctl_get(host, name, lock, sizeof(lock), timeout_ms) < 0)
            return opened ? opened : -1;
        if (!own_address[0] || strcmp(lock, own_address))
            continue;                               /* not locked, or locked from somewhere else */
        snprintf(name, sizeof(name), "/tuner%d/target", i);
        if (hdhrctl_get(host, name, target, sizeof(target), timeout_ms) != 0 || strcmp(target, "none"))
            continue;                               /* it is sending to someone: in use, leave it */
        snprintf(name, sizeof(name), "/tuner%d/lockkey", i);
        if (hdhrctl_set(host, name, "force", 0, lock, sizeof(lock), timeout_ms) == 0)
            opened++;
    }
    return opened;
}
