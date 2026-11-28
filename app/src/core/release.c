#include "core/release.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* "v0.5.1" or "0.5.1" as one number; -1 if it isn't a version. */
long release_version_number(const char *text)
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

bool release_parse(const char *json, const char *asset, const char *url_prefix, long size_min, long size_max,
                   Release *r, const char **why)
{
    char tag[16], name[96], digest[96];
    memset(r, 0, sizeof *r);
    if (!json_string(json, "tag_name", tag, sizeof tag) || release_version_number(tag) < 0) {
        *why = "GitHub's answer names no version";
        return false;
    }
    snprintf(r->version, sizeof r->version, "%s", tag[0] == 'v' || tag[0] == 'V' ? tag + 1 : tag);
    const char *p = json_value(json, "assets");
    while (p && (p = json_string(p, "name", name, sizeof name)) != NULL && strcmp(name, asset) != 0)
        ;
    if (!p) {
        *why = "the release doesn't have the file";
        return false;
    }
    /* The file's own fields follow its name: its size, its digest and where it downloads from. */
    const char *size = json_value(p, "size");
    r->size = size ? strtol(size, NULL, 10) : 0;
    if (!json_string(p, "digest", digest, sizeof digest) || strncmp(digest, "sha256:", 7) != 0 ||
        strlen(digest + 7) != 64 || strspn(digest + 7, "0123456789abcdef") != 64) {
        *why = "the release gives no SHA-256 for the file";
        return false;
    }
    memcpy(r->sha256, digest + 7, 65);
    const size_t prefix = strlen(url_prefix), tail = strlen(asset) + 1;
    const size_t length = json_string(p, "browser_download_url", r->url, sizeof r->url) ? strlen(r->url) : 0;
    if (length < prefix + tail || strncmp(r->url, url_prefix, prefix) != 0 ||
        r->url[length - tail] != '/' || strcmp(r->url + length - tail + 1, asset) != 0 || r->size < size_min ||
        r->size > size_max) {
        *why = "the release's file isn't where or what it should be";
        return false;
    }
    return true;
}
