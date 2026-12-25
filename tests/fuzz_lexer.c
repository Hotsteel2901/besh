#include "lexer.h"
#include <stdint.h>
#include <assert.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return 0;
    char *source = sh_strndup((const char *)data, size);
    Lexer *l = lexer_new(source);
    l->quiet = 1;
    while (l->pos < l->len) {
        int start = l->pos;
        if (lexer_next(l) == TOK_EOF || l->syntax_error) break;
        assert(l->pos > start && l->pos <= l->len);
    }
    lexer_free(l);
    free(source);
    return 0;
}
