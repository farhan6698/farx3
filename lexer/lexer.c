/*
 * Farx - Lexer / tokenizer implementation.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "lexer.h"

/* ------------------------------------------------------------------ */
/* Keyword table — bilingual (English AND German).                     */
/*                                                                     */
/* Farx 2.0 is the first programming language where every keyword      */
/* exists in two languages: English and German. Both spellings are     */
/* accepted everywhere and can be mixed freely inside one file.        */
/*                                                                     */
/*     funk haupt() {          funk main() {                           */
/*         wenn x > 0 {            if x > 0 {                          */
/*             gib "ja"                return "yes"                    */
/*         } sonst {               } else {                            */
/*             gib "nein"              return "no"                     */
/*         }                       }                                   */
/*     }                       }                                       */
/*                                                                     */
/* ------------------------------------------------------------------ */
typedef struct { const char *word; TokenKind kind; } Keyword;

static const Keyword KEYWORDS[] = {
    /* declarations */
    {"fn", TK_FN}, {"funk", TK_FN}, {"funktion", TK_FN},
    {"let", TK_LET}, {"lass", TK_LET},
    {"const", TK_CONST}, {"fest", TK_CONST},
    {"private", TK_PRIVATE}, {"privat", TK_PRIVATE},
    /* control flow */
    {"if", TK_IF}, {"wenn", TK_IF},
    {"else", TK_ELSE}, {"sonst", TK_ELSE},
    {"while", TK_WHILE}, {"solange", TK_WHILE},
    {"for", TK_FOR}, {"fuer", TK_FOR},
    /* 'für' as raw UTF-8 bytes (f, ü, r) */
    {"f\303\274r", TK_FOR},
    {"in", TK_IN},
    {"loop", TK_LOOP}, {"dreh", TK_LOOP}, {"schleife", TK_LOOP},
    {"break", TK_BREAK}, {"abbruch", TK_BREAK},
    {"continue", TK_CONTINUE}, {"weiter", TK_CONTINUE},
    {"return", TK_RETURN}, {"gib", TK_RETURN}, {"gibzurueck", TK_RETURN},
    /* data types / decls */
    {"match", TK_MATCH}, {"muster", TK_MATCH},
    {"struct", TK_STRUCT}, {"struktur", TK_STRUCT},
    {"class", TK_CLASS}, {"klasse", TK_CLASS},
    {"extends", TK_EXTENDS}, {"erbt", TK_EXTENDS},
    {"new", TK_NEW}, {"neu", TK_NEW},
    {"self", TK_SELF}, {"selbst", TK_SELF},
    {"super", TK_SUPER}, {"ober", TK_SUPER},
    /* modules */
    {"import", TK_IMPORT}, {"nutze", TK_IMPORT}, {"importiere", TK_IMPORT},
    {"from", TK_FROM}, {"von", TK_FROM},
    {"as", TK_AS}, {"als", TK_AS},
    {"is", TK_IS}, {"ist", TK_IS},
    /* concurrency */
    {"async", TK_ASYNC}, {"asynch", TK_ASYNC},
    {"await", TK_AWAIT}, {"warte", TK_AWAIT},
    {"spawn", TK_SPAWN}, {"starte", TK_SPAWN},
    /* errors */
    {"throw", TK_THROW}, {"wirf", TK_THROW},
    {"try", TK_TRY}, {"versuch", TK_TRY},
    {"catch", TK_CATCH}, {"fang", TK_CATCH},
    {"finally", TK_FINALLY}, {"schluss", TK_FINALLY},
    /* literals & logic */
    {"true", TK_TRUE}, {"wahr", TK_TRUE},
    {"false", TK_FALSE}, {"falsch", TK_FALSE},
    {"nil", TK_NIL}, {"nichts", TK_NIL},
    {"and", TK_AND}, {"und", TK_AND},
    {"or", TK_OR}, {"oder", TK_OR},
    {"not", TK_NOT}, {"nicht", TK_NOT},
    /* Farx 3.0 word blocks — every block opens with a real word and
       closes with fertig/done. No braces required, no indentation rules. */
    {"fertig", TK_DONE}, {"done", TK_DONE},
    {"dann", TK_THEN}, {"then", TK_THEN},
    {"mach", TK_DO}, {"do", TK_DO},
    {"mal", TK_TIMES}, {"times", TK_TIMES},
    {"wiederhole", TK_REPEAT}, {"repeat", TK_REPEAT},
    {"bis", TK_TO}, {"to", TK_TO}, {"auf", TK_TO},
    {"schritt", TK_STEP}, {"step", TK_STEP},
    {"mit", TK_WITH}, {"with", TK_WITH},
    {"setze", TK_SET}, {"set", TK_SET},
    {"waehle", TK_CHOOSE}, {"w\303\244hle", TK_CHOOSE}, {"choose", TK_CHOOSE},
    {"fall", TK_CASE}, {"case", TK_CASE},
    {"verbinde", TK_LINK}, {"link", TK_LINK},
    {"sende", TK_EMIT}, {"send", TK_EMIT},
    {"trenne", TK_UNLINK}, {"unlink", TK_UNLINK},
    {NULL, TK_EOF}
};

