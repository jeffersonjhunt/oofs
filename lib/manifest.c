/* manifest.c: a bundle's manifest, INFO (spec/single.md, "The manifest"; F7): plain text, a key and its value a
 * line. The parser walks the caller's bytes a line at a time and allocates nothing: an entry points into them,
 * its words by offset, so the Finder on the 65C816 reads a manifest in place. It knows the grammar and the keys'
 * names, not what each key's value must be: that is the reader's (cmd/bundle.c checks a bundle). */
#include <string.h>
#include "oofs.h"

static const char keys[][10] = {         /* an array, not pointers: read-only, with no relocations */
    "NAME", "CREATOR", "VERSION", "REQUIRES", "DOCTYPE", "OPENWITH", "PREVIEW", "TRANSLATE", "COMMAND"
};

void oofs_mf_init(struct oofs_mf *m, const uint8_t *buf, uint32_t len)
{
    m->p = buf;
    m->len = len;
    m->pos = 0;
    m->line = 0;
}

static int blank(uint8_t c)
{
    return c == ' ' || c == '\t';
}

static int keych(uint8_t c, uint8_t first)
{
    return (c >= 'A' && c <= 'Z') || (!first && ((c >= '0' && c <= '9') || c == '_'));
}

/* The line at a, n bytes (its end left off): 1 an entry in e, 0 blank, OOFS_ECORRUPT with e->bad. */
static int line(const uint8_t *a, uint32_t n, struct oofs_mf_entry *e)
{
    uint32_t i, j, k;
    uint8_t w;

    if (n > OOFS_MF_LINE) {
        e->bad = OOFS_MB_LONG;
        return OOFS_ECORRUPT;
    }
    for (i = 0; i < n; i++)
        if ((a[i] < 0x20 && a[i] != '\t') || a[i] == 0x7F) {
            e->bad = OOFS_MB_CHAR;
            return OOFS_ECORRUPT;
        }
    for (i = 0; i < n && a[i] != ';'; i++)
        ;
    n = i;                              /* the comment left off */
    for (i = 0; i < n && blank(a[i]); i++)
        ;
    while (n > i && blank(a[n - 1]))
        n--;
    if (i == n)
        return 0;
    for (j = i; j < n && keych(a[j], (uint8_t)(j == i)); j++)
        ;
    if (j == i || j - i > OOFS_MF_KEY || (j < n && !blank(a[j]) && a[j] != '=')) {
        e->bad = OOFS_MB_KEY;
        return OOFS_ECORRUPT;
    }
    e->key = a + i;
    e->key_len = (uint8_t)(j - i);
    for (; j < n && blank(a[j]); j++)
        ;
    if (j == n || a[j] != '=') {
        e->bad = OOFS_MB_EQUALS;
        return OOFS_ECORRUPT;
    }
    for (j++; j < n && blank(a[j]); j++)
        ;
    if (j == n) {
        e->bad = OOFS_MB_EMPTY;
        return OOFS_ECORRUPT;
    }
    e->value = a + j;
    e->value_len = (uint8_t)(n - j);
    e->words = 0;
    for (k = 0; k < e->value_len;) {
        if (blank(e->value[k])) {
            k++;
            continue;
        }
        if (e->words == OOFS_MF_WORDS) {
            e->bad = OOFS_MB_WORDS;
            return OOFS_ECORRUPT;
        }
        e->woff[e->words] = (uint8_t)k;
        for (w = 0; k < e->value_len && !blank(e->value[k]); k++)
            w++;
        e->wlen[e->words++] = w;
    }
    e->key_id = OOFS_MK_OTHER;
    for (k = 0; k < sizeof keys / sizeof keys[0]; k++)
        if (strlen(keys[k]) == e->key_len && !memcmp(keys[k], e->key, e->key_len))
            e->key_id = (uint8_t)(k + 1);
    return 1;
}

int oofs_mf_next(struct oofs_mf *m, struct oofs_mf_entry *e)
{
    uint32_t s, n;
    int r;

    while (m->pos < m->len) {
        s = m->pos;
        while (m->pos < m->len && m->p[m->pos] != '\n')
            m->pos++;
        n = m->pos - s;
        if (m->pos < m->len)
            m->pos++;                   /* the LF */
        if (n && m->p[s + n - 1] == '\r')
            n--;                        /* CR LF */
        m->line++;
        e->line = m->line;
        e->bad = OOFS_MB_NONE;
        r = line(m->p + s, n, e);
        if (r)
            return r;
    }
    return 0;
}

int oofs_mf_code(const uint8_t *w, uint8_t n, uint8_t *code)
{
    uint8_t i;

    if (n < 1 || n > 4)
        return OOFS_EINVAL;
    for (i = 0; i < n; i++)
        if (w[i] <= 0x20 || w[i] > 0x7E)
            return OOFS_EINVAL;
    memset(code, ' ', 4);
    memcpy(code, w, n);
    return OOFS_OK;
}

int oofs_mf_pair(const uint8_t *w, uint8_t n, const char *name, const uint8_t **val, uint8_t *vlen)
{
    size_t k = strlen(name);

    if (n <= k || memcmp(w, name, k) || w[k] != '=')
        return 0;
    *val = w + k + 1;
    *vlen = (uint8_t)(n - k - 1);
    return 1;
}
