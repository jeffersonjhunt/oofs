/* bundle.c: the bundle check (spec/single.md, "The bundle check"; tool.h): a folder that the system treats as one
 * thing, its flag, type and creator, and its manifest, INFO, read by the library's parser (lib/manifest.c) and held
 * against the registry (include/oofs_registry_codes.h, generated from spec/registry.txt). It reports every
 * problem it finds, each plainly, and changes nothing. */
#define _POSIX_C_SOURCE 200809L
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tool.h"
#include "oofs_registry_codes.h"

#define INFO_MAX    16384u          /* a manifest's bytes at most */

static const uint8_t appl[4] = { 'A', 'P', 'P', 'L' }, x816[4] = { 'X', '8', '1', '6' };

/* ---- codes against the registry ---- */

static int in_table(const uint8_t *code, const uint8_t *table, int n, int width)
{
    int i;

    for (i = 0; i < n; i++)
        if (!memcmp(table + i * width, code, 4))
            return 1;
    return 0;
}

const char *bundle_code_problem(const uint8_t *code, int kind)
{
    int i, cap = 0, end = 4;

    while (end > 0 && code[end - 1] == ' ')
        end--;
    if (end == 0 || code[0] == ' ')
        return "breaks the registry's rules: printable ASCII, no leading space";
    for (i = 0; i < 4; i++) {
        if (code[i] < 0x20 || code[i] > 0x7E || (i < end && code[i] == ' '))
            return "breaks the registry's rules: printable ASCII, no space but at its end";
        cap |= code[i] >= 'A' && code[i] <= 'Z';
    }
    if (!cap)
        return 0;                       /* all lower case: private, never registered */
    if (kind == 't' && in_table(code, &oofs_reg_type[0][0], OOFS_REG_TYPES, 8))
        return 0;
    if (kind == 'c' && in_table(code, &oofs_reg_creator[0][0], OOFS_REG_CREATORS, 4))
        return 0;
    if (kind == 'k' && in_table(code, &oofs_reg_class[0][0], OOFS_REG_CLASSES, 4))
        return 0;
    return "not registered: a code with a capital is the registry's to assign (spec/registry.txt)";
}

/* ---- the check ---- */

struct bc {
    struct oofs *v;
    const struct oofs_entry *e;
    bundle_report_fn report;
    void *user;
    int problems;
};