/* Alias for the UTF-8 'für' keyword: the table above stores it with
   octal escapes, so strlen works. Keywords are matched bytewise. */

static bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           (unsigned char)c >= 0x80; /* UTF-8 letters: für, größe, schön */
}
static bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* ------------------------------------------------------------------ */
/* Lexer state.                                                        */
/* ------------------------------------------------------------------ */
typedef struct {
    const char *src;
    size_t pos, len;
    int line, col;
    const char *file;
    TokenArray *out;
    Errors *errs;
    Arena *arena;
} Lexer;

static void push_tok(Lexer *lx, TokenKind kind, const char *start, int len,
                     int line, int col) {
    Token t;
    memset(&t, 0, sizeof(t));
    t.kind = kind;
    t.start = start;
    t.len = len;
    t.line = line;
    t.col = col;
    da_push(lx->out, t);
}

static void lex_error(Lexer *lx, int line, int col, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb); sb_vprintf(&sb, fmt, ap); va_end(ap);
    err_add(lx->errs, lx->file, line, col, "%s", sb.data ? sb.data : "");
    sb_free(&sb);
}

static char peek(Lexer *lx)  { return lx->pos < lx->len ? lx->src[lx->pos] : '\0'; }
static char peek2(Lexer *lx) { return lx->pos + 1 < lx->len ? lx->src[lx->pos + 1] : '\0'; }

static void advance(Lexer *lx) {
    if (lx->pos >= lx->len) return;
    if (lx->src[lx->pos] == '\n') { lx->line++; lx->col = 1; }
    else lx->col++;
    lx->pos++;
}

static void skip_ws_comments(Lexer *lx) {
    for (;;) {
        char c = peek(lx);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { advance(lx); continue; }
        if (c == '/' && peek2(lx) == '/') {
            while (peek(lx) != '\n' && peek(lx) != '\0') advance(lx);
            continue;
        }
        if (c == '/' && peek2(lx) == '*') {
            int sl = lx->line, sc = lx->col;
            advance(lx); advance(lx);
            bool closed = false;
            while (peek(lx) != '\0') {
                if (peek(lx) == '*' && peek2(lx) == '/') { advance(lx); advance(lx); closed = true; break; }
                advance(lx);
            }
            if (!closed) lex_error(lx, sl, sc, "unterminated block comment");
            continue;
        }
        break;
    }
}

