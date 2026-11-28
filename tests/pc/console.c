#include "console.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "xsdk/audio.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/net.h"
#include "xsdk/texture.h"
#include "xsdk/thread.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static ConsoleSeen seen;
static bool pad_connected;
static INPUT_GAMEPAD pad;
static int refusals;

void console_seen(ConsoleSeen *out)
{
    pthread_mutex_lock(&lock);
    *out = seen;
    pthread_mutex_unlock(&lock);
}

void console_pad(uint16_t buttons, int16_t lx, int16_t ly)
{
    pthread_mutex_lock(&lock);
    pad_connected = true;
    pad.buttons = buttons;
    pad.thumb_lx = lx;
    pad.thumb_ly = ly;
    pthread_mutex_unlock(&lock);
}

void console_refuse_rumble(int n)
{
    pthread_mutex_lock(&lock);
    refusals = n;
    pthread_mutex_unlock(&lock);
}

/* ---- threads: no hardware threads to place them on, and the priorities are the PC's business ---- */

typedef struct {
    XsdkThreadEntry entry;
    void *context;
} Start;

static void *start_thread(void *arg)
{
    Start start = *(Start *)arg;
    free(arg);
    start.entry(start.context);
    return NULL;
}

NTSTATUS xsdk_thread_create_on(HANDLE *thread, uint32_t stack_bytes, XsdkThreadEntry entry, void *context,
                               uint32_t hardware_thread)
{
    (void)stack_bytes, (void)hardware_thread;
    Start *start = malloc(sizeof *start);
    start->entry = entry;
    start->context = context;
    pthread_t t;
    if (pthread_create(&t, NULL, start_thread, start) != 0)
        return (NTSTATUS)0xC0000001;
    pthread_detach(t);
    if (thread)
        *thread = 1;
    return 0;
}

NTSTATUS xsdk_thread_move(uint32_t hardware_thread) { (void)hardware_thread; return 0; }
NTSTATUS xsdk_thread_place(HANDLE thread, uint32_t hardware_thread) { (void)thread, (void)hardware_thread; return 0; }
NTSTATUS xsdk_thread_set_priority(HANDLE thread, int32_t priority, int32_t *previous)
{
    (void)thread, (void)priority;
    if (previous)
        *previous = 0;
    return 0;
}
HANDLE xsdk_pthread_handle(pthread_t thread) { (void)thread; return 1; }
NTSTATUS xsdk_thread_sleep(uint32_t milliseconds)
{
    usleep(milliseconds * 1000);
    return 0;
}

/* ---- memory: the GPU's linear rows start every 256 bytes, so frames are laid out as on the console ---- */

void *MmAllocatePhysicalMemoryEx(uint32_t flags, uint32_t size_bytes, uint32_t protect, uint32_t min_address,
                                 uint32_t max_address, uint32_t alignment)
{
    (void)flags, (void)protect, (void)min_address, (void)max_address;
    void *memory = NULL;
    return posix_memalign(&memory, alignment < 4096 ? 4096 : alignment, size_bytes) == 0 ? memory : NULL;
}

void MmFreePhysicalMemory(uint32_t type, void *base)
{
    (void)type;
    free(base);
}

NTSTATUS MmQueryStatistics(MM_QUERY_STATISTICS_RESULT *statistics)
{
    memset(statistics, 0, sizeof *statistics);
    return 0;
}

NTSTATUS xsdk_texture_init(XsdkTexture *texture, uint32_t format, uint32_t width, uint32_t height, uint32_t levels,
                           bool tiled)
{
    memset(texture, 0, sizeof *texture);
    texture->format = format;
    texture->width = width;
    texture->height = height;
    texture->levels = levels;
    texture->tiled = tiled;
    texture->pitch = (width + 255) & ~255u;   /* R8: a byte a texel */
    texture->size_bytes = texture->pitch * height;
    return 0;
}

/* ---- the network: a cable ---- */

const XsdkNetworkLimits xsdk_network_limits;

int xsdk_net_link(uint32_t *link)
{
    *link = XSDK_NET_LINK_ACTIVE | XSDK_NET_LINK_100MBPS | XSDK_NET_LINK_FULL_DUPLEX;
    return 0;
}

/* The console's network stack, which netfix.c restarts when it wedges: a PC's needs nothing of the kind. */
int32_t NetDll_WSACleanup(uint32_t caller) { (void)caller; return 0; }
int32_t NetDll_WSAStartup(uint32_t caller, uint16_t version, void *data) { (void)caller, (void)version, (void)data; return 0; }
int32_t NetDll_XNetStartup(uint32_t caller, const uint8_t *params) { (void)caller, (void)params; return 0; }
int32_t NetDll_XNetCleanup(uint32_t caller, void *params) { (void)caller, (void)params; return 0; }

