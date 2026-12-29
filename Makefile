# SPDX-License-Identifier: GPL-2.0-only
KREL ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KREL)/build
OUT ?= $(CURDIR)/build
FUZZ_SECONDS ?= 40

CFLAGS_TEST := -std=gnu11 -Wall -Wextra -Werror -g -O1 \
	-fsanitize=address,undefined -fno-sanitize-recover=all

# Sources that do not depend on the kernel.
PORTABLE := src/gj_rx.c src/gj_tx.c src/gj_rate.c src/gj_efuse.c src/gj_fw.c \
	src/gj_chan.c src/gj_power.c src/gj_gain.c src/gj_heat.c src/gj_ra.c \
	src/gj_tables.c src/gj_tables_8822b.c

all: module

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/src modules

$(OUT):
	mkdir -p $@

test: | $(OUT)
	$(CC) $(CFLAGS_TEST) tests/unit/test_parsers.c $(PORTABLE) \
		-o $(OUT)/test_parsers
	$(OUT)/test_parsers

fuzz: fuzz-rx fuzz-efuse fuzz-fw fuzz-power fuzz-report fuzz-radio

fuzz-%: | $(OUT)
	mkdir -p $(OUT)/corpus-$*
	clang $(CFLAGS_TEST) -fsanitize=fuzzer tests/fuzz/fuzz_$*.c \
		$(PORTABLE) -o $(OUT)/fuzz_$*
	$(OUT)/fuzz_$* -max_len=32768 -max_total_time=$(FUZZ_SECONDS) \
		-verbosity=0 -print_final_stats=1 \
		-artifact_prefix=$(OUT)/ $(OUT)/corpus-$*

# Regenerate the radio tables and compare them with the source.
# RTW88_TABLE is the path to rtw8822b_table.c from a Linux source tree.
tables: | $(OUT)
	python3 -I tools/gen_tables.py generate $(RTW88_TABLE) \
		src/gj_tables_8822b.c
	$(CC) $(CFLAGS_TEST) tests/unit/dump_tables.c src/gj_tables.c \
		src/gj_tables_8822b.c -o $(OUT)/dump_tables
	python3 -I tools/gen_tables.py check $(RTW88_TABLE) $(OUT)/dump_tables

vmtest: module | $(OUT)
	tests/vm/run.sh $(OUT)

sparse: module
	KDIR=$(KDIR) tools/sparse.sh

# DESTDIR is for trying this in another directory.
install: module
	$(MAKE) -C $(KDIR) M=$(CURDIR)/src INSTALL_MOD_PATH=$(DESTDIR) \
		INSTALL_MOD_DIR=updates modules_install
	install -D -m 644 gjallar.conf $(DESTDIR)/etc/modprobe.d/gjallar.conf
	$(if $(DESTDIR),,depmod $(KREL))

uninstall:
	rm -f $(DESTDIR)/etc/modprobe.d/gjallar.conf \
		$(DESTDIR)/lib/modules/$(KREL)/updates/gjallar.ko*
	$(if $(DESTDIR),,depmod $(KREL))

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/src clean
	rm -rf $(OUT)

.PHONY: all module test fuzz tables vmtest sparse install uninstall clean
