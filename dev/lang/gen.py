#!/usr/bin/env python3
"""The menus' translations: app/lang/strings.json -> app/src/core/lang_table.inc (core/lang.c's table).

    python3 dev/lang/gen.py            writes the table; lists texts in the code with no translation yet
    python3 dev/lang/gen.py --check    also fails (exit 1) on a missing or broken translation (tests/run.sh)
    python3 dev/lang/gen.py --missing  prints the texts with no translation, as JSON, to translate

The texts are what the code marks: T("...") and N_("...") in app/src, and the session's and main's messages that
the menus show (set_view and menu_set_message in stream/session.c and main.c), which core/lang.c's lang_text
translates with what they were made with kept. strings.json holds one entry a text: {"en", "uk", "fr", "es"}.
A translation keeps the English's printf conversions (%s, %d...) in the same order, and fits the font
(dev/fonts/gen_font.py: Latin-1 and Cyrillic, so French writes "oe" for the ligature)."""
import json, os, re, sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
SRC = os.path.join(ROOT, 'app', 'src')
STRINGS = os.path.join(ROOT, 'app', 'lang', 'strings.json')
TABLE = os.path.join(SRC, 'core', 'lang_table.inc')
LANGS = ('uk', 'fr', 'es')
# Phrases the Fresh look swaps inside other texts (menu_fresh.inc's f_places): a translation of a text holding one
# must hold that phrase's own translation, or the swap misses.
SWAPPED = ('(Network tab)', '(Settings, PC)', '(Video tab)', '(Settings, Quality)', '(Play tab)', '(Other tab)',
           '(Settings, Advanced)', 'and that Host PC is its address', "and that it's the PC at the top right",
           'App, on this tab.', 'Y, All apps.')
LITERALS = r'((?:"(?:[^"\\]|\\.)*"\s*)+)'

def c_unescape(literals):
    """A run of C literals as the text they make (\\xNN escapes as UTF-8 bytes)."""
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', literals)
    raw = ''.join(parts)
    out = bytearray(); i = 0
    while i < len(raw):
        if raw[i] == '\\':
            c = raw[i + 1]
            if c == 'x':
                m = re.match(r'[0-9A-Fa-f]{1,2}', raw[i + 2:]); out.append(int(m.group(0), 16)); i += 2 + len(m.group(0)); continue
            out += {'n': b'\n', 't': b'\t', '"': b'"', '\\': b'\\', "'": b"'"}.get(c, c.encode()); i += 2; continue
        out += raw[i].encode(); i += 1
    return out.decode('utf-8')

def c_escape(text):
    """Text as one C literal: ASCII as itself, the rest as \\x escapes, broken where a hex digit would follow one."""
    out = []; hex_before = False
    for b in text.encode('utf-8'):
        ch = chr(b)
        if b >= 0x80:
            out.append('\\x%02X' % b); hex_before = True; continue
        if hex_before and ch in '0123456789abcdefABCDEF':
            out.append('" "')
        hex_before = False
        out.append({'"': '\\"', '\\': '\\\\', '\n': '\\n', '\t': '\\t'}.get(ch, ch))
    return '"' + ''.join(out) + '"'

def code_texts():
    texts = {}
    for folder, _, names in os.walk(SRC):
        for name in names:
            if not name.endswith(('.c', '.h', '.inc')) or name == 'lang_table.inc':
                continue
            path = os.path.join(folder, name)
            src = open(path, encoding='utf-8').read()
            src = re.sub(r'/\*.*?\*/', lambda m: ' ' * len(m.group(0)), src, flags=re.S).replace('\\\n', '\n')
            patterns = [r'\b(?:T|N_)\(\s*' + LITERALS + r'\)']
            if name in ('session.c', 'main.c'):
                patterns.append(r'\b(?:set_view\(\s*\w+,|menu_set_message\()\s*' + LITERALS)
            for pattern in patterns:
                for m in re.finditer(pattern, src):
                    texts.setdefault(c_unescape(m.group(1)), os.path.relpath(path, ROOT))
    return texts

def conversions(text):
    # The app's formats use no space, + or # flags: "30% faster" is a percent sign, not "% f".
    return re.findall(r'%[-0-9.*hlzj]*[sducixXfgp%]', text)

def main():
    entries = json.load(open(STRINGS, encoding='utf-8'))
    by_en = {e['en']: e for e in entries}
    texts = code_texts()
    problems = []
    missing = [t for t in texts if t not in by_en]
    for e in entries:
        for lang in LANGS:
            t = e.get(lang, '')
            if not t:
                problems.append(f'{lang} missing: {e["en"]!r}')
            elif conversions(t) != conversions(e['en']):
                problems.append(f'{lang} changes the conversions {conversions(e["en"])}: {t!r}')
            elif re.search('[\u0152\u0153]', t):
                problems.append(f'{lang} has a letter the font lacks (write "oe"): {t!r}')
            elif ';' in t and ';' not in e['en']:
                problems.append(f'{lang} has a semicolon the English hasn\'t (CONTRIBUTING.md): {t!r}')
            for phrase in SWAPPED if t else ():
                own = by_en.get(phrase, {}).get(lang)
                if phrase in e['en'] and phrase != e['en'] and own and own not in t:
                    problems.append(f'{lang} doesn\'t keep {phrase!r} as {own!r}: {t!r}')
    if '--missing' in sys.argv:
        json.dump([{'en': t, 'where': texts[t]} for t in missing], sys.stdout, ensure_ascii=False, indent=1)
        return 0
    used = sorted((e for e in entries if e['en'] in texts), key=lambda e: e['en'].encode('utf-8'))
    lines = ['/* Made by dev/lang/gen.py from app/lang/strings.json: English, Ukrainian, French, Spanish, sorted by the',
             ' * English as strcmp sorts it (core/lang.c searches it by halves). */']
    for e in used:
        lines.append('{ { ' + ', '.join(c_escape(e[k]) if e.get(k) else 'NULL' for k in ('en',) + LANGS) + ' } },')
    if not used:
        lines.append('{ { "", NULL, NULL, NULL } },')
    open(TABLE, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    unused = [e['en'] for e in entries if e['en'] not in texts]
    print(f'{len(texts)} texts in the code, {len(used)} translated, {len(missing)} not yet, {len(unused)} in strings.json '
          f'no longer used', file=sys.stderr)
    for p in problems[:20]:
        print('  ' + p, file=sys.stderr)
    if '--check' in sys.argv and (missing or problems):
        for t in missing[:20]:
            print(f'  no translation: {t!r} ({texts[t]})', file=sys.stderr)
        return 1
    return 0

sys.exit(main())
