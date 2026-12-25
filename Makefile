# Builds build/uim. Needs a C compiler and make; use `make -j8`, as the
# grammars are large.
#
#   make            build/uim
#   make check      also runs the tests (needs python3)
#   make generate   writes src/*.g.c again, after a change of the queries in
#                   third_party, of config/color.json5 or of tool/ (needs
#                   python3)
#   make clean

CC ?= cc
OPT ?= -O2
BUILD := build/obj
BIN := build/uim

FEATURES := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
TREE_SITTER := third_party/tree-sitter/lib
QUICKJS := third_party/quickjs

SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:src/%.c=$(BUILD)/%.o)
OBJS += $(BUILD)/tree-sitter.o
OBJS += $(BUILD)/quickjs-libregexp.o $(BUILD)/quickjs-libunicode.o \
  $(BUILD)/quickjs-cutils.o

# Name and source directory of each grammar. Must match src/languages.c.
GRAMMARS := \
  bash=third_party/tree-sitter-bash/src \
  c=third_party/tree-sitter-c/src \
  cpp=third_party/tree-sitter-cpp/src \
  crystal=third_party/tree-sitter-crystal/src \
  css=third_party/tree-sitter-css/src \
  dart=third_party/tree-sitter-dart/src \
  dockerfile=third_party/tree-sitter-dockerfile/src \
  elixir=third_party/tree-sitter-elixir/src \
  erlang=third_party/tree-sitter-erlang/src \
  groovy=third_party/tree-sitter-groovy/src \
  hcl=third_party/tree-sitter-hcl/src \
  html=third_party/tree-sitter-html/src \
  ini=third_party/tree-sitter-ini/src \
  java=third_party/tree-sitter-java/src \
  javascript=third_party/tree-sitter-javascript/src \
  json=third_party/tree-sitter-json/src \
  json5=third_party/tree-sitter-json5/src \
  kotlin=third_party/tree-sitter-kotlin/src \
  make=third_party/tree-sitter-make/src \
  nginx=third_party/tree-sitter-nginx/src \
  properties=third_party/tree-sitter-properties/src \
  ruby=third_party/tree-sitter-ruby/src \
  ssh_config=third_party/tree-sitter-ssh-config/src \
  swift=third_party/tree-sitter-swift/src \
  toml=third_party/tree-sitter-toml/src \
  tsx=third_party/tree-sitter-typescript/tsx/src \
  typescript=third_party/tree-sitter-typescript/typescript/src \
  xml=third_party/tree-sitter-xml/xml/src \
  yaml=third_party/tree-sitter-yaml/src

all: $(BIN)

# $(1): name, $(2): directory. A grammar is parser.c and, for some,
# scanner.c.
define grammar
OBJS += $(BUILD)/grammar-$(1)-parser.o
$(BUILD)/grammar-$(1)-parser.o: $(2)/parser.c
	@mkdir -p $$(@D)
	$$(CC) -std=c11 $$(OPT) -w -I$(2) -c $$< -o $$@
ifneq ($$(wildcard $(2)/scanner.c),)
OBJS += $(BUILD)/grammar-$(1)-scanner.o
$(BUILD)/grammar-$(1)-scanner.o: $(2)/scanner.c
	@mkdir -p $$(@D)
	$$(CC) -std=c11 $$(OPT) -w -I$(2) -c $$< -o $$@
endif
endef
$(foreach g,$(GRAMMARS),$(eval $(call grammar,$(word 1,$(subst =, ,$(g))),$(word 2,$(subst =, ,$(g))))))

$(BIN): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(BUILD)/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) -std=c11 $(OPT) -Wall -Wextra $(FEATURES) -MMD -MP \
	  -I$(TREE_SITTER)/include -I$(QUICKJS) $(CFLAGS) -c $< -o $@

$(BUILD)/tree-sitter.o: $(TREE_SITTER)/src/lib.c
	@mkdir -p $(@D)
	$(CC) -std=c11 $(OPT) -w -D_POSIX_C_SOURCE=200112L -D_DEFAULT_SOURCE \
	  -D_DARWIN_C_SOURCE -I$(TREE_SITTER)/include -I$(TREE_SITTER)/src \
	  -c $< -o $@

$(BUILD)/quickjs-%.o: $(QUICKJS)/%.c
	@mkdir -p $(@D)
	$(CC) -std=gnu11 $(OPT) -w -D_GNU_SOURCE -c $< -o $@

generate:
	python3 tool/gen_queries.py
	python3 tool/gen_colors.py
	python3 tool/gen_cp932.py

check: $(BIN)
	python3 test/run.py $(BIN)

clean:
	rm -rf $(BUILD) $(BIN)

.PHONY: all generate check clean

-include $(OBJS:.o=.d)
