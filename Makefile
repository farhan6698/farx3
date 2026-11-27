# Farx - Makefile (gcc/clang, no external dependencies)
CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I. -Iinclude
LDFLAGS ?= -lm

CORE_SRCS = \
	lexer/lexer.c \
	ast/ast.c \
	parser/parser.c \
	parser/parser_expr.c \
	semantic/semantic.c \
	semantic/semantic_rest.c \
	semantic/types.c \
	ir/ir.c \
	ir/ir_opt.c \
	codegen/codegen.c \
	compiler/bytecode.c \
	compiler/stdlib_embed.c \
	compiler/pipeline.c \
	runtime/value.c \
	runtime/vm.c \
	runtime/natives.c \
	runtime/net.c \
	tools/tools.c

FARX_SRCS = $(CORE_SRCS) main.c

all: farx

farx: $(FARX_SRCS) include/farx.h
	$(CC) $(CFLAGS) -o $@ $(FARX_SRCS) $(LDFLAGS)

embed:
	python3 scripts/embed_stdlib.py

test: farx
	./tests/scripts/run_tests.sh

bench: farx
	./tests/scripts/run_benchmarks.sh

clean:
	rm -f farx *.o

install: farx
	install -d $(DESTDIR)/usr/local/bin
	install -m 0755 farx $(DESTDIR)/usr/local/bin/farx

.PHONY: all embed test bench clean install