static void lex_number(Lexer *lx) {
    const char *start = lx->src + lx->pos;
    int sl = lx->line, sc = lx->col;
    bool is_float = false;

    if (peek(lx) == '0' && (peek2(lx) == 'x' || peek2(lx) == 'X')) {
        advance(lx); advance(lx);
        const char *ds = lx->src + lx->pos;
        while (is_digit(peek(lx)) || (peek(lx) >= 'a' && peek(lx) <= 'f') ||
               (peek(lx) >= 'A' && peek(lx) <= 'F')) advance(lx);
        size_t n = (size_t)(lx->src + lx->pos - ds);
        if (n == 0) { lex_error(lx, sl, sc, "invalid hexadecimal literal"); push_tok(lx, TK_ERR, start, 1, sl, sc); return; }
        i64 v = 0;
        for (size_t i = 0; i < n; i++) {
            char c = ds[i];
            int d = (c >= '0' && c <= '9') ? c - '0' : (c | 32) - 'a' + 10;
            v = v * 16 + d;
        }
        push_tok(lx, TK_INT, start, (int)(lx->src + lx->pos - start), sl, sc);
        lx->out->items[lx->out->len - 1].int_val = v;
        return;
    }

    while (is_digit(peek(lx))) advance(lx);
    /* '.' only belongs to the number when followed by a digit, so that
       `1..5` lexes as INT(1) DOTDOT INT(5). */
    if (peek(lx) == '.' && is_digit(peek2(lx))) {
        is_float = true;
        advance(lx);
        while (is_digit(peek(lx))) advance(lx);
    }
    if ((peek(lx) == 'e' || peek(lx) == 'E') &&
        (is_digit(peek2(lx)) || ((peek2(lx) == '+' || peek2(lx) == '-') &&
                                 peek2(lx) != '\0' && is_digit(lx->src[lx->pos + 2])))) {
        is_float = true;
        advance(lx);
        if (peek(lx) == '+' || peek(lx) == '-') advance(lx);
        while (is_digit(peek(lx))) advance(lx);
    }
    int len = (int)(lx->src + lx->pos - start);
    push_tok(lx, is_float ? TK_FLOAT : TK_INT, start, len, sl, sc);
    Token *t = &lx->out->items[lx->out->len - 1];
    char tmp[64];
    if (len > 63) len = 63;
    memcpy(tmp, start, (size_t)len);
    tmp[len] = 0;
    if (is_float) t->float_val = strtod(tmp, NULL);
    else t->int_val = strtoll(tmp, NULL, 10);
}

static void lex_ident(Lexer *lx) {
    const char *start = lx->src + lx->pos;
    int sl = lx->line, sc = lx->col;
    while (is_ident_char(peek(lx))) advance(lx);
    int len = (int)(lx->src + lx->pos - start);

    for (const Keyword *k = KEYWORDS; k->word; k++) {
        if ((int)strlen(k->word) == len && memcmp(start, k->word, (size_t)len) == 0) {
            push_tok(lx, k->kind, start, len, sl, sc);
            return;
        }
    }
    push_tok(lx, TK_IDENT, start, len, sl, sc);
}

/* ------------------------------------------------------------------ */
/* Kurzform (abbreviation): every word longer than 7 letters may be    */
/* written with its first 3 letters. Examples:                         */
/*     wiederhole -> wie     funktion -> fun     verbinde -> ver       */
/*     betrag_zahl -> bet    wiederhole -> wie                        */
/* The resolver runs after tokenization so it sees user definitions    */
/* too. A 3-letter name declared by the user (lass x, fn f, params)    */
/* always wins. Ambiguous prefixes stay untouched (the parser reports  */
/* a clear error instead of guessing).                                */
/* ------------------------------------------------------------------ */
typedef struct { char prefix[4]; const char *full; int len; int kind; } AbbrEnt;
typedef struct { AbbrEnt *items; int len, cap; } AbbrTab;

static int letters_of(const char *s, int n) {
    int cnt = 0;
    for (int i = 0; i < n; i++)
        if (s[i] != '_') cnt++; /* UTF-8 bytes count as one each: good enough */
    return cnt;
}

/* every short name (<= 7 letters) that exists as keyword, builtin or
   module function: a 3-letter token equal to one of them is NEVER an
   abbreviation (protects e.g. the builtin str from struktur -> str) */
