# SPDX-License-Identifier: GPL-3.0-or-later
#
# mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
# Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

PKG_CONFIG_PATH := /usr/local/freeswitch/lib/pkgconfig
PKGCONF := PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config
FS_CFLAGS := $(shell $(PKGCONF) --cflags freeswitch)
MODDIR := $(shell $(PKGCONF) --variable=modulesdir freeswitch)
CFLAGS += -fPIC -g -O2 -Wall $(FS_CFLAGS)
LDLIBS := -lhiredis -lpthread -lcrypto -lpcre -lcurl
LIBTOOL := libtool --quiet --tag=CC
SRCS := $(wildcard src/*.c)
HDRS := $(wildcard src/*.h)
OBJS := $(SRCS:.c=.lo)

mod_mmtel.la: $(OBJS)
	$(LIBTOOL) --mode=link $(CC) $(CFLAGS) -o $@ $(OBJS) $(LDLIBS) -rpath $(MODDIR) -module -avoid-version -shared

src/%.lo: src/%.c $(HDRS)
	$(LIBTOOL) --mode=compile $(CC) $(CFLAGS) -c $< -o $@

install: mod_mmtel.la
	$(LIBTOOL) --mode=install install -c mod_mmtel.la $(MODDIR)/

clean:
	$(LIBTOOL) --mode=clean rm -f mod_mmtel.la $(OBJS)

test-unit: tests/unit/test_crc16 tests/unit/test_identity tests/unit/test_na_order \
           tests/unit/test_na_trie tests/unit/test_na_ranges tests/unit/test_na_plan \
           tests/unit/test_na_scope tests/unit/test_cfg_blob tests/unit/test_hook_plan \
           tests/unit/test_hook_breaker tests/unit/test_pcv tests/unit/test_ocs_result \
           tests/unit/test_profile_user_data
	./tests/unit/test_crc16
	./tests/unit/test_identity
	./tests/unit/test_na_order
	./tests/unit/test_na_trie
	./tests/unit/test_na_ranges
	./tests/unit/test_na_plan
	./tests/unit/test_na_scope
	./tests/unit/test_cfg_blob
	./tests/unit/test_hook_plan
	./tests/unit/test_hook_breaker
	./tests/unit/test_pcv
	./tests/unit/test_ocs_result
	./tests/unit/test_profile_user_data

# mm_profile.c's other FreeSWITCH/redis deps stay unresolved: the test never calls them
tests/unit/test_profile_user_data: tests/unit/test_profile_user_data.c src/mm_profile.c src/mm_profile.h
	$(CC) -g -O2 -Wall $(FS_CFLAGS) -Wl,--unresolved-symbols=ignore-all -o $@ tests/unit/test_profile_user_data.c src/mm_profile.c

tests/unit/test_ocs_result: tests/unit/test_ocs_result.c src/mm_ocs_result.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_ocs_result.c

tests/unit/test_crc16: tests/unit/test_crc16.c src/mm_crc16.c src/mm_crc16.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_crc16.c src/mm_crc16.c

tests/unit/test_identity: tests/unit/test_identity.c src/mm_identity.c src/mm_identity.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_identity.c src/mm_identity.c

tests/unit/test_na_order: tests/unit/test_na_order.c src/mm_na_match.c src/mm_na_match.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_na_order.c src/mm_na_match.c

tests/unit/test_na_trie: tests/unit/test_na_trie.c src/mm_na_match.c src/mm_na_match.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_na_trie.c src/mm_na_match.c

tests/unit/test_na_ranges: tests/unit/test_na_ranges.c src/mm_na_match.c src/mm_na_match.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_na_ranges.c src/mm_na_match.c

tests/unit/test_na_plan: tests/unit/test_na_plan.c src/mm_na_match.c src/mm_na_match.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_na_plan.c src/mm_na_match.c

tests/unit/test_na_scope: tests/unit/test_na_scope.c src/mm_na_scope.c src/mm_na_scope.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_na_scope.c src/mm_na_scope.c

tests/unit/test_cfg_blob: tests/unit/test_cfg_blob.c src/mm_cfg_blob.c src/mm_cfg_blob.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_cfg_blob.c src/mm_cfg_blob.c

tests/unit/test_hook_plan: tests/unit/test_hook_plan.c src/mm_hook_plan.c src/mm_hook_plan.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_hook_plan.c src/mm_hook_plan.c

tests/unit/test_hook_breaker: tests/unit/test_hook_breaker.c src/mm_hook_breaker.c src/mm_hook_breaker.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_hook_breaker.c src/mm_hook_breaker.c

tests/unit/test_pcv: tests/unit/test_pcv.c src/mm_pcv.c src/mm_pcv.h
	$(CC) -g -O2 -Wall -o $@ tests/unit/test_pcv.c src/mm_pcv.c

test-sql:
	./tests/sql/test_schema.sh
	./tests/sql/test_convert.sh
	./tests/sql/test_cfg_schema.sh
	./tests/sql/test_cfg_convert.sh

test-integration:
	./tests/sql/test_equivalence.sh
	./tests/sql/test_live_update.sh
	./tests/sql/test_cfg_live.sh

.PHONY: install clean test-unit test-sql test-integration
