/* core/update.c over the network, against tests/update_server.py on this machine in GitHub's place: what comes
 * down, what is refused, and the install's two steps. Run by tests/run.sh, which starts the server:
 *   test_update <server folder>
 * Works in <server folder>/work, as the app works in its own folder on the console. */
#include "core/update.h"
#include "test.h"

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void update_test_endpoint(const char *release, const char *prefix, const char *roots);

/* The console's side, as update.c uses it. */
const char *test_image_name = "game:\\moonlight360.xex";
static char chained[256];
static int chains;
const char *devreturn_args(void) { return ""; }
void devreturn(void) {}
void devchain(const char *path)
{
    snprintf(chained, sizeof chained, "%s", path);
    chains++;
}

/* folder: realpath's, PATH_MAX long (glibc's fortified realpath stops the program on a shorter buffer, 2026-11-29). */
static char folder[PATH_MAX], ca[16384], other_ca[16384];
static int port;

static void read_text(const char *name, char *out, size_t size)
{
    char path[600];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("  cannot read %s\n", path);
        exit(2);
    }
    const size_t n = fread(out, 1, size - 1, f);
    out[n] = 0;
    fclose(f);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

/* Looks for the update in scenario's GitHub, with the given authorities trusted, and waits for the outcome. */
static UpdateState look(const char *scenario, const char *roots, UpdateView *view)
{
    static char release[256], prefix[256];
    snprintf(release, sizeof release, "https://localhost:%d/%s/release.json", port, scenario);
    snprintf(prefix, sizeof prefix, "https://localhost:%d/%s/download/", port, scenario);
    update_test_endpoint(release, prefix, roots);
    update_start();
    for (int i = 0; i < 3000; i++) {   /* 30 s at most */
        update_get_view(view);
        if (i > 0 && (view->state == UPDATE_CURRENT || view->state == UPDATE_READY || view->state == UPDATE_FAILED))
            break;
        usleep(10000);
    }
    usleep(20000);   /* the worker marks itself done just after it says how it went */
    return view->state;
}

static void clean(void)
{
    remove("moonlight360_update.xex");
    remove("moonlight360_update.part");
    remove("moonlight360_update.txt");
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    if (!realpath(argv[1], folder))   /* the test moves into the folder: names from before must still lead there */
        return 2;
    char text[32];
    read_text("port", text, sizeof text);
    port = atoi(text);
    read_text("ca.pem", ca, sizeof ca);
    read_text("other_ca.pem", other_ca, sizeof other_ca);
    char sha[80];
    read_text("file.sha256", sha, sizeof sha);
    char work[600];
    snprintf(work, sizeof work, "%s/work", folder);
    mkdir(work, 0755);
    if (chdir(work) != 0)
        return 2;
    UpdateView v;

    /* The same version as this one: nothing comes down. */
    clean();
    CHECK_INT(look("same_version", ca, &v), UPDATE_CURRENT);
    CHECK(!exists("moonlight360_update.xex"));

    /* A newer one: it comes down through GitHub's redirect, checks out, and waits beside the app. */
    clean();
    CHECK_INT(look("good", ca, &v), UPDATE_READY);
    CHECK_STR(v.version, "9.9.9");
    CHECK_INT(file_size("moonlight360_update.xex"), 1536 * 1024);
    CHECK(!exists("moonlight360_update.part"));

    /* Restart now: the app's name is left for the new version, which is started. */
    chains = 0;
    update_install();
    CHECK_INT(chains, 1);
    CHECK_STR(chained, "game:\\moonlight360_update.xex");
    read_text("work/moonlight360_update.txt", text, sizeof text);
    CHECK_STR(text, "moonlight360.xex\n");

    /* The new version's first start: it copies itself over the old .xex and starts that. */
    FILE *old = fopen("moonlight360.xex", "wb");
    fputs("the old version", old);
    fclose(old);
    test_image_name = "game:\\moonlight360_update.xex";
    chains = 0;
    update_install_self();
    CHECK_INT(chains, 1);
    CHECK_STR(chained, "game:\\moonlight360.xex");
    CHECK_INT(file_size("moonlight360.xex"), 1536 * 1024);
    CHECK(!exists("moonlight360.xex.part"));
    /* Started as moonlight360.xex: what the update left behind goes. */
    test_image_name = "game:\\moonlight360.xex";
    chains = 0;
    update_install_self();
    CHECK_INT(chains, 0);
    CHECK(!exists("moonlight360_update.xex"));
    CHECK(!exists("moonlight360_update.txt"));
    remove("moonlight360.xex");

    /* A renamed app is replaced under its own name. */
    clean();
    CHECK_INT(look("good", ca, &v), UPDATE_READY);
    test_image_name = "game:\\Moonlight Beta.xex";
    update_install();
    test_image_name = "game:\\moonlight360_update.xex";
    chains = 0;
    update_install_self();
    CHECK_STR(chained, "game:\\Moonlight Beta.xex");
    CHECK_INT(file_size("Moonlight Beta.xex"), 1536 * 1024);
    remove("Moonlight Beta.xex");
    test_image_name = "game:\\moonlight360.xex";
    update_install_self();

    /* Refused, and nothing left behind to run. */
    static const struct {
        const char *scenario, *what;
        bool other_ca;
    } refused[] = {
        { "bad_sha", "the file's SHA-256 isn't the release's", false },
        { "short", "the file ends early", false },
        { "http_redirect", "the download is sent to plain HTTP", false },
        { "foreign", "the release links to another repository", false },
        { "good", "the server's certificate isn't from a trusted authority", true },
        { "nowhere", "the server answers Not Found", false },
    };
    for (unsigned i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        clean();
        const UpdateState state = look(refused[i].scenario, refused[i].other_ca ? other_ca : ca, &v);
        if (state != UPDATE_FAILED)
            printf("  not refused: %s\n", refused[i].what);
        CHECK_INT(state, UPDATE_FAILED);
        CHECK(!exists("moonlight360_update.xex"));
        CHECK(!exists("moonlight360_update.part"));
    }
    clean();
    look("good", other_ca, &v);
    CHECK(strstr(v.text, "certificate") != NULL);   /* says why, in words the user can act on */

    /* A stream starts during a download: it stops, and leaves nothing half-made. */
    clean();
    static char release[256], prefix[256];
    snprintf(release, sizeof release, "https://localhost:%d/slow/release.json", port);
    snprintf(prefix, sizeof prefix, "https://localhost:%d/slow/download/", port);
    update_test_endpoint(release, prefix, ca);
    update_start();
    for (int i = 0; i < 500; i++) {
        update_get_view(&v);
        if (v.state == UPDATE_DOWNLOADING && v.percent > 0)
            break;
        usleep(10000);
    }
    CHECK_INT(v.state, UPDATE_DOWNLOADING);
    update_cancel();
    for (int i = 0; i < 500 && v.state == UPDATE_DOWNLOADING; i++) {
        usleep(10000);
        update_get_view(&v);
    }
    CHECK_INT(v.state, UPDATE_FAILED);
    CHECK(!exists("moonlight360_update.part"));
    CHECK(!exists("moonlight360_update.xex"));
    return test_result();
}
