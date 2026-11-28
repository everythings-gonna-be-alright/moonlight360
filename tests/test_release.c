/* core/release.c: what the updater makes of GitHub's description of a release. The fixture is GitHub's answer for
 * v0.5.0, as it came and with the spaces taken out. Run from the repository's top folder. */
#include "core/release.h"
#include "test.h"

#include <stdlib.h>

#define ASSET "moonlight360.xex"
#define PREFIX "https://github.com/everythings-gonna-be-alright/moonlight360/releases/download/"
enum { MIN = 1024 * 1024, MAX = 64 * 1024 * 1024 };

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("  cannot open %s: run from the repository's top folder\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    rewind(f);
    char *text = malloc((size_t)n + 1);
    if (fread(text, 1, (size_t)n, f) != (size_t)n)
        exit(1);
    text[n] = 0;
    fclose(f);
    return text;
}

/* text with every `from` turned into `to` (the same length or shorter), for a release that is wrong in one way. */
static char *with(const char *text, const char *from, const char *to)
{
    char *out = malloc(strlen(text) + 1), *o = out;
    const size_t n = strlen(from);
    for (const char *p = text; *p;) {
        if (!strncmp(p, from, n)) {
            o += sprintf(o, "%s", to);
            p += n;
        } else {
            *o++ = *p++;
        }
    }
    *o = 0;
    return out;
}

int main(void)
{
    /* Versions as numbers. */
    CHECK(release_version_number("v0.5.1") > release_version_number("0.5.0"));
    CHECK(release_version_number("0.10.0") > release_version_number("0.9.9"));
    CHECK(release_version_number("1.0") > release_version_number("0.99.99"));
    CHECK_INT(release_version_number("v0.5.0"), release_version_number("0.5.0"));
    CHECK_INT(release_version_number("latest"), -1);
    CHECK_INT(release_version_number(""), -1);
    CHECK_INT(release_version_number("0.-1.0"), -1);

    Release r;
    const char *why = "";
    static const char *const fixtures[] = { "tests/data/release-v0.5.0.json", "tests/data/release-v0.5.0-compact.json" };
    for (int i = 0; i < 2; i++) {
        char *json = read_file(fixtures[i]);
        CHECK(release_parse(json, ASSET, PREFIX, MIN, MAX, &r, &why));
        CHECK_STR(r.version, "0.5.0");
        CHECK_INT(r.size, 7458816);
        CHECK_STR(r.sha256, "a8f7a4b5e9c024493bc7ab7bd83f2f474d03c996c0fd794abc6348864be03d4f");
        CHECK_STR(r.url, PREFIX "v0.5.0/" ASSET);

        /* Refused: what comes down will be run, so a release that is off in any way is no release. */
        char *bad = with(json, "sha256:a8f7", "sha1:a8f7");                 /* no SHA-256 for the file */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        bad = with(json, "a8f7a4b5e9c0", "A8F7A4B5E9C0");                   /* a digest that isn't lower-case hex */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        bad = with(json, "everythings-gonna-be-alright/moonlight360/releases/download", "someone-else/moonlight360/releases/download");
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));      /* a file from another repository */
        free(bad);
        bad = with(json, "https://github.com/", "http://github.com/");      /* not HTTPS */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        bad = with(json, "v0.5.0/moonlight360.xex\"", "v0.5.0/other.xex\"");     /* the link is to another file */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        bad = with(json, "\"moonlight360.xex\"", "\"moonlight999.xex\"");   /* the release hasn't the file */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        bad = with(json, "\"tag_name\"", "\"tag_nome\"");                   /* no version */
        CHECK(!release_parse(bad, ASSET, PREFIX, MIN, MAX, &r, &why));
        free(bad);
        CHECK(!release_parse(json, ASSET, PREFIX, 8 * 1024 * 1024, MAX, &r, &why));   /* too small */
        CHECK(!release_parse(json, ASSET, PREFIX, MIN, 4 * 1024 * 1024, &r, &why));   /* too large */
        free(json);
    }
    /* Not a release at all. */
    CHECK(!release_parse("", ASSET, PREFIX, MIN, MAX, &r, &why));
    CHECK(!release_parse("{\"message\":\"Not Found\"}", ASSET, PREFIX, MIN, MAX, &r, &why));
    CHECK(!release_parse("<html>503</html>", ASSET, PREFIX, MIN, MAX, &r, &why));
    /* The file's name in the notes' text doesn't make it one of the release's files. */
    CHECK(!release_parse("{\"tag_name\":\"v9.9.9\",\"assets\":[],\"body\":\"get \\\"name\\\": \\\"moonlight360.xex\\\"\"}",
                         ASSET, PREFIX, MIN, MAX, &r, &why));
    return test_result();
}
