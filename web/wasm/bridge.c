#include "lexer.h"

/* One bounded UTF-8 command buffer. JS copies token bytes before next(). */
static char input[8193];
static Lexer *lexer;

char *begin(void) {
    lexer_free(lexer);
    lexer = lexer_new("");
    lexer->input = input;
    return input;
}

int next(void) {
    lexer->len = strlen(input);
    int before = lexer->pos;
    int type = lexer_next(lexer);
    if (lexer->syntax_error) return -1;
    if (type == TOK_EOF) return 0;
    if (lexer->pos <= before) return -1;
    return type == TOK_WORD ? 1 : 2;
}

const char *word(void) { return lexer->token_text; }
int position(void) { return lexer->pos; }
