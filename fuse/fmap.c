/* fmap.c: names, errors, dates and modes between Linux and the volume (fmap.h). */
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include "fmap.h"
#include "oofs_order.h"

int fmap_name_in(const char *name, size_t len, uint8_t *out)
{
    const uint8_t *p = (const uint8_t *)name;
    size_t i = 0;
    int n = 0;
    unsigned c;

    if (len == 0)
        return -EINVAL;
    if (len > OOFS_NAME_MAX)
        return -ENAMETOOLONG;               /* 255 UTF-8 bytes; a name has no more characters than bytes */
    while (i < len) {
        c = p[i];
        if (c < 0x80) {
            i++;
        } else if (c == 0xC2 || c == 0xC3) {
            /* U+0080 to U+00FF: the only two-byte forms Latin-1 holds */
            if (i + 1 >= len || (p[i + 1] & 0xC0) != 0x80)
                return -EILSEQ;
            c = ((c & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
            i += 2;
        } else {
            return -EILSEQ;                 /* past Latin-1, an overlong form, or not UTF-8 at all */
        }
        if (oofs_order[c] >= OOFS_PLACE_EXCLUDED_FIRST)
            return -EILSEQ;
        out[n++] = (uint8_t)c;
    }
    if (out[0] == '.' && (n == 1 || (n == 2 && out[1] == '.')))
        return -EINVAL;
    return n;
}

size_t fmap_name_out(const uint8_t *name, uint8_t n, char *out)
{
    size_t o = 0;
    uint8_t i;

    for (i = 0; i < n; i++) {
        if (name[i] < 0x80) {
            out[o++] = (char)name[i];
        } else {
            out[o++] = (char)(0xC0 | (name[i] >> 6));
            out[o++] = (char)(0x80 | (name[i] & 0x3F));
        }
    }
    out[o] = 0;
    return o;
}

int fmap_errno(int e)
{
    switch (e) {
    case OOFS_OK:        return 0;
    case OOFS_EIO:       return EIO;
    case OOFS_ENOTOOFS:  return EINVAL;
    case OOFS_EVERSION:  return EINVAL;
    case OOFS_ECORRUPT:  return EUCLEAN;    /* "structure needs cleaning": fsck.oofs */
    case OOFS_EINVAL:    return EINVAL;
    case OOFS_ENOSPC:    return ENOSPC;
    case OOFS_EROFS:     return EROFS;
    case OOFS_EBUSY:     return EBUSY;
    case OOFS_ENAME:     return EILSEQ;
    case OOFS_EDAMAGED:  return EROFS;
    case OOFS_ERANGE:    return ERANGE;
    case OOFS_ENOENT:    return ENOENT;
    case OOFS_EEXIST:    return EEXIST;
    case OOFS_ENOTEMPTY: return ENOTEMPTY;
    case OOFS_ENOTDIR:   return ENOTDIR;
    case OOFS_EFBIG:     return EFBIG;
    case OOFS_EISDIR:    return EISDIR;
    case OOFS_EAGAIN:    return EAGAIN;
    default:             return EIO;
    }
}

time_t fmap_time(uint32_t date)
{
    struct oofs_tm t;
    struct tm lt;

    if (oofs_date_unpack(date, &t))
        return 0;
    memset(&lt, 0, sizeof lt);
    lt.tm_year = t.year - 1900;
    lt.tm_mon = t.month - 1;
    lt.tm_mday = t.day;
    lt.tm_hour = t.hour;
    lt.tm_min = t.minute;
    lt.tm_sec = t.second;
    lt.tm_isdst = -1;
    return mktime(&lt);
}

uint32_t fmap_date(time_t t)
{
    static const struct oofs_tm lo = { 1980, 1, 1, 0, 0, 0 }, hi = { 2107, 12, 31, 23, 59, 58 };
    struct oofs_tm o;
    struct tm lt;
    uint32_t d;

    if (!localtime_r(&t, &lt) || lt.tm_year + 1900 < 1980) {
        o = lo;
    } else if (lt.tm_year + 1900 > 2107) {
        o = hi;
    } else {
        o.year = (uint16_t)(lt.tm_year + 1900);
        o.month = (uint8_t)(lt.tm_mon + 1);
        o.day = (uint8_t)lt.tm_mday;
        o.hour = (uint8_t)lt.tm_hour;
        o.minute = (uint8_t)lt.tm_min;
        o.second = (uint8_t)(lt.tm_sec > 59 ? 59 : lt.tm_sec);
    }
    if (oofs_date_pack(&o, &d))
        oofs_date_pack(&lo, &d);
    return d;
}

mode_t fmap_mode(uint16_t kind, uint16_t flags, mode_t umask_bits)
{
    mode_t m = 0777 & ~umask_bits;

    if (flags & OOFS_FL_LOCKED)
        m &= ~(mode_t)0222;
    return (kind == OOFS_KIND_FOLDER ? S_IFDIR : S_IFREG) | m;
}

uint16_t fmap_chmod(uint16_t flags, mode_t mode)
{
    if (mode & 0222)
        return (uint16_t)(flags & ~OOFS_FL_LOCKED);
    return (uint16_t)(flags | OOFS_FL_LOCKED);
}

/* ---- Extended attributes ---- */

static const struct { const char *name; int kind; } fields[] = {
    { "user.oofs.type", FX_TYPE }, { "user.oofs.creator", FX_CREATOR }, { "user.oofs.flags", FX_FLAGS },
    { "user.oofs.finder", FX_FINDER }, { "user.oofs.crtime", FX_CRTIME }, { "user.oofs.backup", FX_BACKUP },
    { "user.oofs.change", FX_CHANGE }
};

int fmap_xattr_name(const char *name, uint8_t *tag)
{
    size_t i, n, p = sizeof FMAP_ITEM_PREFIX - 1;

    if (strncmp(name, "user.", 5))
        return FX_OTHER_NS;
    for (i = 0; i < sizeof fields / sizeof fields[0]; i++)
        if (!strcmp(name, fields[i].name))
            return fields[i].kind;
    if (strncmp(name, FMAP_ITEM_PREFIX, p))
        return FX_USER_OTHER;
    n = strlen(name + p);
    if (n < 1 || n > 4)
        return FX_BAD_ITEM;
    memset(tag, ' ', 4);
    memcpy(tag, name + p, n);
    return oofs_attr_tag_ok(tag) ? FX_ITEM : FX_BAD_ITEM;
}

size_t fmap_item_name(const uint8_t *tag, char *out)
{
    size_t p = sizeof FMAP_ITEM_PREFIX - 1, n = 4;

    while (n > 1 && tag[n - 1] == ' ')
        n--;
    memcpy(out, FMAP_ITEM_PREFIX, p);
    memcpy(out + p, tag, n);
    out[p + n] = 0;
    return p + n;
}

static const char *const flag_words[6] = { "locked", "hidden", "system", "bundle", "customicon", "archived" };

size_t fmap_flags_text(uint16_t flags, char *out)
{
    size_t n = 0, w;
    int i;

    for (i = 0; i < 6; i++)
        if (flags & (1u << i)) {
            if (n)
                out[n++] = ',';
            w = strlen(flag_words[i]);
            memcpy(out + n, flag_words[i], w);
            n += w;
        }
    out[n] = 0;
    return n;
}

int fmap_flags_parse(const char *s, size_t n, uint16_t *flags)
{
    size_t i = 0, a, b, w;
    int k;

    *flags = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\n'))
            i++;
        a = i;
        while (i < n && s[i] != ',')
            i++;
        b = i;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\n'))
            b--;
        if (i < n)
            i++;                            /* the comma */
        if (b == a)
            continue;
        for (k = 0; k < 6; k++) {
            w = strlen(flag_words[k]);
            if (b - a == w && !memcmp(s + a, flag_words[k], w))
                break;
        }
        if (k == 6)
            return -EINVAL;
        *flags = (uint16_t)(*flags | (1u << k));
    }
    return 0;
}

size_t fmap_date_text(uint32_t date, char *out)
{
    struct oofs_tm t;
    static const char digits[] = "0123456789";
    unsigned vals[6], widths[6] = { 4, 2, 2, 2, 2, 2 }, i, j, x;
    const char seps[6] = { '-', '-', ' ', ':', ':', 0 };
    size_t n = 0;

    if (oofs_date_unpack(date, &t)) {
        out[0] = 0;
        return 0;
    }
    vals[0] = t.year, vals[1] = t.month, vals[2] = t.day, vals[3] = t.hour, vals[4] = t.minute, vals[5] = t.second;
    for (i = 0; i < 6; i++) {
        for (j = widths[i], x = vals[i]; j > 0; j--, x /= 10)
            out[n + j - 1] = digits[x % 10];
        n += widths[i];
        if (seps[i])
            out[n++] = seps[i];
    }
    out[n] = 0;
    return n;
}

int fmap_date_parse(const char *s, size_t n, uint32_t *date)
{
    static const char shape[] = "dddd-dd-dd dd:dd:dd";
    struct oofs_tm t;
    unsigned v[6] = { 0 }, f = 0;
    size_t i;

    if (n && s[n - 1] == '\n')
        n--;
    if (n != sizeof shape - 1)
        return -EINVAL;
    for (i = 0; i < n; i++) {
        if (shape[i] == 'd') {
            if (s[i] < '0' || s[i] > '9')
                return -EINVAL;
            v[f] = v[f] * 10 + (unsigned)(s[i] - '0');
        } else if (s[i] == shape[i] || (i == 10 && s[i] == 'T')) {
            f++;
        } else {
            return -EINVAL;
        }
    }
    if (v[0] < 1980 || v[0] > 2107)
        return -EINVAL;
    t.year = (uint16_t)v[0];
    t.month = (uint8_t)v[1];
    t.day = (uint8_t)v[2];
    t.hour = (uint8_t)v[3];
    t.minute = (uint8_t)v[4];
    t.second = (uint8_t)v[5];
    return oofs_date_pack(&t, date) ? -EINVAL : 0;
}

int fmap_code_parse(const char *s, size_t n, uint8_t *code)
{
    if (n > 4)
        return -E2BIG;
    if (n == 0) {
        memset(code, 0, 4);
        return 0;
    }
    memset(code, ' ', 4);
    memcpy(code, s, n);
    if (oofs_code_none(code))
        memset(code, 0, 4);                 /* four spaces or four 0 bytes: none, written as 0s */
    return 0;
}
