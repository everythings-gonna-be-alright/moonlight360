#include "core/lang.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __PPC__
#include "xsdk/system.h"
#endif

typedef struct {
    const char *text[4];   /* English, Ukrainian, French, Spanish */
} Entry;

/* Sorted by the English, so it can be searched by halves (dev/lang/gen.py writes it so). */
static const Entry table[] = {
#include "core/lang_table.inc"
};
enum { ENTRIES = sizeof table / sizeof table[0] };

static Lang chosen = LANG_EN, current = LANG_EN;

void lang_set(Lang lang)
{
    chosen = lang > LANG_AUTO && lang < LANGS ? lang : LANG_AUTO;
    current = chosen;
    if (chosen == LANG_AUTO) {
        current = LANG_EN;
#ifdef __PPC__
        /* The console's language, where the app has it. Ukrainian isn't one of the console's: it is chosen. */
        const uint32_t console = xsdk_system_language();
        current = console == XSDK_LANGUAGE_FRENCH ? LANG_FR : console == XSDK_LANGUAGE_SPANISH ? LANG_ES : LANG_EN;
#endif
    }
}

Lang lang_current(void)
{
    return current;
}

const char *lang_name(Lang lang)
{
    static const char *const names[LANGS] = { "Auto", "English", "\xD0\xA3\xD0\xBA\xD1\x80\xD0\xB0\xD1\x97\xD0\xBD"
                                              "\xD1\x81\xD1\x8C\xD0\xBA\xD0\xB0", "Fran\xC3\xA7" "ais", "Espa\xC3\xB1ol" };
    return lang >= 0 && lang < LANGS ? names[lang] : names[LANG_EN];
}

static int compare(const void *key, const void *entry)
{
    return strcmp((const char *)key, ((const Entry *)entry)->text[0]);
}

static const Entry *find(const char *english)
{
    return english ? bsearch(english, table, ENTRIES, sizeof table[0], compare) : NULL;
}

const char *T(const char *english)
{
    if (current == LANG_EN || !english)
        return english;
    const Entry *e = find(english);
    const char *text = e ? e->text[current - LANG_EN] : NULL;
    return text && text[0] ? text : english;
}

/* ---- formatted messages ---- */

enum { CAPTURES = 6, CAPTURE_CHARS = 128 };

/* The length of the printf conversion at p ("%s", "%.40s", "%lu"...), 0 if p isn't one; "%%" is 2. */
static size_t conversion(const char *p)
{
    if (p[0] != '%')
        return 0;
    if (p[1] == '%')
        return 2;
    size_t n = 1;
    while (p[n] && strchr("-0123456789.*hlzj", p[n]))   /* no space flag: "30% faster" isn't a conversion */
        n++;
    return p[n] && strchr("sducixXfgp", p[n]) ? n + 1 : 0;
}

/* Whether text is format with something in place of each conversion; what was is caught in captures. */
static bool match(const char *format, const char *text, char captures[CAPTURES][CAPTURE_CHARS], int *count)
{
    while (*format) {
        const size_t c = conversion(format);
        if (c == 2 && format[1] == '%') {
            if (*text != '%')
                return false;
            format += 2, text++;
        } else if (c) {
            /* As little as will do, then the rest must match; a longer catch if not. */
            for (const char *end = text; ; end++) {
                if (*count < CAPTURES) {
                    const int saved = *count;
                    snprintf(captures[*count], CAPTURE_CHARS, "%.*s", (int)(end - text), text);
                    (*count)++;
                    if (end > text && match(format + c, end, captures, count))
                        return true;
                    *count = saved;
                }
                if (!*end)
                    return false;
            }
        } else {
            if (*format != *text)
                return false;
            format++, text++;
        }
    }
    return *text == 0;
}

const char *lang_text(const char *english, char *out, size_t size)
{
    if (!size)
        return out;
    snprintf(out, size, "%s", english ? english : "");
    if (current == LANG_EN || !english || !english[0])
        return out;
    const char *exact = T(english);
    if (exact != english) {
        snprintf(out, size, "%s", exact);
        return out;
    }
    /* Each line by itself (a message can be a title, then advice), then the whole against the formats. */
    if (strchr(english, '\n')) {
        size_t at = 0;
        out[0] = 0;
        for (const char *line = english; line && at + 1 < size;) {
            const char *next = strchr(line, '\n');
            char part[512], done[512];
            snprintf(part, sizeof part, "%.*s", next ? (int)(next - line) : (int)strlen(line), line);
            lang_text(part, done, sizeof done);
            at += (size_t)snprintf(out + at, size - at, "%s%s", done, next ? "\n" : "");
            line = next ? next + 1 : NULL;
        }
        return out;
    }
    /* The format that fits with the most of its own words: "Version %s is ready" over "Version %s" or "%s...". */
    char captures[CAPTURES][CAPTURE_CHARS], best_captures[CAPTURES][CAPTURE_CHARS];
    int best = -1, best_count = 0;
    size_t best_words = 0;
    for (int i = 0; i < ENTRIES; i++) {
        const char *format = table[i].text[0], *translated = table[i].text[current - LANG_EN];
        int count = 0;
        if (!strchr(format, '%') || !translated || !translated[0] || !match(format, english, captures, &count))
            continue;
        size_t words = 0;
        for (const char *p = format; *p;) {
            const size_t c = p[0] == '%' && p[1] == '%' ? 0 : conversion(p);
            words += c ? 0 : 1;
            p += c ? c : 1;
        }
        if (words > best_words) {
            best = i, best_count = count, best_words = words;
            memcpy(best_captures, captures, sizeof captures);
        }
    }
    if (best >= 0) {
        const char *translated = table[best].text[current - LANG_EN];
        const int count = best_count;
        char (*const captures_used)[CAPTURE_CHARS] = best_captures;
        /* The translation with what was caught in place of its conversions, in the same order. */
        size_t at = 0;
        int next = 0;
        for (const char *p = translated; *p && at + 1 < size;) {
            const size_t c = conversion(p);
            if (c == 2 && p[1] == '%') {
                out[at++] = '%';
                p += 2;
            } else if (c) {
                /* What it was made with, itself translated if it is a text of the table ("Couldn't reach GitHub"). */
                at += (size_t)snprintf(out + at, size - at, "%s", next < count ? T(captures_used[next]) : "");
                next++;
                p += c;
            } else {
                out[at++] = *p++;
            }
        }
        out[at < size ? at : size - 1] = 0;
        return out;
    }
    return out;
}
