/* types.c: types by extension (spec/registry.md, "How a file gets its type"; points 17 and 42). The table is the
 * registry's, generated into oofs_registry.h; these are helpers a driver calls when a file arrives or is renamed,
 * never the library's own create or rename. A record's name is read from its key, the places turned back into
 * folded characters: an extension is matched without regard to case anyway. */
#include <string.h>
#include "oofs_int.h"
#include "oofs_order.h"
#include "oofs_registry.h"

#define EXT_MAX 8
#define R_KIND      0
#define R_TYPE      8
#define R_CREATOR   12

static const uint8_t bina[4] = { 'B', 'I', 'N', 'A' };

int oofs_code_none(const uint8_t *code)
{
    static const uint8_t zeros[4] = { 0, 0, 0, 0 }, spaces[4] = { ' ', ' ', ' ', ' ' };

    return !memcmp(code, zeros, 4) || !memcmp(code, spaces, 4);
}

/* The name's i-th character: as typed, or (places) turned back from a key's place. */
static uint8_t char_at(const uint8_t *name, uint16_t i, uint8_t places)
{
    return places ? oofs_unorder[name[i]] : name[i];
}

static int by_ext(const uint8_t *name, uint16_t len, uint8_t places, uint8_t *type, uint8_t *creator)
{
    uint8_t ext[EXT_MAX], c;
    uint16_t dot = len, i, n;

    memcpy(type, bina, 4);
    memset(creator, 0, 4);
    while (dot > 0 && char_at(name, (uint16_t)(dot - 1), places) != '.')
        dot--;
    if (dot < 2)
        return 0;                       /* no dot, or only a leading one (".profile") */
    n = (uint16_t)(len - dot);
    if (n < 1 || n > EXT_MAX)
        return 0;
    memset(ext, 0, sizeof ext);
    for (i = 0; i < n; i++) {
        c = char_at(name, (uint16_t)(dot + i), places);
        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
        ext[i] = c;
    }
    for (i = 0; i < OOFS_REG_EXTS; i++)
        if (!memcmp(oofs_reg_ext[i], ext, EXT_MAX)) {
            memcpy(type, oofs_reg_ext[i] + 8, 4);
            memcpy(creator, oofs_reg_ext[i] + 12, 4);
            return 1;
        }
    return 0;
}

int oofs_type_by_ext(const uint8_t *name, uint16_t len, uint8_t *type, uint8_t *creator)
{
    return by_ext(name, len, 0, type, creator);
}

/* The two codes equal, four spaces and four 0 bytes being one (none). */
static int same_code(const uint8_t *a, const uint8_t *b)
{
    return oofs_code_none(a) ? oofs_code_none(b) : !memcmp(a, b, 4);
}

static int arrived_body(struct oofs *v, uint32_t id)
{
    uint8_t *r, *d, type[4], creator[4];
    int keep_creator;
    int err = oofs_cat_find(v, id, &r, &d);

    if (err || oofs_get16le(d + R_KIND) != OOFS_KIND_FILE || !oofs_code_none(d + R_TYPE))
        return err;
    by_ext(r + 5, r[4], 1, type, creator);
    keep_creator = !oofs_code_none(d + R_CREATOR) || oofs_code_none(creator);
    return oofs_cat_set_codes(v, id, type, keep_creator ? 0 : creator);
}

static int renamed_body(struct oofs *v, uint32_t id, const uint8_t *old_name, uint16_t old_len)
{
    uint8_t *r, *d, type[4], creator[4];
    int err = oofs_cat_find(v, id, &r, &d);

    if (err || oofs_get16le(d + R_KIND) != OOFS_KIND_FILE)
        return err;
    by_ext(old_name, old_len, 0, type, creator);
    if (!same_code(d + R_TYPE, type) || !same_code(d + R_CREATOR, creator))
        return OOFS_OK;                 /* given, not the old name's: kept */
    by_ext(r + 5, r[4], 1, type, creator);
    return oofs_cat_set_codes(v, id, type, creator);
}

/* Each a transaction (log.c) */
int oofs_type_arrived(struct oofs *v, uint32_t id)
{
    int err;

    OOFS_TX(v, err, arrived_body(v, id), err == 0);
    return err;
}

int oofs_type_renamed(struct oofs *v, uint32_t id, const uint8_t *old_name, uint16_t old_len)
{
    int err;

    OOFS_TX(v, err, renamed_body(v, id, old_name, old_len), err == 0);
    return err;
}
