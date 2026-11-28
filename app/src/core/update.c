#include "core/update.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <curl/curl.h>
#include <mbedtls/sha256.h>

#include "core/update_roots.h"
#include "core/version.h"
#include "platform/devreturn.h"
#include "xsdk/kernel.h"

/* Where releases are, and the file in them that is the app. The download must come from this repository's releases
 * over HTTPS, with GitHub's certificate checked against update_roots, and match the size and SHA-256 GitHub gives
 * for the file: anything else is refused, as what comes down will be run. */
#define RELEASE_URL "https://api.github.com/repos/everythings-gonna-be-alright/moonlight360/releases/latest"
#define DOWNLOAD_PREFIX "https://github.com/everythings-gonna-be-alright/moonlight360/releases/download/"
#define ASSET_NAME "moonlight360.xex"
#define UPDATE_XEX "moonlight360_update.xex"    /* the downloaded version; it installs itself when started */
#define UPDATE_PART "moonlight360_update.part"  /* while it comes down */
#define UPDATE_TARGET "moonlight360_update.txt" /* the name of the .xex it replaces (a user may have renamed it) */
enum { JSON_MAX = 256 * 1024, XEX_MIN = 1024 * 1024, XEX_MAX = 64 * 1024 * 1024 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static UpdateView view;
static bool busy;
static volatile bool cancelled;
static char test_version[16];
static bool test_wrong_roots;

void update_set_test_wrong_roots(bool on)
{
    test_wrong_roots = on;
}

void update_set_test_version(const char *version)
{
    snprintf(test_version, sizeof test_version, "%s", version ? version : "");
}

void update_get_view(UpdateView *out)
{
    pthread_mutex_lock(&lock);
    *out = view;
    pthread_mutex_unlock(&lock);
}

static void set_state(UpdateState state, const char *version, const char *text)
{
    pthread_mutex_lock(&lock);
    view.state = state;
    view.percent = 0;
    if (version)
        snprintf(view.version, sizeof view.version, "%s", version);
    snprintf(view.text, sizeof view.text, "%s", text);
    pthread_mutex_unlock(&lock);
    printf("[I] update: %s\n", text);
}

/* "v0.5.1" or "0.5.1" as one number; -1 if it isn't a version. */
static long version_number(const char *text)
{
    int a = 0, b = 0, c = 0;
    if (*text == 'v' || *text == 'V')
        text++;
    if (sscanf(text, "%d.%d.%d", &a, &b, &c) < 2 || a < 0 || b < 0 || c < 0 || a > 999 || b > 999 || c > 999)
        return -1;
    return (long)a * 1000000 + b * 1000 + c;
}

/* ---- the release's description: a little of GitHub's JSON ---- */

/* The value after the first "key": at or after from, with out pointing past it; NULL if there is none. */
static const char *json_value(const char *from, const char *key)
{
    char pattern[48];
    snprintf(pattern, sizeof pattern, "\"%s\"", key);
    for (const char *p = from; (p = strstr(p, pattern)) != NULL; p++) {
        const char *v = p + strlen(pattern);
        while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n')
            v++;
        if (*v != ':')
            continue;   /* the same text as a value */
        v++;
        while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n')
            v++;
        return v;
    }
    return NULL;
}

static const char *json_string(const char *from, const char *key, char *out, size_t size)
{
    const char *v = json_value(from, key);
    if (!v || *v != '"')
        return NULL;
    size_t n = 0;
    for (v++; *v && *v != '"'; v++) {
        if (*v == '\\' && v[1])
            v++;
        if (n + 1 < size)
            out[n++] = *v;
    }
    out[n] = 0;
    return *v ? v + 1 : NULL;
}

typedef struct {
    char version[16], url[512], sha256[65];
    long size;
} Release;

/* The latest release's version and its .xex, from the release's JSON. false with why if anything is missing or
 * isn't what a release of this app has. */
static bool parse_release(const char *json, Release *r, const char **why)
{
    char tag[16], name[96], digest[96];
    memset(r, 0, sizeof *r);
    if (!json_string(json, "tag_name", tag, sizeof tag) || version_number(tag) < 0) {
        *why = "GitHub's answer names no version";
        return false;
    }
    snprintf(r->version, sizeof r->version, "%s", tag[0] == 'v' || tag[0] == 'V' ? tag + 1 : tag);
    const char *p = json_value(json, "assets");
    while (p && (p = json_string(p, "name", name, sizeof name)) != NULL && strcmp(name, ASSET_NAME) != 0)
        ;
    if (!p) {
        *why = "the release has no " ASSET_NAME;
        return false;
    }
    /* The file's own fields follow its name: its size, its digest and where it downloads from. */
    const char *size = json_value(p, "size");
    r->size = size ? strtol(size, NULL, 10) : 0;
    if (!json_string(p, "digest", digest, sizeof digest) || strncmp(digest, "sha256:", 7) != 0 ||
        strlen(digest + 7) != 64 || strspn(digest + 7, "0123456789abcdef") != 64) {
        *why = "the release gives no SHA-256 for its " ASSET_NAME;
        return false;
    }
    memcpy(r->sha256, digest + 7, 65);
    const size_t prefix = strlen(DOWNLOAD_PREFIX), tail = strlen("/" ASSET_NAME);
    const size_t length = json_string(p, "browser_download_url", r->url, sizeof r->url) ? strlen(r->url) : 0;
    if (length < prefix + tail || strncmp(r->url, DOWNLOAD_PREFIX, prefix) != 0 ||
        strcmp(r->url + length - tail, "/" ASSET_NAME) != 0 || r->size < XEX_MIN || r->size > XEX_MAX) {
        *why = "the release's " ASSET_NAME " isn't where or what it should be";
        return false;
    }
    return true;
}

/* ---- HTTPS ---- */

typedef struct {
    char *json;          /* the release's description, or */
    size_t json_size;
    FILE *file;          /* the file coming down, hashed as it comes */
    mbedtls_sha256_context sha;
    long received, expected;
    bool failed;
} Transfer;

static size_t on_data(char *data, size_t size, size_t count, void *user)
{
    Transfer *t = user;
    const size_t n = size * count;
    if (t->file) {
        if (t->received + (long)n > t->expected || fwrite(data, 1, n, t->file) != n) {
            t->failed = true;
            return 0;
        }
        mbedtls_sha256_update(&t->sha, (const unsigned char *)data, n);
        t->received += (long)n;
        pthread_mutex_lock(&lock);
        view.percent = (int)((int64_t)t->received * 100 / t->expected);
        pthread_mutex_unlock(&lock);
    } else {
        if (t->json_size + n >= JSON_MAX) {
            t->failed = true;
            return 0;
        }
        memcpy(t->json + t->json_size, data, n);
        t->json_size += n;
        t->json[t->json_size] = 0;
    }
    return n;
}

static int on_progress(void *user, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
    (void)user, (void)dltotal, (void)dlnow, (void)ultotal, (void)ulnow;
    return cancelled ? 1 : 0;
}

/* One GET into t. error is curl's own words if it fails. */
static bool fetch(const char *url, Transfer *t, char *error)
{
    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(error, CURL_ERROR_SIZE, "no HTTP client");
        return false;
    }
    struct curl_blob roots = { (void *)update_roots, sizeof update_roots - 1, CURL_BLOB_NOCOPY };
    if (test_wrong_roots) {   /* only the last of them, which none of GitHub's hosts chain to */
        const char *last = update_roots;
        for (const char *next; (next = strstr(last + 1, "-----BEGIN CERTIFICATE-----")) != NULL;)
            last = next;
        roots.data = (void *)last;
        roots.len = strlen(last);
    }
    struct curl_slist *headers = curl_slist_append(NULL, "Accept: application/vnd.github+json");
    error[0] = 0;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Moonlight360/" APP_VERSION);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);   /* a release file is served from another GitHub host */
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &roots);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);   /* under 1 KB a second for half a minute: given up */
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, t);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
    const CURLcode code = curl_easy_perform(curl);
    if (code != CURLE_OK && !error[0])
        snprintf(error, CURL_ERROR_SIZE, "%s", curl_easy_strerror(code));
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return code == CURLE_OK && !t->failed;
}

