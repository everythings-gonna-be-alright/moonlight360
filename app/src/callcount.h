/* Diagnostics: how often each thread calls the socket waits, to find a thread spinning instead of waiting. */
#pragma once
#include <stdbool.h>

enum { CALL_SELECT, CALL_RECV, CALL_RECVFROM, CALL_POLL, CALL_KINDS };

/* One call of kind by the calling thread; empty: it came back with nothing (a timeout, EAGAIN). */
void callcount_note(int kind, bool empty, void *site);
/* A line per thread with its calls a second since the last line (seconds: the time between). */
void callcount_log(double seconds);
