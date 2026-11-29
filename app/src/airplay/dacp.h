/* The sender's remote control (DACP): play/pause, next and previous track sent back to the phone playing music here.
 * The phone says where its remote is by name only (iTunes_Ctrl_<DACP-ID>, over mDNS); the console can't hear
 * multicast, so its port is asked of the phone directly (a unicast mDNS question to its port 5353). Commands go on a
 * thread of their own: none of this waits on the drawing thread. */
#pragma once
#include <stdbool.h>

typedef enum { DACP_PLAY_PAUSE, DACP_NEXT, DACP_PREVIOUS } DacpCommand;

/* The phone connected to the receiver: where it is, its DACP-ID and the Active-Remote code its commands carry. */
void dacp_set_remote(const char *address, const char *dacp_id, const char *active_remote);
/* It went away. */
void dacp_clear(void);
/* Whether a phone's remote is known (a command has somewhere to go). */
bool dacp_available(void);
/* Sends the command (queued; the last few kept). */
void dacp_send(DacpCommand command);
