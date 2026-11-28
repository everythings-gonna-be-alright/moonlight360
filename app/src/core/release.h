/* A GitHub release's description read for the updater (update.c): its version and the one file wanted from it.
 * No network and nothing of the console here, so tests/ runs it on a PC. */
#pragma once
#include <stdbool.h>

typedef struct {
    char version[16];   /* "0.5.1", the tag without its v */
    char url[512];      /* where the file downloads from */
    char sha256[65];    /* as GitHub gives it for the file, in hex */
    long size;
} Release;

/* "v0.5.1" or "0.5.1" as one number, so versions compare; -1 if it isn't a version. */
long release_version_number(const char *text);
/* The version and the file named asset from a release's JSON (GitHub's "get a release"). false, with why, unless
 * the file is there with a SHA-256, downloads from under url_prefix under its own name, and is size_min to size_max
 * bytes: what comes down will be run, so anything else is refused. */
bool release_parse(const char *json, const char *asset, const char *url_prefix, long size_min, long size_max,
                   Release *r, const char **why);
