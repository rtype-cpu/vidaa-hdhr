/* Sends one HTTP POST from the TV to a service on the TV itself and prints the answer: for testing the
 * TV's own local services (phoenix at 127.0.0.1:9009). A checking tool, not part of a release.
 *
 *   http-post <port> <path> <body> [<extra header line>]
 *   http-post <port> <path> GET           (a GET instead)
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static char req[65536], resp[65536];
    struct sockaddr_in a;
    int s, n, len, got = 0;
    if (argc < 4)
        return 2;
    len = strlen(argv[3]);
    if (!strcmp(argv[3], "GET"))
        n = snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: localhost:%s\r\nConnection: close\r\n\r\n", argv[2], argv[1]);
    else
        n = snprintf(req, sizeof(req), "POST %s HTTP/1.1\r\nHost: localhost:%s\r\nContent-Type: application/json\r\n%s%sContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                 argv[2], argv[1], argc > 4 ? argv[4] : "", argc > 4 ? "\r\n" : "", len, argv[3]);
    s = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(atoi(argv[1]));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        perror("connect");
        return 1;
    }
    if (write(s, req, n) != n)
        return 1;
    while (got < (int)sizeof(resp) - 1 && (n = read(s, resp + got, sizeof(resp) - 1 - got)) > 0)
        got += n;
    resp[got] = 0;
    fputs(resp, stdout);
    putchar('\n');
    return 0;
}
