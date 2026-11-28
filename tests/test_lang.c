/* core/lang.c: the lookup, and messages made from a format translated with what they were made with kept. Uses
 * the real table (app/lang/strings.json, through dev/lang/gen.py). */
#include "core/lang.h"
#include "test.h"

int main(void)
{
    char out[256];
    lang_set(LANG_EN);
    CHECK_STR(T("Settings"), "Settings");
    CHECK_STR(lang_text("Could not reach 10.0.0.2", out, sizeof out), "Could not reach 10.0.0.2");

    lang_set(LANG_UK);
    CHECK(lang_current() == LANG_UK);
    CHECK(strcmp(T("Settings"), "Settings") != 0);              /* translated */
    CHECK_STR(T("no such text in the table"), "no such text in the table");   /* English when there's none */
    CHECK_STR(T(""), "");
    CHECK(T(NULL) == NULL);
    /* A message made from a format: the translation's words, with what it was made with in its place. */
    char want[256];
    snprintf(want, sizeof want, T("Version %s is ready"), "9.9.9");
    CHECK_STR(lang_text("Version 9.9.9 is ready", out, sizeof out), want);
    /* Two lines, each on its own. */
    char first[128], second[128];
    snprintf(first, sizeof first, "%s", T("Settings"));
    snprintf(second, sizeof second, T("Version %s is ready"), "1.2.3");
    snprintf(want, sizeof want, "%s\n%s", first, second);
    CHECK_STR(lang_text("Settings\nVersion 1.2.3 is ready", out, sizeof out), want);
    /* Text that isn't in the table, as it was; a short buffer is cut, not overrun. */
    CHECK_STR(lang_text("Something the PC said", out, sizeof out), "Something the PC said");
    char tiny[6];
    lang_text("Something the PC said", tiny, sizeof tiny);
    CHECK_STR(tiny, "Somet");
    /* Each language has its own words; Auto is English off the console. */
    lang_set(LANG_FR);
    const char *fr = T("Settings");
    lang_set(LANG_ES);
    CHECK(strcmp(fr, T("Settings")) != 0);
    lang_set(LANG_AUTO);
    CHECK(lang_current() == LANG_EN);
    CHECK_STR(lang_name(LANG_FR), "Fran\xC3\xA7" "ais");
    return test_result();
}
