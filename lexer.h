#ifndef BESH_LEXER_H
#define BESH_LEXER_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HEREDOC_BUF 4096
void *sh_malloc(size_t n);
void *sh_realloc(void *p, size_t n);
char *sh_strdup(const char *s);
char *sh_strndup(const char *s, size_t n);
int sh_is_special_char(int c);
typedef enum {
    TOK_WORD = 256,       /* plain word / identifier           */
    TOK_PIPE,             /* |                                  */
    TOK_AND,              /* &&                                 */
    TOK_OR,               /* ||                                 */
    TOK_SEMI,             /* ;                                  */
    TOK_DSEMI,            /* ;; (case separator)               */
    TOK_BG,               /* & (background)                     */
    TOK_LREDIR,           /* <                                  */
    TOK_RREDIR,           /* >                                  */
    TOK_APPEND,           /* >>                                 */
    TOK_RREDIR2,          /* >|  (force overwrite, noclobber)  */
    TOK_ERRREDIR,         /* 2>                                 */
    TOK_ERRAPPEND,        /* 2>>                                */
    TOK_ERRDUP,           /* 2>&  (dup fd onto stderr)          */
    TOK_BOTHREDIR,        /* &>  or  >&  (stdout+stderr)       */
    TOK_LPAREN,           /* (                                  */
    TOK_RPAREN,           /* )                                  */
    TOK_LBRACE,           /* {  (brace group)                   */
    TOK_RBRACE,           /* }                                  */
    TOK_HERESTRING,
    TOK_DLESS,            /* <<  (here-document)                */
    TOK_DLESSDASH,        /* <<- (here-doc strip leading tabs)  */
    TOK_NEWLINE,          /* logical newline                    */
    TOK_EOF,              /* end of input                       */
} TokenType;
typedef struct {
    const char *input;
    int         pos;
    int         len;
    int         lineno;
    int         quiet;  /* incomplete input while editing */
    int         token_type;
    char       *token_text;
    int         token_quoted;    /* 1 if token came from quotes   */
    int         token_escaped;   /* 1 if token contained a backslash escape.
                                  * Used for here-document delimiters, where
                                  * bash treats `<<\EOF` like `<<'EOF'`
                                  * (quote removal, no body expansion). */
    int         token_fd;        /* fd number for `N>`/`N<` tokens,
                                  * -1 when the token carried none  */
    int         syntax_error;    /* 1 after an unterminated quote (or a
                                  * similar tokeniser-level error).  bash
                                  * aborts the whole line/script with
                                  * status 2 in that case, so the driver
                                  * checks this and stops rather than
                                  * executing a mangled command. */
} Lexer;

Lexer *lexer_new(const char *input);
void   lexer_free(Lexer *l);
int    lexer_next(Lexer *l);     /* returns token type            */
char  *lexer_heredoc(Lexer *l, const char *delim, int strip_tabs);
char  *lexer_heredoc_ex(Lexer *l, const char *delim, int strip_tabs,
                        int line_consumed);
#endif
