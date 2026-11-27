#include "core/callcount.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>

/* Waiting calls per thread (select, recv, recvfrom, poll), counted between callcount_log's lines: a thread that
 * makes thousands a second, most coming back with nothing, is spinning rather than waiting, and its hardware
 * thread looks busy to perf.c's probes. Each thread is named by the code address it first called from (its
 * function: powerpc-xsdk-elf-addr2line -f -e build/app/moonlight360 <address>). */
enum { THREADS = 24 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    pthread_t thread;
    void *site;
    unsigned calls[CALL_KINDS], empty[CALL_KINDS];
} threads[THREADS];
static int thread_count;

void callcount_note(int kind, bool empty, void *site)
{
    const pthread_t self = pthread_self();
    pthread_mutex_lock(&lock);
    int i = 0;
    while (i < thread_count && !pthread_equal(threads[i].thread, self))
        i++;
    if (i == thread_count) {
        if (thread_count == THREADS) {
            pthread_mutex_unlock(&lock);
            return;
        }
        thread_count++;
        memset(&threads[i], 0, sizeof threads[i]);
        threads[i].thread = self;
        threads[i].site = site;
    }
    threads[i].calls[kind]++;
    threads[i].empty[kind] += empty;
    pthread_mutex_unlock(&lock);
}

void callcount_log(double seconds)
{
    static const char *const names[CALL_KINDS] = { "select", "recv", "recvfrom", "poll" };
    pthread_mutex_lock(&lock);
    for (int i = 0; i < thread_count; i++) {
        char line[200];
        int len = snprintf(line, sizeof line, "[I] calls: thread %u (from %p):", (unsigned)threads[i].thread,
                           threads[i].site);
        bool any = false;
        for (int k = 0; k < CALL_KINDS && len < (int)sizeof line - 40; k++)
            if (threads[i].calls[k]) {
                any = true;
                len += snprintf(line + len, sizeof line - (size_t)len, " %s %.0f/s (%.0f%% with nothing)", names[k],
                                threads[i].calls[k] / seconds, 100.0 * threads[i].empty[k] / threads[i].calls[k]);
            }
        if (any)
            printf("%s\n", line);
        memset(threads[i].calls, 0, sizeof threads[i].calls);
        memset(threads[i].empty, 0, sizeof threads[i].empty);
    }
    pthread_mutex_unlock(&lock);
}

int __real_select(int count, fd_set *read, fd_set *write, fd_set *except, struct timeval *timeout);

int __wrap_select(int count, fd_set *read, fd_set *write, fd_set *except, struct timeval *timeout)
{
    const int ready = __real_select(count, read, write, except, timeout);
    callcount_note(CALL_SELECT, ready == 0, __builtin_return_address(0));
    return ready;
}

ssize_t __real_recv(int fd, void *buffer, size_t length, int flags);

ssize_t __wrap_recv(int fd, void *buffer, size_t length, int flags)
{
    const ssize_t n = __real_recv(fd, buffer, length, flags);
    const int saved = errno;
    callcount_note(CALL_RECV, n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK), __builtin_return_address(0));
    errno = saved;
    return n;
}
