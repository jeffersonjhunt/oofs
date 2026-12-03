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