void xsdk_log_write_bytes(const char *bytes, size_t length_bytes)
{
    fwrite(bytes, 1, length_bytes, stdout);
    fflush(stdout);
}

/* ---- the controller ---- */

uint32_t XamInputGetState(uint32_t user_index, uint32_t flags, INPUT_STATE *state)
{
    (void)flags;
    pthread_mutex_lock(&lock);
    seen.pad_reads++;
    const bool connected = user_index == 0 && pad_connected;
    if (connected) {
        state->packet_number = seen.pad_reads;
        state->gamepad = pad;
    }
    pthread_mutex_unlock(&lock);
    return connected ? 0 : 0x48F;   /* ERROR_DEVICE_NOT_CONNECTED */
}

uint32_t XamInputSetState(uint32_t user_index, uint32_t flags, const INPUT_VIBRATION *vibration)
{
    (void)flags;
    pthread_mutex_lock(&lock);
    uint32_t result = 0;
    if (user_index != 0 || !pad_connected) {
        result = 0x48F;
    } else if (refusals > 0) {
        refusals--;
        result = 170;   /* ERROR_BUSY */
    } else {
        seen.rumble_commands++;
        seen.rumble_low = vibration->left_motor_speed;
        seen.rumble_high = vibration->right_motor_speed;
    }
    pthread_mutex_unlock(&lock);
    return result;
}

/* ---- sound: a device that takes a frame every 5.33 ms, as the console's does ---- */

enum { SLOTS = XSDK_AUDIO_FRAMES_AHEAD_MAX };
static float frames[SLOTS][XSDK_AUDIO_FRAME_FLOATS];
static int queued, head;           /* frames waiting to be played, and the next to play */
static bool audio_open, handed_out;
static pthread_t player;
static pthread_cond_t room = PTHREAD_COND_INITIALIZER;
static uint32_t ahead;

static void *play(void *arg)
{
    (void)arg;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        next.tv_nsec += 1000000000L * XSDK_AUDIO_FRAME_SAMPLES / XSDK_AUDIO_RATE_HZ;
        if (next.tv_nsec >= 1000000000L) {
            next.tv_sec++;
            next.tv_nsec -= 1000000000L;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        pthread_mutex_lock(&lock);
        if (!audio_open) {
            pthread_mutex_unlock(&lock);
            return NULL;
        }
        if (queued) {
            const float *f = frames[head];
            bool loud = false;
            for (int i = 0; i < XSDK_AUDIO_FRAME_FLOATS && !loud; i++)
                loud = f[i] > 0.001f || f[i] < -0.001f;
            seen.audio_frames++;
            seen.audio_loud_frames += loud;
            head = (head + 1) % SLOTS;
            queued--;
        } else if (seen.audio_frames) {
            seen.audio_silent++;
        }
        pthread_cond_broadcast(&room);
        pthread_mutex_unlock(&lock);
    }
}

NTSTATUS xsdk_audio_open(uint32_t frames_ahead)
{
    pthread_mutex_lock(&lock);
    ahead = frames_ahead && frames_ahead <= SLOTS ? frames_ahead : XSDK_AUDIO_FRAMES_AHEAD_DEFAULT;
    queued = head = 0;
    audio_open = true;
    handed_out = false;
    pthread_mutex_unlock(&lock);
    pthread_create(&player, NULL, play, NULL);
    return 0;
}

NTSTATUS xsdk_audio_next_frame(uint32_t timeout_ms, float **frame)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += timeout_ms / 1000;
    until.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&lock);
    while (audio_open && queued >= (int)ahead)
        if (pthread_cond_timedwait(&room, &lock, &until) != 0)
            break;
    const bool ok = audio_open && queued < (int)ahead;
    if (ok) {
        *frame = frames[(head + queued) % SLOTS];
        handed_out = true;
    }
    pthread_mutex_unlock(&lock);
    return ok ? 0 : (NTSTATUS)0x00000102;   /* STATUS_TIMEOUT */
}

void xsdk_audio_queue_frame(void)
{
    pthread_mutex_lock(&lock);
    if (handed_out) {
        queued++;
        handed_out = false;
    }
    pthread_mutex_unlock(&lock);
}

NTSTATUS xsdk_audio_close(void)
{
    pthread_mutex_lock(&lock);
    const bool was = audio_open;
    audio_open = false;
    pthread_cond_broadcast(&room);
    pthread_mutex_unlock(&lock);
    if (was)
        pthread_join(player, NULL);
    return 0;
}