/* Why a transfer failed, for the settings row: curl's words are for the log. */
static void fail(const char *what, const char *error)
{
    char text[sizeof view.text];
    printf("[E] update: %s: %s\n", what, error);
    if (cancelled)
        snprintf(text, sizeof text, "Stopped: a stream started.");
    else if (strstr(error, "ertificate") || strstr(error, "SSL") || strstr(error, "TLS"))
        snprintf(text, sizeof text, "%s: GitHub's certificate didn't check out. Is the console's date right?", what);
    else
        snprintf(text, sizeof text, "%s. Is the console online?", what);
    set_state(UPDATE_FAILED, NULL, text);
}

static void *worker(void *arg)
{
    (void)arg;
    char error[CURL_ERROR_SIZE], text[sizeof view.text];
    Transfer t = { .json = malloc(JSON_MAX) };
    Release release;
    const char *why = "";
    set_state(UPDATE_CHECKING, "", "Looking for a newer version\xE2\x80\xA6");
    if (!t.json || !fetch(RELEASE_URL, &t, error)) {
        fail("Couldn't reach GitHub", t.json ? error : "no memory");
    } else if (!parse_release(t.json, &release, &why)) {
        printf("[E] update: %s\n", why);
        set_state(UPDATE_FAILED, NULL, "GitHub's answer wasn't a release of this app.");
    } else if (version_number(release.version) <= version_number(test_version[0] ? test_version : APP_VERSION)) {
        snprintf(text, sizeof text, "Up to date: %s is the newest version.", APP_VERSION);
        set_state(UPDATE_CURRENT, release.version, text);
    } else {
        snprintf(text, sizeof text, "Downloading version %s\xE2\x80\xA6", release.version);
        set_state(UPDATE_DOWNLOADING, release.version, text);
        Transfer file = { .file = fopen(UPDATE_PART, "wb"), .expected = release.size };
        unsigned char hash[32];
        char hex[65];
        bool ok = file.file != NULL;
        if (ok) {
            mbedtls_sha256_init(&file.sha);
            mbedtls_sha256_starts(&file.sha, 0);
            ok = fetch(release.url, &file, error);
            mbedtls_sha256_finish(&file.sha, hash);
            mbedtls_sha256_free(&file.sha);
            ok = fclose(file.file) == 0 && ok;
            for (int i = 0; i < 32; i++)
                snprintf(hex + i * 2, 3, "%02x", hash[i]);
        } else {
            snprintf(error, sizeof error, "can't write %s beside the app", UPDATE_PART);
        }
        if (!ok) {
            remove(UPDATE_PART);
            fail("The download didn't finish", error);
        } else if (file.received != release.size || strcmp(hex, release.sha256) != 0) {
            remove(UPDATE_PART);
            printf("[E] update: %ld bytes with SHA-256 %s; the release says %ld and %s\n", file.received, hex,
                   release.size, release.sha256);
            set_state(UPDATE_FAILED, NULL, "The download didn't match the release: thrown away.");
        } else {
            remove(UPDATE_XEX);
            if (rename(UPDATE_PART, UPDATE_XEX) != 0) {
                remove(UPDATE_PART);
                set_state(UPDATE_FAILED, NULL, "Couldn't save the download beside the app.");
            } else {
                printf("[I] update: %s, %ld bytes, SHA-256 %s as the release gives\n", UPDATE_XEX, file.received, hex);
                if (test_version[0]) {   /* a test's download: checked, and that is all */
                    remove(UPDATE_XEX);
                    snprintf(text, sizeof text, "Test: version %s came down and checked out; not installed.",
                             release.version);
                    set_state(UPDATE_CURRENT, release.version, text);
                } else {
                    snprintf(text, sizeof text, "Version %s is ready: restart to install it.", release.version);
                    set_state(UPDATE_READY, release.version, text);
                }
            }
        }
    }
    free(t.json);
    pthread_mutex_lock(&lock);
    busy = false;
    pthread_mutex_unlock(&lock);
    return NULL;
}

