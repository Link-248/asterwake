# SPDX-License-Identifier: MIT
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wno-unused-parameter -Iinclude -Iprotocol $(shell pkg-config --cflags libdrm wayland-client)
LDLIBS = $(shell pkg-config --libs libdrm wayland-client) -lpthread
SRCS = src/dsl_lease.c src/dsl_kms.c src/dsl_rotate.c src/dsl_touch.c src/dsl_touch_thread.c protocol/drm-lease-v1-protocol.c
OBJS = $(SRCS:.c=.o)
PROTOCOL_XML = $(shell pkg-config --variable=pkgdatadir wayland-protocols)/staging/drm-lease/drm-lease-v1.xml

all: libdslease.a libdslease_vulkan.a tests/rotate_test tests/panel_test tests/vulkan_test tests/touch_test tests/revoke_test

# The Vulkan display surface (src/dsl_vulkan.c) is its own library: only callers that draw with Vulkan need its headers.
libdslease_vulkan.a: src/dsl_vulkan.o
	$(AR) rcs $@ $^

src/dsl_vulkan.o: include/dslease_vulkan.h

tests/vulkan_test: tests/vulkan_test.c libdslease_vulkan.a
	$(CC) $(CFLAGS) $< libdslease_vulkan.a -o $@

libdslease.a: $(OBJS)
	$(AR) rcs $@ $^

$(OBJS): include/dslease.h protocol/drm-lease-v1-client-protocol.h

tests/rotate_test: tests/rotate_test.c libdslease.a
	$(CC) $(CFLAGS) $< libdslease.a $(LDLIBS) -o $@

tests/panel_test: tests/panel_test.c libdslease.a
	$(CC) $(CFLAGS) $< libdslease.a $(LDLIBS) -o $@

# These two include the sources they test, to reach what the library keeps to itself.
tests/touch_test: tests/touch_test.c src/dsl_touch.c include/dslease.h
	$(CC) $(CFLAGS) -D_GNU_SOURCE $< -o $@

tests/revoke_test: tests/revoke_test.c src/dsl_kms.c src/dsl_lease.c src/dsl_rotate.c protocol/drm-lease-v1-protocol.c include/dslease.h
	$(CC) $(CFLAGS) -D_GNU_SOURCE $< src/dsl_rotate.c protocol/drm-lease-v1-protocol.c $(LDLIBS) -o $@

check: tests/rotate_test tests/vulkan_test tests/touch_test tests/revoke_test
	./tests/rotate_test
	./tests/vulkan_test
	./tests/touch_test
	./tests/revoke_test

# The committed protocol files, made again from the installed wayland-protocols.
protocol:
	cp $(PROTOCOL_XML) protocol/drm-lease-v1.xml
	wayland-scanner client-header protocol/drm-lease-v1.xml protocol/drm-lease-v1-client-protocol.h
	wayland-scanner private-code protocol/drm-lease-v1.xml protocol/drm-lease-v1-protocol.c

clean:
	rm -f $(OBJS) src/dsl_vulkan.o libdslease.a libdslease_vulkan.a tests/rotate_test tests/panel_test tests/vulkan_test

.PHONY: all check clean protocol
