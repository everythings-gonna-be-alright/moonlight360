#include "airplay/dacp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

enum { QUEUE_MAX = 4, MDNS_PORT = 5353, WAIT_MS = 1500 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static pthread_t thread;
static bool thread_running;
static struct {
    char address[48], dacp_id[40], active_remote[24];
    unsigned generation;      /* counts phones: a port found for one isn't another's */
    bool known;
} remote;
static DacpCommand queue[QUEUE_MAX];
static int queued;

void dacp_set_remote(const char *address, const char *dacp_id, const char *active_remote)
{
    pthread_mutex_lock(&lock);
    /* "::ffff:192.168.1.20" (an IPv4 address in IPv6 form) to "192.168.1.20". */
    const char *v4 = strncmp(address, "::ffff:", 7) == 0 ? address + 7 : address;
    snprintf(remote.address, sizeof remote.address, "%s", v4);
    snprintf(remote.dacp_id, sizeof remote.dacp_id, "%s", dacp_id);
    snprintf(remote.active_remote, sizeof remote.active_remote, "%s", active_remote);
    remote.generation++;
    remote.known = true;
    pthread_mutex_unlock(&lock);
    printf("[I] dacp: the phone's remote is at %s (DACP-ID %s)\n", remote.address, dacp_id);
}

void dacp_clear(void)
{
    pthread_mutex_lock(&lock);
    remote.known = false;
    remote.generation++;
    queued = 0;
    pthread_mutex_unlock(&lock);
}

bool dacp_available(void)
{
    pthread_mutex_lock(&lock);
    const bool known = remote.known;
    pthread_mutex_unlock(&lock);
    return known;
}

/* Waits up to ms for fd to be readable (or writable). */
static bool wait_fd(int fd, bool write, int ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    return select(fd + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv) > 0;
}

/* A DNS name's labels from a dotted name, into out; the bytes written, or -1. */
static int put_name(uint8_t *out, int room, const char *name)
{
    int at = 0;
    while (*name) {
        const char *dot = strchr(name, '.');
        const int n = dot ? (int)(dot - name) : (int)strlen(name);
        if (n > 63 || at + 1 + n + 1 > room)
            return -1;
        out[at++] = (uint8_t)n;
        memcpy(out + at, name, (size_t)n);
        at += n;
        name += n + (dot ? 1 : 0);
    }
    out[at++] = 0;
    return at;
}

/* Past a (maybe compressed) name at data[at]; -1 if it runs off the end. */
static int skip_name(const uint8_t *data, int length, int at)
{
    while (at < length) {
        const uint8_t n = data[at];
        if (n == 0)
            return at + 1;
        if ((n & 0xC0) == 0xC0)
            return at + 2 <= length ? at + 2 : -1;
        at += 1 + n;
    }
    return -1;
}

/* The port of iTunes_Ctrl_<id>._dacp._tcp.local, asked of the phone itself: a legacy unicast mDNS question (from a
 * port other than 5353, so it answers to that port, RFC 6762 6.7). 0 if it doesn't say. */
static int find_port(const char *address, const char *dacp_id)
{
    char name[128];
    snprintf(name, sizeof name, "iTunes_Ctrl_%s._dacp._tcp.local", dacp_id);
    uint8_t packet[512] = { 0 };
    packet[5] = 1;   /* one question; id 0, flags 0 */
    int at = 12;
    const int n = put_name(packet + at, (int)sizeof packet - at - 4, name);
    if (n < 0)
        return 0;
    at += n;
    packet[at++] = 0;
    packet[at++] = 33;   /* SRV */
    packet[at++] = 0;
    packet[at++] = 1;    /* IN */
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in to = { 0 };
    to.sin_family = AF_INET;
    to.sin_port = htons(MDNS_PORT);
    inet_pton(AF_INET, address, &to.sin_addr);
    int port = 0;
    for (int attempt = 0; attempt < 2 && !port; attempt++) {
        if (sendto(fd, (const char *)packet, (size_t)at, 0, (struct sockaddr *)&to, sizeof to) < 0)
            break;
        uint8_t reply[1500];
        while (!port && wait_fd(fd, false, WAIT_MS / 2)) {
            const int got = (int)recv(fd, (char *)reply, sizeof reply, 0);
            if (got < 12)
                break;
            const int questions = reply[4] << 8 | reply[5];
            const int records = (reply[6] << 8 | reply[7]) + (reply[8] << 8 | reply[9]) + (reply[10] << 8 | reply[11]);
            int p = 12;
            for (int q = 0; q < questions && p > 0; q++)
                p = skip_name(reply, got, p) + 4;
            for (int r = 0; r < records && p > 0 && p + 10 <= got; r++) {
                p = skip_name(reply, got, p);
                if (p < 0 || p + 10 > got)
                    break;
                const int type = reply[p] << 8 | reply[p + 1], rdlength = reply[p + 8] << 8 | reply[p + 9];
                p += 10;
                if (type == 33 && rdlength >= 6 && p + 6 <= got) {
                    port = reply[p + 4] << 8 | reply[p + 5];
                    break;
                }
                p += rdlength;
            }
        }
    }
    close(fd);
    return port;
}

/* GET /ctrl-int/1/<command> on the phone's remote, with its Active-Remote code. Whether it said 2xx. */
static bool send_command(const char *address, int port, const char *active_remote, const char *command)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    struct sockaddr_in to = { 0 };
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, address, &to.sin_addr);
    bool ok = false;
    if (connect(fd, (struct sockaddr *)&to, sizeof to) == 0) {
        char request[256];
        const int n = snprintf(request, sizeof request,
                               "GET /ctrl-int/1/%s HTTP/1.1\r\nHost: %s:%d\r\nActive-Remote: %s\r\n\r\n", command,
                               address, port, active_remote);
        if (send(fd, request, (size_t)n, 0) == n && wait_fd(fd, false, WAIT_MS)) {
            char reply[64] = { 0 };
            if (recv(fd, reply, sizeof reply - 1, 0) > 12)
                ok = reply[9] == '2';   /* "HTTP/1.1 204 No Content" */
        }
    }
    close(fd);
    return ok;
}

