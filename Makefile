# OOFS: liboofs, the host block devices, mkfs.oofs, fsck.oofs and the unit tests.
#
#   make            both builds: build/rel (-Os, the sizes) and build/san (address and undefined sanitizers)
#   make test       the unit tests and the tool tests, on both builds
#   make size       the library's object sizes (-Os)
#   make clean
#
# A plain Makefile: a C library, two tools and a test binary need nothing CMake adds.

CC      ?= cc
WARN    := -std=c99 -Wall -Wextra -Werror -pedantic
INC     := -Iinclude -Ihost -Ilib
VARIANT ?= rel

ifeq ($(VARIANT),san)
STACK   :=
OPT     := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
LDOPT   := -fsanitize=address,undefined
else
STACK   := -Wstack-usage=256
OPT     := -Os
LDOPT   :=
endif

B        := build/$(VARIANT)
LIB_SRC  := $(wildcard lib/*.c)
HOST_SRC := $(wildcard host/*.c)
LIB_OBJ  := $(LIB_SRC:%.c=$(B)/%.o)
HOST_OBJ := $(HOST_SRC:%.c=$(B)/%.o)
HDRS     := $(wildcard include/*.h host/*.h lib/*.h)
TESTS    := unit btree files model fuzz golden
BINS     := $(B)/mkfs.oofs $(B)/fsck.oofs $(TESTS:%=$(B)/%)

.PHONY: all bins test size clean
all:
	$(MAKE) --no-print-directory VARIANT=rel bins
	$(MAKE) --no-print-directory VARIANT=san bins

bins: $(BINS)

# The library's rule of a small stack, held: no function's frame over 256 bytes (gcc's measure, -Os).
$(B)/lib/%.o: lib/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(STACK) $(OPT) $(INC) -c $< -o $@

$(B)/%.o: %.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(OPT) $(INC) -c $< -o $@

$(B)/liboofs.a: $(LIB_OBJ)
	rm -f $@
	ar rcs $@ $^

$(B)/libhost.a: $(HOST_OBJ)
	rm -f $@
	ar rcs $@ $^

$(B)/mkfs.oofs: $(B)/cmd/mkfs.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

$(B)/fsck.oofs: $(B)/cmd/fsck.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

$(TESTS:%=$(B)/%): $(B)/%: $(B)/tests/%.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

test: all
	build/rel/unit
	build/san/unit
	build/rel/btree
	build/san/btree
	build/rel/files
	build/san/files
	build/san/model -r 2 -n 3000
	build/san/fuzz -i 3000
	python3 -I tests/test_tools.py --bin build/rel
	python3 -I tests/test_tools.py --bin build/san

size:
	$(MAKE) --no-print-directory VARIANT=rel bins
	size $(sort $(wildcard build/rel/lib/*.o))

clean:
	rm -rf build
