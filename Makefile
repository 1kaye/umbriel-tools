CC      := musl-gcc
STRIP   := strip
CFLAGS  := -Os -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra -Werror
LDFLAGS := -static -Wl,--gc-sections

BUILD_DIR       := build
LOCAL_BIN       := $(HOME)/.local/bin
SYSTEM_BIN      := /usr/local/bin
SYSTEMD_DIR     := $(HOME)/.config/systemd/user
SYSTEMD_SYS_DIR := /etc/systemd/system
CUPS_FILTER     := /usr/lib/cups/filter

# Auto-discover all single-file C tools: drop a new .c in src/, src/system/, or src/cups/ and run make.
USER_SRCS       := $(wildcard src/*.c)
SYSTEM_SRCS     := $(wildcard src/system/*.c)
CUPS_SRCS       := $(wildcard src/cups/*.c)
SYSTEM_SERVICES := $(wildcard systemd/system/*.service)
USER_BINS       := $(patsubst src/%.c,$(BUILD_DIR)/%,$(USER_SRCS))
SYSTEM_BINS     := $(patsubst src/system/%.c,$(BUILD_DIR)/%,$(SYSTEM_SRCS))
CUPS_BINS       := $(patsubst src/cups/%.c,$(BUILD_DIR)/%,$(CUPS_SRCS))
ALL_BINS        := $(USER_BINS) $(SYSTEM_BINS) $(CUPS_BINS)

.PHONY: all install install-user install-systemd install-system install-cups clean

all: $(ALL_BINS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) --strip-all $@

$(BUILD_DIR)/%: src/system/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) --strip-all $@

$(BUILD_DIR)/%: src/cups/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<
	$(STRIP) --strip-all $@

install-user: $(USER_BINS)
	mkdir -p $(LOCAL_BIN)
	install -m 755 $(USER_BINS) $(LOCAL_BIN)/

install-systemd:
	mkdir -p $(SYSTEMD_DIR)
	install -m 644 systemd/*.service $(SYSTEMD_DIR)/
	systemctl --user daemon-reload

install-system: $(SYSTEM_BINS)
	pkexec sh -c 'set -e; \
		for bin in $(SYSTEM_BINS); do \
			install -o root -g root -m 755 "$(CURDIR)/$$bin" "$(SYSTEM_BIN)/$$(basename "$$bin")"; \
		done; \
		for svc in $(SYSTEM_SERVICES); do \
			install -o root -g root -m 644 "$(CURDIR)/$$svc" "$(SYSTEMD_SYS_DIR)/$$(basename "$$svc")"; \
		done; \
		systemctl daemon-reload'

install-cups: $(CUPS_BINS)
	for bin in $(CUPS_BINS); do \
		pkexec install -o root -g root -m 755 "$(CURDIR)/$$bin" "$(CUPS_FILTER)/$$(basename "$$bin")"; \
	done

install: install-user install-systemd install-system install-cups

clean:
	rm -rf $(BUILD_DIR)