static void *run(void *arg)
{
    (void)arg;
    int port = 0;
    unsigned port_generation = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!queued)
            pthread_cond_wait(&wake, &lock);
        const DacpCommand command = queue[0];
        memmove(queue, queue + 1, sizeof queue[0] * (size_t)(QUEUE_MAX - 1));
        queued--;
        char address[48], dacp_id[40], active_remote[24];
        snprintf(address, sizeof address, "%s", remote.address);
        snprintf(dacp_id, sizeof dacp_id, "%s", remote.dacp_id);
        snprintf(active_remote, sizeof active_remote, "%s", remote.active_remote);
        const unsigned generation = remote.generation;
        const bool known = remote.known;
        pthread_mutex_unlock(&lock);
        if (!known)
            continue;
        if (generation != port_generation || !port) {
            port = find_port(address, dacp_id);
            port_generation = generation;
            if (port)
                printf("[I] dacp: the phone's remote answers on port %d\n", port);
            else
                printf("[W] dacp: the phone didn't say where its remote is\n");
        }
        if (!port)
            continue;
        static const char *const names[] = { "playpause", "nextitem", "previtem" };
        if (!send_command(address, port, active_remote, names[command])) {
            printf("[W] dacp: %s wasn't taken; asking for the port again next time\n", names[command]);
            port = 0;
        }
    }
    return NULL;
}

void dacp_send(DacpCommand command)
{
    pthread_mutex_lock(&lock);
    if (!thread_running)
        thread_running = pthread_create(&thread, NULL, run, NULL) == 0;
    if (remote.known && queued < QUEUE_MAX)
        queue[queued++] = command;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}