static char g_short[1024][16];
static int g_short_n = 0;

static void short_name_add(const char *s) {
    size_t sl = s ? strlen(s) : 0;
    if (sl >= 1 && sl <= 7 && g_short_n < 1024) {
        for (int i = 0; i < g_short_n; i++)
            if (strcmp(g_short[i], s) == 0) return;
        snprintf(g_short[g_short_n], 16, "%s", s);
        g_short_n++;
    }
}

static bool short_name_hit(const char pfx[3]) {
    for (int i = 0; i < g_short_n; i++)
        if (g_short[i][0] == pfx[0] && g_short[i][1] == pfx[1] && g_short[i][2] == pfx[2] &&
            g_short[i][3] == 0) return true;
    return false;
}

static void abbr_add(AbbrTab *tab, const char *full, int len, int kind) {
    if (letters_of(full, len) <= 7 || len < 3) return;
    char pfx[4] = {0, 0, 0, 0};
    int pl = 0;
    for (int i = 0; i < len && pl < 3; i++) {
        if (full[i] == '_') continue;
        pfx[pl++] = full[i];
    }
    if (pl < 3) return;
    if (short_name_hit(pfx)) return; /* a short real name owns this token */
    int clash = -1;
    for (int i = 0; i < tab->len; i++)
        if (memcmp(tab->items[i].prefix, pfx, 3) == 0) { clash = i; break; }
    if (clash >= 0) {
        if (tab->items[clash].full && tab->items[clash].kind == kind &&
            tab->items[clash].len == len &&
            memcmp(tab->items[clash].full, full, (size_t)len) == 0) return; /* same entry */
        tab->items[clash].full = NULL; /* ambiguous prefix: disable it */
        return;
    }
    if (tab->len >= tab->cap) {
        tab->cap = tab->cap ? tab->cap * 2 : 32;
        tab->items = xrealloc(tab->items, (size_t)tab->cap * sizeof(AbbrEnt));
    }
    AbbrEnt *e = &tab->items[tab->len++];
    memcpy(e->prefix, pfx, 3);
    e->full = full;
    e->len = len;
    e->kind = kind;
}

/* the abbreviation table: static part seeded once (keywords + builtin
   names), dynamic part rebuilt for every file (user words) */
static AbbrTab g_abbr = {0};
static int g_abbr_static = 0;
static bool g_abbr_seeded = false;

/* provided by runtime/natives.c: every builtin + module function name */
extern const char *const *natives_all_names(void);

static void abbr_seed(void) {
    if (g_abbr_seeded) return;
    g_abbr_seeded = true;
    for (const Keyword *k = KEYWORDS; k->word; k++)
        short_name_add(k->word);
    const char *const *names = natives_all_names();
    if (names)
        for (int i = 0; names[i]; i++)
            short_name_add(names[i]);
    for (const Keyword *k = KEYWORDS; k->word; k++)
        abbr_add(&g_abbr, k->word, (int)strlen(k->word), (int)k->kind);
    if (names)
        for (int i = 0; names[i]; i++)
            abbr_add(&g_abbr, names[i], (int)strlen(names[i]), -1); /* -1 = identifier */
    g_abbr_static = g_abbr.len;
}