void update_start(void)
{
    static bool curl_ready;
    pthread_mutex_lock(&lock);
    const bool start = !busy && view.state != UPDATE_READY;
    if (start)
        busy = true;
    pthread_mutex_unlock(&lock);
    if (!start)
        return;
    if (!curl_ready) {   /* on this thread, before any other of curl's is made */
        curl_global_init(CURL_GLOBAL_DEFAULT);
        curl_ready = true;
    }
    cancelled = false;
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);   /* TLS's certificate checks go deep */
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, worker, NULL) != 0) {
        pthread_mutex_lock(&lock);
        busy = false;
        pthread_mutex_unlock(&lock);
        set_state(UPDATE_FAILED, NULL, "Couldn't start the update's thread.");
    }
    pthread_attr_destroy(&attr);
}

void update_cancel(void)
{
    pthread_mutex_lock(&lock);
    if (busy)
        cancelled = true;
    pthread_mutex_unlock(&lock);
}

/* ---- installing ---- */

/* This .xex's file name, without its folder. */
static const char *own_name(void)
{
    const char *self = ExLoadedImageName ? ExLoadedImageName : "";
    const char *slash = strrchr(self, '\\');
    return slash ? slash + 1 : self;
}

void update_install(void)
{
    UpdateView now;
    update_get_view(&now);
    if (now.state != UPDATE_READY)
        return;
    FILE *f = fopen(UPDATE_TARGET, "w");
    if (f) {
        fprintf(f, "%s\n", own_name());
        fclose(f);
    }
    printf("[I] update: starting %s to install version %s over %s\n", UPDATE_XEX, now.version, own_name());
    devchain("game:\\" UPDATE_XEX);
}

