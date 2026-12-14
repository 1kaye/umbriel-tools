CC      := musl-gcc
STRIP   := strip
CFLAGS  := -Os -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra -Werror
LDFLAGS := -static -Wl,--gc-sections

BUILD_DIR   := build
LOCAL_BIN   := $(HOME)/.local/bin
SYSTEMD_DIR := $(HOME)/.config/systemd/user
CUPS_FILTER := /usr/lib/cups/filter

# Auto-discover all single-file C tools: drop a new .c in src/ or src/cups/ and run make.
USER_SRCS := $(wildcard src/*.c)
CUPS_SRCS := $(wildcard src/cups/*.c)
USER_BINS := $(patsubst src/%.c,$(BUILD_DIR)/%,$(USER_SRCS))
CUPS_BINS := $(patsubst src/cups/%.c,$(BUILD_DIR)/%,$(CUPS_SRCS))
ALL_BINS  := $(USER_BINS) $(CUPS_BINS)

.PHONY: all install install-user install-systemd install-cups clean

all: $(ALL_BINS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%: src/%.c | $(BUILD_DIR)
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

install-cups: $(CUPS_BINS)
	for bin in $(CUPS_BINS); do \
		pkexec install -o root -g root -m 755 "$(CURDIR)/$$bin" "$(CUPS_FILTER)/$$(basename "$$bin")"; \
	done

install: install-user install-systemd install-cups

clean:
	rm -rf $(BUILD_DIR)