/* rebuild the dynamic (per-file) part and resolve 3-letter tokens */
static void lx_apply_abbreviations(TokenArray *ta, const char *source) {
    (void)source;
    abbr_seed();
    g_abbr.len = g_abbr_static; /* drop user words from earlier files */

    /* collect long words used in this file (definitions of the user) */
    for (int i = 0; i < ta->len; i++) {
        const Token *t = &ta->items[i];
        if (t->kind == TK_IDENT && t->len > 7)
            abbr_add(&g_abbr, t->start, t->len, -1);
    }

    /* a user-declared 3-letter name always wins */
    for (int i = 0; i < ta->len; i++) {
        const Token *t = &ta->items[i];
        if (t->kind != TK_LET && t->kind != TK_CONST && t->kind != TK_FN &&
            t->kind != TK_WITH && t->kind != TK_FOR && t->kind != TK_CATCH)
            continue;
        const Token *nx = &ta->items[i + 1 < ta->len ? i + 1 : i];
        if (nx->kind != TK_IDENT || nx->len != 3) continue;
        char nm[4] = {0};
        memcpy(nm, nx->start, 3);
        for (int j = 0; j < g_abbr.len; j++)
            if (memcmp(g_abbr.items[j].prefix, nm, 3) == 0)
                g_abbr.items[j].full = NULL; /* user shadow: disable */
    }
    for (int i = 0; i < ta->len; i++) {
        Token *t = &ta->items[i];
        if (t->kind != TK_IDENT || t->len != 3) continue;
        char nm[4] = {0};
        memcpy(nm, t->start, 3);
        for (int j = 0; j < g_abbr.len; j++) {
            AbbrEnt *e = &g_abbr.items[j];
            if (!e->full) continue;
            if (memcmp(e->prefix, nm, 3) != 0) continue;
            if (e->kind == -1) {
                /* identifier: point the token at the full word text */
                t->start = e->full;
                t->len = e->len;
            } else {
                t->kind = (TokenKind)e->kind;
            }
            break;
        }
    }
}

static void lex_string(Lexer *lx) {
    const char *content = lx->src + lx->pos + 1; /* after opening quote */
    int sl = lx->line, sc = lx->col;
    advance(lx); /* opening quote */
    while (peek(lx) != '"' && peek(lx) != '\0') {
        /* interpolation hole: skip balanced braces incl. nested strings.
           A '{' directly followed by '"' is a literal brace (e.g. the
           string "{"), not a hole — the hole body must start with an
           expression, not a quote. '{' followed by '{' is an escaped
           brace. */
        if (peek(lx) == '{' && peek2(lx) != '{' && peek2(lx) != '"') {
            advance(lx); /* consume '{' */
            int depth = 1;
            while (depth > 0 && peek(lx) != '\0') {
                char d = peek(lx);
                if (d == '\\') { advance(lx); if (peek(lx) != '\0') advance(lx); continue; }
                if (d == '"') {
                    advance(lx);
                    while (peek(lx) != '"' && peek(lx) != '\0') {
                        if (peek(lx) == '\\') { advance(lx); if (peek(lx) != '\0') advance(lx); }
                        else advance(lx);
                    }
                    if (peek(lx) == '"') advance(lx);
                    continue;
                }
                if (d == '{') depth++;
                else if (d == '}') depth--;
                advance(lx);
            }
            continue;
        }
        if (peek(lx) == '\\') { advance(lx); if (peek(lx) != '\0') advance(lx); }
        else advance(lx);
    }
    if (peek(lx) != '"') { lex_error(lx, sl, sc, "unterminated string literal"); push_tok(lx, TK_ERR, content, 1, sl, sc); return; }
    int len = (int)(lx->src + lx->pos - content);
    advance(lx); /* closing quote */
    push_tok(lx, TK_STRING, content, len, sl, sc);
}

#define PAIR2(kind, c1, c2)                                                     \
    do {                                                                        \
        if (peek(lx) == c1 && peek2(lx) == c2) {                                \
            int sl = lx->line, sc = lx->col; const char *st = lx->src + lx->pos; \
            advance(lx); advance(lx); push_tok(lx, kind, st, 2, sl, sc); return; \
        }                                                                       \
    } while (0)

#define TRIO(kind, c1, c2, c3)                                                  \
    do {                                                                        \
        if (peek(lx) == c1 && peek2(lx) == c2 && lx->pos + 2 < lx->len &&       \
            lx->src[lx->pos + 2] == c3) {                                       \
            int sl = lx->line, sc = lx->col; const char *st = lx->src + lx->pos; \
            advance(lx); advance(lx); advance(lx);                              \
            push_tok(lx, kind, st, 3, sl, sc); return;                          \
        }                                                                       \
    } while (0)

