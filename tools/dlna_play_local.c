/* Tells the TV's own DLNA renderer to play an address, from the TV itself: the renderer replaces a
 * 127.0.0.1 address with the address of whoever sent the request, so a stream served only on the TV
 * (the relay) can be "cast" only from the TV. A checking tool, not part of a release.
 *
 *   dlna-play-local <stream address> [renderer port, default 18400]
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int post(int port, const char *action, const char *args)
{
    char body[4096], req[6000], resp[512];
    struct sockaddr_in a;
    int s, n, len;
    len = snprintf(body, sizeof(body),
                   "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                   "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">%s</u:%s>"
                   "</s:Body></s:Envelope>", action, args, action);
    n = snprintf(req, sizeof(req),
                 "POST /upnp/control/mingusavtr HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
                 "SOAPACTION: \"urn:schemas-upnp-org:service:AVTransport:1#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                 port, action, len, body);
    s = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        printf("%s: cannot connect\n", action);
        return 1;
    }
    if (write(s, req, n) != n)
        printf("%s: short write\n", action);
    n = read(s, resp, sizeof(resp) - 1);
    close(s);
    resp[n > 0 ? n : 0] = 0;
    printf("%s: %.40s\n", action, resp);
    return 0;
}

int main(int argc, char **argv)
{
    char args[2048], esc[1500];
    const char *u;
    int port = argc > 2 ? atoi(argv[2]) : 18400, k = 0;
    if (argc < 2) {
        fprintf(stderr, "usage: dlna-play-local <stream address> [port]\n");
        return 2;
    }
    for (u = argv[1]; *u && k < (int)sizeof(esc) - 6; u++)
        k += *u == '&' ? snprintf(esc + k, sizeof(esc) - k, "&amp;") : (esc[k] = *u, 1);
    esc[k] = 0;
    snprintf(args, sizeof(args), "<InstanceID>0</InstanceID><CurrentURI>%s</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>", esc);
    post(port, "SetAVTransportURI", args);
    return post(port, "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>");
}
