/* Temporary smoke-test driver for the Farx front end (dev only). */
#include "include/farx.h"
#include "lexer/lexer.h"
#include "ast/ast.h"
#include "parser/parser.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: smoke <file.fx>\n"); return 1; }
    size_t len;
    char *src = read_file_or_null(argv[1], &len);
    if (!src) { fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }

    Arena a; arena_init(&a);
    Errors errs; memset(&errs, 0, sizeof(errs));

    TokenArray ta;
    bool ok = lx_tokenize(src, argv[1], &a, &ta, &errs);
    if (!ok) {
        errors_print(&errs);
        fprintf(stderr, "lex failed\n");
        return 1;
    }

    Program *prog = ps_parse(&ta, argv[1], &a, &errs);
    if (errs.len) {
        errors_print(&errs);
        fprintf(stderr, "parse failed with %d error(s)\n", errs.len);
        return 1;
    }
    ast_dump(prog, stdout);
    printf("-- parse ok, %d top-level items --\n", prog->count);
    return 0;
}