static void lex_symbol(Lexer *lx) {
    int sl = lx->line, sc = lx->col;
    const char *st = lx->src + lx->pos;
    char c = peek(lx);

    TRIO(TK_DOTDOTEQ, '.', '.', '=');
    PAIR2(TK_DOTDOT, '.', '.');
    PAIR2(TK_FATARROW, '=', '>');
    PAIR2(TK_EQ, '=', '=');
    PAIR2(TK_NEQ, '!', '=');
    PAIR2(TK_LTE, '<', '=');
    PAIR2(TK_GTE, '>', '=');
    PAIR2(TK_ANDAND, '&', '&');
    PAIR2(TK_OROR, '|', '|');
    PAIR2(TK_SHL, '<', '<');
    PAIR2(TK_SHR, '>', '>');
    PAIR2(TK_PLUSEQ, '+', '=');
    PAIR2(TK_MINUSEQ, '-', '=');
    PAIR2(TK_STAREQ, '*', '=');
    PAIR2(TK_SLASHEQ, '/', '=');
    PAIR2(TK_PERCENTEQ, '%', '=');
    PAIR2(TK_AMPEQ, '&', '=');
    PAIR2(TK_PIPEEQ, '|', '=');
    PAIR2(TK_CARETEQ, '^', '=');
    PAIR2(TK_POW, '*', '*');
    PAIR2(TK_ARROW, '-', '>');

    advance(lx);
    switch (c) {
    case '+': push_tok(lx, TK_PLUS, st, 1, sl, sc); return;
    case '-': push_tok(lx, TK_MINUS, st, 1, sl, sc); return;
    case '*': push_tok(lx, TK_STAR, st, 1, sl, sc); return;
    case '/': push_tok(lx, TK_SLASH, st, 1, sl, sc); return;
    case '%': push_tok(lx, TK_PERCENT, st, 1, sl, sc); return;
    case '=': push_tok(lx, TK_ASSIGN, st, 1, sl, sc); return;
    case '<': push_tok(lx, TK_LT, st, 1, sl, sc); return;
    case '>': push_tok(lx, TK_GT, st, 1, sl, sc); return;
    case '!': push_tok(lx, TK_BANG, st, 1, sl, sc); return;
    case '&': push_tok(lx, TK_AMP, st, 1, sl, sc); return;
    case '|': push_tok(lx, TK_PIPE, st, 1, sl, sc); return;
    case '^': push_tok(lx, TK_CARET, st, 1, sl, sc); return;
    case '~': push_tok(lx, TK_TILDE, st, 1, sl, sc); return;
    case '.': push_tok(lx, TK_DOT, st, 1, sl, sc); return;
    case ',': push_tok(lx, TK_COMMA, st, 1, sl, sc); return;
    case ':': push_tok(lx, TK_COLON, st, 1, sl, sc); return;
    case ';': push_tok(lx, TK_SEMI, st, 1, sl, sc); return;
    case '(': push_tok(lx, TK_LPAREN, st, 1, sl, sc); return;
    case ')': push_tok(lx, TK_RPAREN, st, 1, sl, sc); return;
    case '[': push_tok(lx, TK_LBRACKET, st, 1, sl, sc); return;
    case ']': push_tok(lx, TK_RBRACKET, st, 1, sl, sc); return;
    case '{': push_tok(lx, TK_LBRACE, st, 1, sl, sc); return;
    case '}': push_tok(lx, TK_RBRACE, st, 1, sl, sc); return;
    default:
        lex_error(lx, sl, sc, "unexpected character '%c' (0x%02x)", (unsigned char)c, (unsigned char)c);
        push_tok(lx, TK_ERR, st, 1, sl, sc);
    }
}

