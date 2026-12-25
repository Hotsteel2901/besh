#include "shell.h"
/* ================================================================
 *  UTF-8 aware helpers
 *  - utf8_decode : one code point + number of bytes consumed
 *  - cp_width    : terminal display width (1 / 2 / 0)
 *  - index helpers so every edit acts on whole characters
 * ================================================================ */
typedef struct { int lo, hi; } URange;

/* East-Asian Wide / Fullwidth code points → width 2 */
static const URange width2_ranges[] = {
    {0x1100, 0x115F}, {0x2329, 0x232A}, {0x2E80, 0x303E},
    {0x3041, 0x33FF}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF},
    {0xA000, 0xA4CF}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF},
    {0xFE10, 0xFE19}, {0xFE30, 0xFE6F}, {0xFF01, 0xFF60},
    {0xFFE0, 0xFFE6}, {0x1F300, 0x1F64F}, {0x1F900, 0x1F9FF},
    {0x20000, 0x2FFFD}, {0x30000, 0x3FFFD},
};
/* combining marks / zero-width → width 0 */
static const URange width0_ranges[] = {
    {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD},
    {0x0610, 0x061A}, {0x064B, 0x065F}, {0x1AB0, 0x1AFF},
    {0x1DC0, 0x1DFF}, {0x20D0, 0x20FF}, {0xFE00, 0xFE0F},
    {0xFE20, 0xFE2F}, {0x200B, 0x200F},
};

static int in_ranges(const URange *r, int n, int cp) {
    for (int i = 0; i < n; i++)
        if (cp >= r[i].lo && cp <= r[i].hi) return 1;
    return 0;
}

static int utf8_decode(const char *s, int *cp) {
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) { *cp = c; return 1; }
    int n, v;
    if      ((c & 0xE0) == 0xC0) { n = 2; v = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 3; v = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 4; v = c & 0x07; }
    else { *cp = c; return 1; }                 /* invalid byte */
    for (int i = 1; i < n; i++) {
        unsigned char cc = (unsigned char)s[i];
        if ((cc & 0xC0) != 0x80) { *cp = c; return 1; }   /* truncated */
        v = (v << 6) | (cc & 0x3F);
    }
    *cp = v;
    return n;
}

static int cp_width(int cp) {
    if (cp < 32) return 0;
    if (in_ranges(width0_ranges, (int)(sizeof(width0_ranges)/sizeof(URange)), cp))
        return 0;
    if (in_ranges(width2_ranges, (int)(sizeof(width2_ranges)/sizeof(URange)), cp))
        return 2;
    return 1;
}


static int regional(int c) { return c >= 0x1f1e6 && c <= 0x1f1ff; }

/* Consume common combining sequences, emoji modifiers, flag pairs and
 * joined emoji. Keep byte offsets separate from terminal columns. */
static int cluster(const char *s, int len, int pos, int *width) {
    int first;
    int i = pos + utf8_decode(s + pos, &first);
    *width = cp_width(first);
    int join = 0, pair = regional(first);
    while (i < len) {
        int c;
        int n = utf8_decode(s+i, &c);
        if (join || (pair && regional(c))) {
            *width = 2;
            pair = join = 0;
        } else if (c == 0x200d) join = 1;
        else if (c == 0xfe0f) *width = 2;
        else if (cp_width(c) && !(c >= 0x1f3fb && c <= 0x1f3ff)) break;
        i += n;
    }
    return i > len ? len : i;
}

int utf8_width(const char *s, int len) {
    int w = 0;
    for (int i = 0, cols; i < len; w += cols) i = cluster(s, len, i, &cols);
    return w;
}

int utf8_next_index(const char *s, int len, int pos) {
    int cols;
    return pos >= len ? len : cluster(s, len, pos, &cols);
}

int utf8_prev_index(const char *s, int pos) {
    int prev = 0;
    for (int i = 0; i < pos; i = utf8_next_index(s, pos, i)) prev = i;
    return prev;
}
