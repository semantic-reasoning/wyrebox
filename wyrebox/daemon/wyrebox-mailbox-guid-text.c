#include "wyrebox-mailbox-guid-text.h"

#include <string.h>

#define MAILBOX_GUID_TEXT_LEN 36

static gboolean
is_lower_hex (char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

gboolean
wyrebox_mailbox_guid_text_is_valid (const char *text)
{
    if (text == NULL || strlen (text) != MAILBOX_GUID_TEXT_LEN)
        return FALSE;

    for (gsize i = 0; i < MAILBOX_GUID_TEXT_LEN; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-')
                return FALSE;
        } else if (!is_lower_hex (text[i])) {
            return FALSE;
        }
    }

    /* Version 7; this also rejects the nil and max UUIDs. */
    if (text[14] != '7')
        return FALSE;

    /* RFC 9562 variant: the two high bits of octet 8 are 10. */
    return text[19] == '8' || text[19] == '9' ||
           text[19] == 'a' || text[19] == 'b';
}
