/* bytes.c: the accessors, CRC-32 and the error strings. */
#include "oofs.h"

uint16_t oofs_get16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

uint32_t oofs_get32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void oofs_put16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void oofs_put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* A nibble at a time: 64 bytes of table rather than 1 KiB. */
static const uint32_t crc_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL, 0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL, 0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL
};

uint32_t oofs_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ crc_nibble[crc & 15];
        crc = (crc >> 4) ^ crc_nibble[crc & 15];
    }
    return ~crc;
}

const char *oofs_strerror(int err)
{
    switch (err) {
    case OOFS_OK:       return "success";
    case OOFS_EIO:      return "the block device failed";
    case OOFS_ENOTOOFS: return "not an OOFS volume";
    case OOFS_EVERSION: return "another OOFS format version";
    case OOFS_ECORRUPT: return "the volume is damaged";
    case OOFS_EINVAL:   return "invalid argument";
    case OOFS_ENOSPC:   return "no space";
    case OOFS_EROFS:    return "read-only";
    case OOFS_EBUSY:    return "wrong state (mounted or not)";
    case OOFS_ENAME:    return "a name the rules refuse";
    case OOFS_EDAMAGED: return "the volume is marked damaged";
    case OOFS_ERANGE:   return "out of range";
    case OOFS_ENOENT:   return "no such file or folder";
    case OOFS_EEXIST:   return "the name is taken";
    case OOFS_ENOTEMPTY: return "the folder isn't empty";
    case OOFS_ENOTDIR:  return "not a folder";
    case OOFS_EFBIG:    return "past a stream's 4 GiB - 1";
    case OOFS_EISDIR:   return "a folder";
    default:            return "unknown error";
    }
}