bool lx_tokenize(const char *source, const char *file, Arena *arena,
                 TokenArray *out, Errors *errs) {
    (void)arena;
    Lexer lx;
    lx.src = source;
    lx.len = strlen(source);
    lx.pos = 0;
    lx.line = 1;
    lx.col = 1;
    lx.file = file;
    lx.out = out;
    lx.errs = errs;
    lx.arena = arena;
    out->items = NULL; out->len = 0; out->cap = 0;

    while (peek(&lx) != '\0') {
        skip_ws_comments(&lx);
        if (peek(&lx) == '\0') break;
        char c = peek(&lx);
        int sl = lx.line, sc = lx.col;

        /* the section marker 2d / 2D (also: the gfx module alias) */
        if (c == '2' && (peek2(&lx) == 'd' || peek2(&lx) == 'D') &&
            !(lx.pos + 2 < lx.len && is_ident_char(lx.src[lx.pos + 2]))) {
            push_tok(&lx, TK_IDENT, lx.src + lx.pos, 2, sl, sc);
            advance(&lx); advance(&lx);
            continue;
        }
        if (is_digit(c)) { lex_number(&lx); continue; }
        if (is_ident_start(c)) { lex_ident(&lx); continue; }
        if (c == '"') { lex_string(&lx); continue; }

        /* compound-assign operators need special care for <<= / >>= */
        if (c == '<' && peek2(&lx) == '<' && lx.pos + 2 < lx.len && lx.src[lx.pos + 2] == '=') {
            advance(&lx); advance(&lx); advance(&lx);
            push_tok(&lx, TK_SHLEQ, lx.src + lx.pos - 3, 3, sl, sc);
            continue;
        }
        if (c == '>' && peek2(&lx) == '>' && lx.pos + 2 < lx.len && lx.src[lx.pos + 2] == '=') {
            advance(&lx); advance(&lx); advance(&lx);
            push_tok(&lx, TK_SHREQ, lx.src + lx.pos - 3, 3, sl, sc);
            continue;
        }
        lex_symbol(&lx);
    }

    Token eof;
    memset(&eof, 0, sizeof(eof));
    eof.kind = TK_EOF;
    eof.start = source + lx.len;
    eof.line = lx.line;
    eof.col = lx.col;
    da_push(out, eof);
    lx_apply_abbreviations(out, source);
    return errs->len == 0;
}

