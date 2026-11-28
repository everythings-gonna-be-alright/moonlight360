/* The menus' language: English, Ukrainian, French or Spanish. Text is written in English in the code, as T("..."),
 * and looked up in app/lang/strings.json's table (lang_table.inc, made by dev/lang/gen.py); anything not in it
 * stays English. */
#pragma once
#include <stddef.h>

typedef enum { LANG_AUTO, LANG_EN, LANG_UK, LANG_FR, LANG_ES, LANGS } Lang;

/* Marks text in a table that can't call T (a static initializer) for dev/lang/gen.py: T it where it is used. */
#define N_(text) text

/* The language from now on. LANG_AUTO follows the console's own (French and Spanish; English otherwise). */
void lang_set(Lang lang);
/* What LANG_AUTO came to, or the language set. */
Lang lang_current(void);
/* A language's own name for itself ("Українська"), for the setting. */
const char *lang_name(Lang lang);
/* english in the language in use: a string from the table, or english itself. */
const char *T(const char *english);
/* Text made from one of the table's formats ("Could not reach %s"), translated with what it was made with kept:
 * for messages built in English elsewhere (the session's) and shown here. Into out; returns out. */
const char *lang_text(const char *english, char *out, size_t size);
