// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal loopback HTTP server for the offline media test page. The Files app crashes
// on this port, so Safari opens http://127.0.0.1:8765/ and plays the local clips with
// Range requests; no external network is involved.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MEDIA_ROOT
#define MEDIA_ROOT "/private/var/ngpu/media"
#endif
#ifndef MEDIA_PORT
#define MEDIA_PORT 8765
#endif

static void send_all(int fd, const char *buf, size_t size)
{
    while (size) {
        ssize_t n = send(fd, buf, size, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return;
        }
        buf += n;
        size -= (size_t)n;
    }
}

static void reply(int fd, int code, const char *reason, const char *extra)
{
    char head[512];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.0 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n%s\r\n",
                     code, reason, strlen(extra), extra);
    if (n > 0) send_all(fd, head, (size_t)n);
}

static const char *find_range_header(const char *request)
{
    static const char key[] = "range: bytes=";
    const char *line = strstr(request, "\r\n");
    while (line) {
        line += 2;
        const char *next = strstr(line, "\r\n");
        if (!next) break;
        if ((size_t)(next - line) >= sizeof(key) - 1 &&
            strncasecmp(line, key, sizeof(key) - 1) == 0) {
            return line + sizeof(key) - 1;
        }
        line = next;
    }
    return NULL;
}

static const char *mime_for(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (!strcasecmp(dot, ".html") || !strcasecmp(dot, ".htm")) return "text/html; charset=utf-8";
    if (!strcasecmp(dot, ".mp4") || !strcasecmp(dot, ".m4v")) return "video/mp4";
    if (!strcasecmp(dot, ".m4a")) return "audio/mp4";
    if (!strcasecmp(dot, ".aac")) return "audio/aac";
    if (!strcasecmp(dot, ".wav")) return "audio/wav";
    if (!strcasecmp(dot, ".txt")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static void serve(int fd)
{
    char request[4096];
    size_t used = 0;
    while (used + 1 < sizeof request) {
        ssize_t n = recv(fd, request + used, sizeof request - 1 - used, 0);
        if (n <= 0) return;
        used += (size_t)n;
        request[used] = 0;
        if (strstr(request, "\r\n\r\n")) break;
    }
    char method[16] = {0}, target[1024] = {0};
    if (sscanf(request, "%15s %1023s", method, target) != 2) return;
    if (strcmp(method, "GET") && strcmp(method, "HEAD")) {
        reply(fd, 405, "Method Not Allowed", "Only GET and HEAD are supported\n");
        return;
    }
    if (target[0] != '/') {
        reply(fd, 400, "Bad Request", "Bad path\n");
        return;
    }
    char path[1200];
    if (!strcmp(target, "/")) snprintf(path, sizeof path, "/index.html");
    else snprintf(path, sizeof path, "%s", target);
    if (strstr(path, "..") || strchr(path, '\\')) {
        reply(fd, 400, "Bad Request", "Bad path\n");
        return;
    }
    char full[1400];
    snprintf(full, sizeof full, "%s%s", MEDIA_ROOT, path);
    struct stat st;
    if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
        reply(fd, 404, "Not Found", "Not found\n");
        return;
    }
    int file = open(full, O_RDONLY);
    if (file < 0) {
        reply(fd, 403, "Forbidden", "Cannot open\n");
        return;
    }
    unsigned long long total = (unsigned long long)st.st_size;
    unsigned long long start = 0, end = total ? total - 1 : 0;
    int partial = 0;
    const char *range = find_range_header(request);
    if (range) {
        unsigned long long a = 0, b = 0;
        if (sscanf(range, "%llu-%llu", &a, &b) == 2) {
            if (a <= b && a < total) {
                start = a;
                end = b < total ? b : total - 1;
                partial = 1;
            } else {
                close(file);
                reply(fd, 416, "Range Not Satisfiable", "Bad range\n");
                return;
            }
        } else if (sscanf(range, "%llu-", &a) == 1 && a < total) {
            start = a;
            end = total - 1;
            partial = 1;
        }
    }
    char head[1024];
    unsigned long long count = total ? end - start + 1 : 0;
    int n = snprintf(head, sizeof head,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\n"
                     "Accept-Ranges: bytes\r\nContent-Range: bytes %llu-%llu/%llu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     partial ? 206 : 200, partial ? "Partial Content" : "OK",
                     mime_for(path), count, start, total ? end : 0, total);
    if (n > 0) send_all(fd, head, (size_t)n);
    if (strcmp(method, "GET") == 0) {
        char buffer[65536];
        off_t offset = (off_t)start;
        while (count) {
            size_t want = count < sizeof buffer ? (size_t)count : sizeof buffer;
            ssize_t got = pread(file, buffer, want, offset);
            if (got <= 0) break;
            send_all(fd, buffer, (size_t)got);
            offset += got;
            count -= (unsigned long long)got;
        }
    }
    close(file);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) return 1;
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MEDIA_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&addr, sizeof addr) != 0) return 1;
    if (listen(listener, 16) != 0) return 1;
    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        serve(client);
        close(client);
    }
}