void update_install_self(void)
{
    if (strcasecmp(own_name(), UPDATE_XEX) != 0) {
        /* Any other start: a finished update's files go (the new .xex is this one now), and a half-made one's. */
        FILE *left = fopen(UPDATE_TARGET, "r");
        if (left) {
            fclose(left);
            remove(UPDATE_TARGET);
            remove(UPDATE_XEX);
        }
        left = fopen(UPDATE_PART, "rb");
        if (left) {
            fclose(left);
            remove(UPDATE_PART);
        }
        return;
    }
    /* The .xex to replace, as the version that downloaded this one was named; the release's name if it didn't say. */
    char target[64] = ASSET_NAME, part[72];
    FILE *named = fopen(UPDATE_TARGET, "r");
    if (named) {
        char line[64] = "";
        if (fgets(line, sizeof line, named)) {
            line[strcspn(line, "\r\n")] = 0;
            const size_t n = strlen(line);
            if (n > 4 && !strcasecmp(line + n - 4, ".xex") && !strpbrk(line, "\\/:") && strcasecmp(line, UPDATE_XEX))
                snprintf(target, sizeof target, "%s", line);
        }
        fclose(named);
    }
    snprintf(part, sizeof part, "%s.part", target);
    FILE *in = fopen(UPDATE_XEX, "rb");
    FILE *out = in ? fopen(part, "wb") : NULL;
    bool ok = in && out;
    static char buffer[64 * 1024];
    size_t n;
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0)
        ok = fwrite(buffer, 1, n, out) == n;
    if (in)
        fclose(in);
    if (out)
        ok = fclose(out) == 0 && ok;
    if (!ok) {
        /* This start still runs the new version; the old .xex is as it was and will look for the update again. */
        remove(part);
        printf("[E] update: could not write %s: running from %s this once\n", part, UPDATE_XEX);
        return;
    }
    remove(target);
    if (rename(part, target) != 0) {
        printf("[E] update: %s is written but could not be named %s: rename it by hand\n", part, target);
        return;
    }
    printf("[I] update: version %s installed as %s; starting it\n", APP_VERSION, target);
    fflush(stdout);
    char path[96];
    snprintf(path, sizeof path, "game:\\%s", target);
    devchain(path);
}
