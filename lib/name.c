/* name.c: the name rules (spec/order.md): Latin-1, the excluded codes, the lengths, "." and "..". */
#include "oofs.h"
#include "oofs_order.h"

int oofs_name_check(const uint8_t *name, uint16_t len, uint16_t max)
{
    uint16_t i, utf8 = 0;

    if (len == 0 || len > max)
        return OOFS_ENAME;
    for (i = 0; i < len; i++) {
        if (oofs_order[name[i]] >= OOFS_PLACE_EXCLUDED_FIRST)
            return OOFS_ENAME;
        utf8 += name[i] >= 0x80 ? 2 : 1;
    }
    if (utf8 > max)
        return OOFS_ENAME;
    if (name[0] == '.' && (len == 1 || (len == 2 && name[1] == '.')))
        return OOFS_ENAME;
    return OOFS_OK;
}