#if defined(__GNUC__)
static void say(struct bc *b, int level, uint32_t line, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
#endif
static void say(struct bc *b, int level, uint32_t line, const char *fmt, ...)
{
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    b->problems += level == BC_PROBLEM;
    b->report(b->user, level, line, msg);
}

/* A code for display: its characters, its trailing spaces kept inside the quotes. */
static const char *shown(const uint8_t *code, char *out)
{
    int i;

    for (i = 0; i < 4; i++)
        out[i] = code[i] >= 0x20 && code[i] <= 0x7E ? (char)code[i] : '?';
    out[4] = 0;
    return out;
}

/* A word of an entry, NUL-terminated in out (OOFS_MF_LINE + 1). */
static const char *word(const struct oofs_mf_entry *m, int i, char *out)
{
    memcpy(out, m->value + m->woff[i], m->wlen[i]);
    out[m->wlen[i]] = 0;
    return out;
}

/* The bundle's file at path (inside it: names separated by '/', no "." or ".."): 0 and f, or an error. */
static int inside(struct bc *b, const uint8_t *p, uint8_t n, struct oofs_entry *f)
{
    char comp[OOFS_MF_LINE + 1];
    uint8_t name[OOFS_NAME_MAX];
    uint8_t i = 0, j;
    int len, err;

    *f = *b->e;
    if (n == 0 || p[0] == '/')
        return OOFS_EINVAL;
    while (i < n) {
        for (j = i; j < n && p[j] != '/'; j++)
            ;
        memcpy(comp, p + i, (size_t)(j - i));
        comp[j - i] = 0;
        if (j == i || !strcmp(comp, ".") || !strcmp(comp, "..") || f->kind != OOFS_KIND_FOLDER)
            return OOFS_EINVAL;
        len = tool_name_in(comp, name);
        if (len < 0)
            return OOFS_EINVAL;
        err = oofs_lookup(b->v, f->id, name, (uint16_t)len, f);
        if (err)
            return err;
        i = (uint8_t)(j + (j < n));
    }
    return OOFS_OK;
}

/* A module named by module=FILE: a 65C816 file inside the bundle. */
static void module(struct bc *b, const struct oofs_mf_entry *m, const uint8_t *p, uint8_t n, const char *key)
{
    struct oofs_entry f;
    char w[OOFS_MF_LINE + 1], t[5];
    int err = inside(b, p, n, &f);

    memcpy(w, p, n);
    w[n] = 0;
    if (err == OOFS_EINVAL)
        say(b, BC_PROBLEM, m->line, "%s: module=%s isn't a path inside the bundle", key, w);
    else if (err == OOFS_ENOENT || err == OOFS_ENOTDIR)
        say(b, BC_PROBLEM, m->line, "%s: module=%s: no such file in the bundle", key, w);
    else if (err)
        say(b, BC_PROBLEM, m->line, "%s: module=%s can't be read: %s", key, w, oofs_strerror(err));
    else if (f.kind != OOFS_KIND_FILE)
        say(b, BC_PROBLEM, m->line, "%s: module=%s is a folder", key, w);
    else if (memcmp(f.type, x816, 4))
        say(b, BC_PROBLEM, m->line, "%s: module=%s is type '%s', not X816 (65C816 code)", key, w,
            shown(f.type, t));
}

/* A type or class word of OPENWITH, or a type word elsewhere (classes: 0). */
static void code_word(struct bc *b, const struct oofs_mf_entry *m, int i, const char *key, int classes)
{
    char w[OOFS_MF_LINE + 1], t[5];
    const char *why;
    uint8_t code[4];
    int k = 't', skip = 0;

    word(m, i, w);
    if (classes && !strncmp(w, "class:", 6)) {
        k = 'k';
        skip = 6;
    }
    if (oofs_mf_code(m->value + m->woff[i] + skip, (uint8_t)(m->wlen[i] - skip), code)) {
        say(b, BC_PROBLEM, m->line, "%s: '%s' isn't a %s (1-4 printable characters)", key, w + skip,
            k == 'k' ? "class" : "type");
        return;
    }
    why = bundle_code_problem(code, k);
    if (why)
        say(b, BC_PROBLEM, m->line, "%s: %s '%s' %s", key, k == 'k' ? "class" : "type", shown(code, t), why);
}

static int digits(const uint8_t *p, uint8_t n, unsigned long *val)
{
    uint8_t i;

    *val = 0;
    if (n == 0 || n > 6)
        return 0;
    for (i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9')
            return 0;
        *val = *val * 10 + (unsigned long)(p[i] - '0');
    }
    return 1;
}

struct seen {
    uint32_t name, creator, version, command;   /* the line each was first given on */
    uint8_t creator_code[4];
    int has_creator;
    uint32_t icon_line;                         /* the first icon= */
    uint8_t doctypes[64][4];
    int ndoc;
};

static void once(struct bc *b, const struct oofs_mf_entry *m, uint32_t *first, const char *key)
{
    if (*first)
        say(b, BC_PROBLEM, m->line, "%s given twice (first on line %lu)", key, (unsigned long)*first);
    else
        *first = m->line;
}

static void doctype(struct bc *b, const struct oofs_mf_entry *m, struct seen *s)
{
    char w[OOFS_MF_LINE + 1], t[5];
    const uint8_t *val;
    uint8_t vlen, code[4], type[4], creator[4], ext[16];
    unsigned long n;
    int i, j, role = 0;

    code_word(b, m, 0, "DOCTYPE", 0);
    if (!oofs_mf_code(m->value + m->woff[0], m->wlen[0], code)) {
        for (j = 0; j < s->ndoc; j++)
            if (!memcmp(s->doctypes[j], code, 4))
                say(b, BC_PROBLEM, m->line, "DOCTYPE '%s' given twice", shown(code, t));
        if (s->ndoc < 64)
            memcpy(s->doctypes[s->ndoc++], code, 4);
    }
    for (i = 1; i < m->words; i++) {
        const uint8_t *p = m->value + m->woff[i];
        uint8_t n8 = m->wlen[i];
        word(m, i, w);
        if (oofs_mf_pair(p, n8, "ext", &val, &vlen)) {
            int ok = vlen >= 1 && vlen <= 8;
            for (j = 0; j < vlen; j++)
                ok &= (val[j] >= 'A' && val[j] <= 'Z') || (val[j] >= 'a' && val[j] <= 'z')
                      || (val[j] >= '0' && val[j] <= '9');
            if (!ok) {
                say(b, BC_PROBLEM, m->line, "DOCTYPE: %s: an extension is 1-8 letters or digits", w);
                continue;
            }
            ext[0] = 'x';
            ext[1] = '.';
            memcpy(ext + 2, val, vlen);
            if (oofs_type_by_ext(ext, (uint16_t)(vlen + 2), type, creator) && memcmp(type, code, 4))
                say(b, BC_PROBLEM, m->line, "DOCTYPE: %s: the registry gives that extension to '%s'", w,
                    shown(type, t));
        } else if (oofs_mf_pair(p, n8, "icon", &val, &vlen)) {
            if (!digits(val, vlen, &n) || n > 255)
                say(b, BC_PROBLEM, m->line, "DOCTYPE: %s: an icon is a number, 0-255, in the bundle's ICONS", w);
            else if (!s->icon_line)
                s->icon_line = m->line;
        } else if (oofs_mf_pair(p, n8, "role", &val, &vlen)) {
            if ((vlen == 6 && !memcmp(val, "editor", 6)) || (vlen == 6 && !memcmp(val, "viewer", 6)))
                role++;
            else
                say(b, BC_PROBLEM, m->line, "DOCTYPE: %s: the role is editor or viewer", w);
        } else {
            say(b, BC_PROBLEM, m->line, "DOCTYPE: '%s' isn't ext=, icon= or role=", w);
        }
    }
    if (role != 1)
        say(b, BC_PROBLEM, m->line, "DOCTYPE needs one role=editor or role=viewer");
}

static void entry(struct bc *b, const struct oofs_mf_entry *m, struct seen *s)
{
    char w[OOFS_MF_LINE + 1], t[5];
    const uint8_t *val;
    uint8_t vlen, code[4];
    const char *why;
    int i, ok;

    switch (m->key_id) {
    case OOFS_MK_NAME:
        once(b, m, &s->name, "NAME");
        break;
    case OOFS_MK_CREATOR:
        once(b, m, &s->creator, "CREATOR");
        if (m->words != 1 || oofs_mf_code(m->value, m->wlen[0], code)) {
            say(b, BC_PROBLEM, m->line, "CREATOR is one code: 1-4 printable characters");
            break;
        }
        why = bundle_code_problem(code, 'c');
        if (why)
            say(b, BC_PROBLEM, m->line, "CREATOR '%s' %s", shown(code, t), why);
        if (!s->has_creator) {
            memcpy(s->creator_code, code, 4);
            s->has_creator = 1;
        }
        break;
    case OOFS_MK_VERSION:
        once(b, m, &s->version, "VERSION");
        ok = m->words == 1 && m->value[0] != '.' && m->value[m->value_len - 1] != '.';
        for (i = 0; ok && i < m->value_len; i++)
            ok = (m->value[i] >= '0' && m->value[i] <= '9') || (m->value[i] == '.' && m->value[i + 1] != '.');
        if (!ok)
            say(b, BC_PROBLEM, m->line, "VERSION is numbers separated by dots (1.2, 1.2.3)");
        break;
    case OOFS_MK_REQUIRES: {
        int start = 0;
        for (i = 0; i <= m->value_len; i++)
            if (i == m->value_len || m->value[i] == ',') {
                int a = start, z = i;
                while (a < z && (m->value[a] == ' ' || m->value[a] == '\t'))
                    a++;
                if (a == z)
                    say(b, BC_PROBLEM, m->line, "REQUIRES: an empty requirement between commas");
                start = i + 1;
            }
        break;
    }
    case OOFS_MK_DOCTYPE:
        doctype(b, m, s);
        break;
    case OOFS_MK_OPENWITH:
        for (i = 0; i < m->words; i++)
            code_word(b, m, i, "OPENWITH", 1);
        break;
    case OOFS_MK_PREVIEW:
        code_word(b, m, 0, "PREVIEW", 0);
        if (m->words != 2 || !oofs_mf_pair(m->value + m->woff[1], m->wlen[1], "module", &val, &vlen))
            say(b, BC_PROBLEM, m->line, "PREVIEW is a type and module=FILE");
        else
            module(b, m, val, vlen, "PREVIEW");
        break;
    case OOFS_MK_TRANSLATE:
        if (m->words != 4 || m->wlen[1] != 2 || memcmp(m->value + m->woff[1], "->", 2)
            || !oofs_mf_pair(m->value + m->woff[3], m->wlen[3], "module", &val, &vlen)) {
            say(b, BC_PROBLEM, m->line, "TRANSLATE is a type, ->, a type and module=FILE");
            break;
        }
        code_word(b, m, 0, "TRANSLATE", 0);
        code_word(b, m, 2, "TRANSLATE", 0);
        module(b, m, val, vlen, "TRANSLATE");
        break;
    case OOFS_MK_COMMAND: {
        struct oofs_entry f;
        uint8_t name[OOFS_NAME_MAX];
        once(b, m, &s->command, "COMMAND");
        ok = m->words == 1 && m->value_len <= 8;
        for (i = 0; ok && i < m->value_len; i++)
            ok = (m->value[i] >= 'A' && m->value[i] <= 'Z') || (m->value[i] >= 'a' && m->value[i] <= 'z')
                 || (m->value[i] >= '0' && m->value[i] <= '9');
        if (!ok) {
            say(b, BC_PROBLEM, m->line, "COMMAND is the shell's name for it: 1-8 letters or digits");
            break;
        }
        memcpy(name, m->value, m->value_len);
        memcpy(name + m->value_len, ".816", 4);
        word(m, 0, w);
        i = oofs_lookup(b->v, b->e->id, name, (uint16_t)(m->value_len + 4), &f);
        if (i == OOFS_ENOENT)
            say(b, BC_PROBLEM, m->line, "COMMAND %s: no executable %s.816 in the bundle", w, w);
        else if (i)
            say(b, BC_PROBLEM, m->line, "COMMAND %s: %s.816 can't be read: %s", w, w, oofs_strerror(i));
        else if (f.kind != OOFS_KIND_FILE)
            say(b, BC_PROBLEM, m->line, "COMMAND %s: %s.816 is a folder", w, w);
        else if (memcmp(f.type, x816, 4))
            say(b, BC_PROBLEM, m->line, "COMMAND %s: %s.816 is type '%s', not X816", w, w, shown(f.type, t));
        else if (f.data_length == 0)
            say(b, BC_PROBLEM, m->line, "COMMAND %s: %s.816 is empty", w, w);
        break;
    }
    default:
        memcpy(w, m->key, m->key_len);
        w[m->key_len] = 0;
        say(b, BC_NOTE, m->line, "%s isn't a key this version knows: ignored", w);
        break;
    }
}

static const char *bad_line(int bad)
{
    switch (bad) {
    case OOFS_MB_LONG:   return "longer than 255 bytes";
    case OOFS_MB_CHAR:   return "a control character";
    case OOFS_MB_KEY:    return "no key: a key is a capital, then capitals, digits or _, 15 at most";
    case OOFS_MB_EQUALS: return "no '=' after the key";
    case OOFS_MB_EMPTY:  return "nothing after the '='";
    case OOFS_MB_WORDS:  return "more than 16 words";
    default:             return "not a line of the manifest";
    }
}

/* INFO's bytes in a new buffer: 0 and *buf, OOFS_ENOENT, or another error (a folder, too long: why says). */
static int read_info(struct oofs *v, const struct oofs_entry *e, uint8_t **buf, uint32_t *len, const char **why)
{
    struct oofs_entry f;
    struct oofs_file fl;
    uint32_t got;
    int err = oofs_lookup(v, e->id, (const uint8_t *)"INFO", 4, &f);

    *why = 0;
    if (err)
        return err;
    if (f.kind != OOFS_KIND_FILE) {
        *why = "INFO is a folder, not the manifest";
        return OOFS_EISDIR;
    }
    if (f.data_length > INFO_MAX) {
        *why = "INFO is over 16 KiB";
        return OOFS_EFBIG;
    }
    *buf = malloc(f.data_length + 1);
    if (!*buf)
        return OOFS_EIO;
    err = oofs_open(v, f.id, &fl);
    if (!err)
        err = oofs_read(v, &fl, 0, *buf, f.data_length, &got);
    if (!err && got != f.data_length)
        err = OOFS_ECORRUPT;
    if (err) {
        free(*buf);
        return err;
    }
    *len = got;
    return OOFS_OK;
}

int bundle_check(struct oofs *v, const struct oofs_entry *e, bundle_report_fn report, void *user)
{
    struct bc b;
    struct seen s;
    struct oofs_mf mf;
    struct oofs_mf_entry m;
    struct oofs_entry f;
    char t[5], t2[5];
    const char *why;
    uint8_t *info = 0;
    uint32_t len = 0;
    int app, err, r;

    memset(&b, 0, sizeof b);
    memset(&s, 0, sizeof s);
    b.v = v;
    b.e = e;
    b.report = report;
    b.user = user;
    if (e->kind != OOFS_KIND_FOLDER) {
        say(&b, BC_PROBLEM, 0, "not a folder: a bundle is a folder");
        return b.problems;
    }
    if (!(e->flags & OOFS_FL_BUNDLE))
        say(&b, BC_PROBLEM, 0, "the BUNDLE flag isn't set (oofs bundle -m sets it)");
    app = !memcmp(e->type, appl, 4);
    if (oofs_code_none(e->type))
        say(&b, BC_PROBLEM, 0, "no type: an application bundle is APPL, a document bundle its document's type");
    else if ((why = bundle_code_problem(e->type, 't')) != 0)
        say(&b, BC_PROBLEM, 0, "the type '%s' %s", shown(e->type, t), why);
    if (app && oofs_code_none(e->creator))
        say(&b, BC_PROBLEM, 0, "no creator: an application bundle's is its application's, as INFO's CREATOR");
    else if (!oofs_code_none(e->creator) && (why = bundle_code_problem(e->creator, 'c')) != 0)
        say(&b, BC_PROBLEM, 0, "the creator '%s' %s", shown(e->creator, t), why);
    if (app && (e->name_length < 5 || (e->name[e->name_length - 4] != '.'
                                       || (e->name[e->name_length - 3] | 0x20) != 'a'
                                       || (e->name[e->name_length - 2] | 0x20) != 'p'
                                       || (e->name[e->name_length - 1] | 0x20) != 'p')))
        say(&b, BC_NOTE, 0, "an application bundle's name usually ends .app, plain in a listing and on a PC");

    err = read_info(v, e, &info, &len, &why);
    if (err == OOFS_ENOENT) {
        if (app)
            say(&b, BC_PROBLEM, 0, "no INFO: an application bundle's manifest");
        return b.problems;
    }
    if (err) {
        if (why) {
            say(&b, BC_PROBLEM, 0, "%s", why);
            return b.problems;
        }
        return err;
    }
    oofs_mf_init(&mf, info, len);
    while ((r = oofs_mf_next(&mf, &m)) != 0) {
        if (r < 0)
            say(&b, BC_PROBLEM, m.line, "%s", bad_line(m.bad));
        else
            entry(&b, &m, &s);
    }
    free(info);
    if (app) {
        if (!s.name)
            say(&b, BC_PROBLEM, 0, "INFO has no NAME");
        if (!s.creator)
            say(&b, BC_PROBLEM, 0, "INFO has no CREATOR");
        if (!s.command)
            say(&b, BC_PROBLEM, 0, "INFO has no COMMAND: the shell's name for it, and its executable's");
    }
    if (s.has_creator && !oofs_code_none(e->creator) && memcmp(s.creator_code, e->creator, 4))
        say(&b, BC_PROBLEM, s.creator, "the folder's creator is '%s', INFO's CREATOR '%s'", shown(e->creator, t),
            shown(s.creator_code, t2));
    if (s.icon_line) {
        err = oofs_lookup(v, e->id, (const uint8_t *)"ICONS", 5, &f);
        if (err == OOFS_ENOENT || (!err && f.kind != OOFS_KIND_FILE))
            say(&b, BC_PROBLEM, s.icon_line, "icon= names an icon, and the bundle has no ICONS file");
        else if (err)
            return err;
    }
    return b.problems;
}

int bundle_info_creator(struct oofs *v, const struct oofs_entry *e, uint8_t *creator)
{
    struct oofs_mf mf;
    struct oofs_mf_entry m;
    const char *why;
    uint8_t *info;
    uint32_t len;
    int err = read_info(v, e, &info, &len, &why), r, found = 0;

    if (err)
        return err;
    oofs_mf_init(&mf, info, len);
    while ((r = oofs_mf_next(&mf, &m)) != 0 && !found)
        if (r > 0 && m.key_id == OOFS_MK_CREATOR) {
            found = m.words == 1 && !oofs_mf_code(m.value, m.wlen[0], creator) ? 1 : -1;
        }
    free(info);
    return found > 0 ? OOFS_OK : found < 0 ? OOFS_ECORRUPT : OOFS_ENOENT;
}
