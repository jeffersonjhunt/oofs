/* single.c: OO-Single's footer and metadata (spec/single.md; F7), on bytes in memory. A packed file is its data,
 * its metadata and a 32-byte footer at the very end, found as a ZIP's end record is: these encode and decode the
 * footer and the metadata's fixed bytes, and hold their rules; the walk over a volume and a host's files is the
 * tool's (cmd/osg.c). */
#include <string.h>
#include "oofs.h"

static const uint8_t magic[4] = { 'O', 'O', 'S', 'G' };

#define FT_VERSION      4
#define FT_FLAGS        6
#define FT_DATA_LEN     8
#define FT_META_LEN     12
#define FT_DATA_CRC     16
#define FT_META_CRC     20
#define FT_RES24        24
#define FT_CRC          28

#define MT_KIND         0
#define MT_FLAGS        2
#define MT_TYPE         4
#define MT_CREATOR      8
#define MT_CREATED      12
#define MT_MODIFIED     16
#define MT_FINDER       20
#define MT_NAME_LEN     52
#define MT_RES54        54
#define MT_ATTR_LEN     56

void oofs_osg_footer_encode(const struct oofs_osg_footer *f, uint8_t *buf)
{
    memset(buf, 0, OOFS_OSG_FOOTER);
    memcpy(buf, magic, 4);
    oofs_put16le(buf + FT_VERSION, f->version);
    oofs_put16le(buf + FT_FLAGS, f->flags);
    oofs_put32le(buf + FT_DATA_LEN, f->data_length);
    oofs_put32le(buf + FT_META_LEN, f->meta_length);
    oofs_put32le(buf + FT_DATA_CRC, f->data_crc);
    oofs_put32le(buf + FT_META_CRC, f->meta_crc);
    oofs_put32le(buf + FT_CRC, oofs_crc32c(0, buf, FT_CRC));
}

int oofs_osg_footer_decode(const uint8_t *buf, struct oofs_osg_footer *f)
{
    if (memcmp(buf, magic, 4))
        return OOFS_ENOTOOFS;
    f->version = oofs_get16le(buf + FT_VERSION);
    f->flags = oofs_get16le(buf + FT_FLAGS);
    f->data_length = oofs_get32le(buf + FT_DATA_LEN);
    f->meta_length = oofs_get32le(buf + FT_META_LEN);
    f->data_crc = oofs_get32le(buf + FT_DATA_CRC);
    f->meta_crc = oofs_get32le(buf + FT_META_CRC);
    if (f->version != OOFS_OSG_VERSION)
        return OOFS_EVERSION;
    if (oofs_crc32c(0, buf, FT_CRC) != oofs_get32le(buf + FT_CRC) || (f->flags & ~OOFS_OSG_INNER)
        || oofs_get32le(buf + FT_RES24) || f->meta_length < OOFS_OSG_FIXED)
        return OOFS_ECORRUPT;
    return OOFS_OK;
}

uint32_t oofs_osg_meta_size(uint16_t n, uint32_t a)
{
    uint32_t fixed = OOFS_OSG_FIXED + (uint32_t)n + (n & 1u);

    return a > 0xFFFFFFFFUL - fixed ? 0 : fixed + a;
}

void oofs_osg_meta_encode(const struct oofs_osg_meta *m, uint8_t *buf)
{
    memset(buf, 0, OOFS_OSG_FIXED);
    oofs_put16le(buf + MT_KIND, m->kind);
    oofs_put16le(buf + MT_FLAGS, m->flags);
    memcpy(buf + MT_TYPE, m->type, 4);
    memcpy(buf + MT_CREATOR, m->creator, 4);
    oofs_put32le(buf + MT_CREATED, m->created);
    oofs_put32le(buf + MT_MODIFIED, m->modified);
    memcpy(buf + MT_FINDER, m->finder, 32);
    oofs_put16le(buf + MT_NAME_LEN, m->name_length);
    oofs_put32le(buf + MT_ATTR_LEN, m->attr_length);
}

int oofs_osg_meta_decode(const uint8_t *buf, uint32_t meta_length, struct oofs_osg_meta *m)
{
    m->kind = oofs_get16le(buf + MT_KIND);
    m->flags = oofs_get16le(buf + MT_FLAGS);
    memcpy(m->type, buf + MT_TYPE, 4);
    memcpy(m->creator, buf + MT_CREATOR, 4);
    m->created = oofs_get32le(buf + MT_CREATED);
    m->modified = oofs_get32le(buf + MT_MODIFIED);
    memcpy(m->finder, buf + MT_FINDER, 32);
    m->name_length = oofs_get16le(buf + MT_NAME_LEN);
    m->attr_length = oofs_get32le(buf + MT_ATTR_LEN);
    if (m->kind != OOFS_KIND_FOLDER && m->kind != OOFS_KIND_FILE)
        return OOFS_ECORRUPT;
    if ((m->flags & ~OOFS_FL_KNOWN) || (m->kind == OOFS_KIND_FILE && (m->flags & OOFS_FL_BUNDLE)))
        return OOFS_ECORRUPT;
    if ((m->created && !oofs_date_valid(m->created)) || (m->modified && !oofs_date_valid(m->modified)))
        return OOFS_ECORRUPT;
    if (oofs_get16le(buf + MT_RES54) || m->name_length == 0 || m->name_length > OOFS_OSG_NAME_MAX)
        return OOFS_ECORRUPT;
    if (m->attr_length && m->attr_length < OOFS_ATTR_HDR + OOFS_ATTR_HDR)
        return OOFS_ECORRUPT;
    if (oofs_osg_meta_size(m->name_length, m->attr_length) != meta_length)
        return OOFS_ECORRUPT;
    return OOFS_OK;
}