const char *lx_token_name(TokenKind k) {
    switch (k) {
    case TK_EOF: return "end of file";
    case TK_ERR: return "error";
    case TK_IDENT: return "identifier";
    case TK_INT: return "integer";
    case TK_FLOAT: return "float";
    case TK_STRING: return "string";
    case TK_FN: return "'fn'";
    case TK_LET: return "'let'";
    case TK_CONST: return "'const'";
    case TK_IF: return "'if'";
    case TK_ELSE: return "'else'";
    case TK_WHILE: return "'while'";
    case TK_FOR: return "'for'";
    case TK_IN: return "'in'";
    case TK_LOOP: return "'loop'";
    case TK_BREAK: return "'break'";
    case TK_CONTINUE: return "'continue'";
    case TK_RETURN: return "'return'";
    case TK_MATCH: return "'match'";
    case TK_STRUCT: return "'struct'";
    case TK_CLASS: return "'class'";
    case TK_EXTENDS: return "'extends'";
    case TK_NEW: return "'new'";
    case TK_SELF: return "'self'";
    case TK_SUPER: return "'super'";
    case TK_IMPORT: return "'import'";
    case TK_FROM: return "'from'";
    case TK_AS: return "'as'";
    case TK_IS: return "'is'";
    case TK_ASYNC: return "'async'";
    case TK_AWAIT: return "'await'";
    case TK_SPAWN: return "'spawn'";
    case TK_THROW: return "'throw'";
    case TK_TRY: return "'try'";
    case TK_CATCH: return "'catch'";
    case TK_FINALLY: return "'finally'";
    case TK_PRIVATE: return "'private'";
    case TK_TRUE: return "'true'";
    case TK_FALSE: return "'false'";
    case TK_NIL: return "'nil'";
    case TK_AND: return "'and'";
    case TK_OR: return "'or'";
    case TK_NOT: return "'not'";
    case TK_PLUS: return "'+'";
    case TK_MINUS: return "'-'";
    case TK_STAR: return "'*'";
    case TK_SLASH: return "'/'";
    case TK_PERCENT: return "'%'";
    case TK_POW: return "'**'";
    case TK_ASSIGN: return "'='";
    case TK_EQ: return "'=='";
    case TK_NEQ: return "'!='";
    case TK_LT: return "'<'";
    case TK_GT: return "'>'";
    case TK_LTE: return "'<='";
    case TK_GTE: return "'>='";
    case TK_ANDAND: return "'&&'";
    case TK_OROR: return "'||'";
    case TK_BANG: return "'!'";
    case TK_AMP: return "'&'";
    case TK_PIPE: return "'|'";
    case TK_CARET: return "'^'";
    case TK_TILDE: return "'~'";
    case TK_SHL: return "'<<'";
    case TK_SHR: return "'>>'";
    case TK_PLUSEQ: return "'+='";
    case TK_MINUSEQ: return "'-='";
    case TK_STAREQ: return "'*='";
    case TK_SLASHEQ: return "/='";
    case TK_PERCENTEQ: return "'%='";
    case TK_AMPEQ: return "'&='";
    case TK_PIPEEQ: return "'|='";
    case TK_CARETEQ: return "'^='";
    case TK_SHLEQ: return "'<<='";
    case TK_SHREQ: return "'>>='";
    case TK_ARROW: return "'->'";
    case TK_FATARROW: return "'=>'";
    case TK_DOTDOT: return "'..'";
    case TK_DOTDOTEQ: return "'..='";
    case TK_DOT: return "'.'";
    case TK_COMMA: return "','";
    case TK_COLON: return "':'";
    case TK_SEMI: return "';'";
    case TK_LPAREN: return "'('";
    case TK_RPAREN: return "')'";
    case TK_LBRACKET: return "'['";
    case TK_RBRACKET: return "']'";
    case TK_LBRACE: return "'{'";
    case TK_RBRACE: return "'}'";
    case TK_DONE: return "'fertig'";
    case TK_THEN: return "'dann'";
    case TK_DO: return "'mach'";
    case TK_TIMES: return "'mal'";
    case TK_REPEAT: return "'wiederhole'";
    case TK_TO: return "'bis'";
    case TK_STEP: return "'schritt'";
    case TK_WITH: return "'mit'";
    case TK_SET: return "'setze'";
    case TK_CHOOSE: return "'waehle'";
    case TK_CASE: return "'fall'";
    case TK_LINK: return "'verbinde'";
    case TK_EMIT: return "'sende'";
    case TK_UNLINK: return "'trenne'";
    }
    return "?";
}

static void tok_value_str(const Token *t, char *buf, size_t bufsz) {
    switch (t->kind) {
    case TK_IDENT: case TK_STRING: {
        size_t n = (size_t)t->len < bufsz - 1 ? (size_t)t->len : bufsz - 1;
        memcpy(buf, t->start, n);
        buf[n] = 0;
        break;
    }
    case TK_INT: snprintf(buf, bufsz, "%lld", (long long)t->int_val); break;
    case TK_FLOAT: snprintf(buf, bufsz, "%g", t->float_val); break;
    default: snprintf(buf, bufsz, "%s", lx_token_name(t->kind)); break;
    }
}

void lx_dump_tokens(const TokenArray *ta, FILE *out) {
    char buf[128];
    for (int i = 0; i < ta->len; i++) {
        const Token *t = &ta->items[i];
        tok_value_str(t, buf, sizeof(buf));
        fprintf(out, "%4d:%-3d  %-12s %s\n", t->line, t->col, lx_token_name(t->kind), buf);
    }
}
