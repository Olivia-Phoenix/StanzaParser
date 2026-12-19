#include <stdint.h>
#include <stddef.h>

#include "stanza_parser.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    sp_parser *p = sp_parser_create(NULL, NULL);
    size_t off = 0;

    if (p == NULL) return 0;

    while (off < size) {
        size_t chunk = 1 + (data[off] % 17);
        if (chunk > size - off) chunk = size - off;
        (void)sp_parser_feed(p, data + off, chunk);
        off += chunk;
    }

    sp_parser_destroy(p);
    return 0;
}
