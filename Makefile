# OOFS: liboofs, the host block devices, mkfs.oofs, fsck.oofs, oofs, oofs-fuse and the unit tests.
#
#   make            both builds: build/rel (-Os, the sizes) and build/san (address and undefined sanitizers):
#                   liboofs, mkfs.oofs, fsck.oofs, oofs and the tests
#   make test       the unit tests and the tool tests, on both builds
#   make size       the library's object sizes (-Os)
#   make fuse       oofs-fuse, both builds: needs libfuse 3 (pkg-config fuse3); tools/fuse-check.sh builds it in
#                   a container
#   make install    the tools from build/rel into $(DESTDIR)$(PREFIX)/bin (PREFIX /usr/local): mkfs.oofs, fsck.oofs,
#                   oofs, and oofs-fuse if make fuse has built it
#   make uninstall  takes them out again
#   make clean
#
# A plain Makefile: a C library, three tools and their tests need nothing CMake adds.

CC      ?= cc
WARN    := -std=c99 -Wall -Wextra -Werror -pedantic
INC     := -Iinclude -Ihost -Ilib -Ifuse -Icmd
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
HDRS     := $(wildcard include/*.h host/*.h lib/*.h fuse/*.h cmd/*.h)
TESTS    := unit btree files meta log model golden crash
# oofs's pieces (F7), which its tests and the fuzzer take too: paths, OO-Single, the bundle check, and
# oofs-fuse's mapping of names (fuse/fmap.c, no libfuse)
TOOL_OBJ := $(B)/cmd/vol.o $(B)/cmd/osg.o $(B)/cmd/bundle.o $(B)/fuse/fmap.o
BINS     := $(B)/mkfs.oofs $(B)/fsck.oofs $(B)/oofs $(TESTS:%=$(B)/%) $(B)/fmap $(B)/fuzz $(B)/single

# oofs-fuse's libfuse 3, only for make fuse (-isystem: its headers aren't -pedantic clean)
FUSE_CFLAGS = $(patsubst -I%,-isystem %,$(shell pkg-config --cflags fuse3))
FUSE_LIBS   = $(shell pkg-config --libs fuse3)

.PHONY: all bins test size clean fuse fusebin install uninstall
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

$(B)/oofs: $(B)/cmd/oofs.o $(TOOL_OBJ) $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

$(TESTS:%=$(B)/%): $(B)/%: $(B)/tests/%.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

# the fuzzer unpacks damaged OO-Single files too, and the OO-Single and manifest tests (single) take oofs's pieces
$(B)/fuzz $(B)/single: $(B)/%: $(B)/tests/%.o $(TOOL_OBJ) $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

# fuse/fmap.c (names, errors, dates and modes between Linux and the volume) needs no libfuse: tested here.
$(B)/fmap: $(B)/tests/fmap.o $(B)/fuse/fmap.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ -o $@

PREFIX  ?= /usr/local
BINDIR  := $(DESTDIR)$(PREFIX)/bin
TOOLS   := mkfs.oofs fsck.oofs oofs

# The -Os build's tools; oofs-fuse only if make fuse has built it (it needs libfuse 3's headers).
install:
	$(MAKE) --no-print-directory VARIANT=rel build/rel/mkfs.oofs build/rel/fsck.oofs build/rel/oofs
	install -d $(BINDIR)
	install -m 755 $(TOOLS:%=build/rel/%) $(BINDIR)
	@if [ -x build/rel/oofs-fuse ]; then install -m 755 build/rel/oofs-fuse $(BINDIR); \
	 else echo "make install: oofs-fuse not built (make fuse first, with libfuse 3's headers): not installed"; fi

uninstall:
	rm -f $(TOOLS:%=$(BINDIR)/%) $(BINDIR)/oofs-fuse

fuse:
	$(MAKE) --no-print-directory VARIANT=rel fusebin
	$(MAKE) --no-print-directory VARIANT=san fusebin

fusebin: $(B)/oofs-fuse

$(B)/fuse/oofs_fuse.o: fuse/oofs_fuse.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(OPT) $(INC) $(FUSE_CFLAGS) -c $< -o $@

$(B)/oofs-fuse: $(B)/fuse/oofs_fuse.o $(B)/fuse/fmap.o $(B)/libhost.a $(B)/liboofs.a
	$(CC) $(LDOPT) $^ $(FUSE_LIBS) -o $@

test: all
	build/rel/unit
	build/san/unit
	build/rel/btree
	build/san/btree
	build/rel/files
	build/san/files
	build/rel/meta
	build/san/meta
	build/rel/fmap
	build/san/fmap
	build/rel/single
	build/san/single
	build/san/model -r 2 -n 3000
	build/san/fuzz -i 3000
	python3 -I tests/test_tools.py --bin build/rel
	python3 -I tests/test_tools.py --bin build/san
	python3 -I tests/test_oofs.py --bin build/rel
	python3 -I tests/test_oofs.py --bin build/san

size:
	$(MAKE) --no-print-directory VARIANT=rel bins
	size $(sort $(wildcard build/rel/lib/*.o))

clean:
	rm -rf build
