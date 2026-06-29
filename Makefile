CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
PREFIX ?= /usr
SYSTEMD_DIR ?= /etc/systemd/system

BIN = h618-vfd-clock h618-vfd-monitor h618-vfd-test

.PHONY: all check install install-binaries install-clock install-monitor clean

all: $(BIN)

check:
	sh tools/check-platform.sh

h618-vfd-clock: h618-vfd-clock.c
	$(CC) $(CFLAGS) -o $@ $<

h618-vfd-monitor: h618-vfd-monitor.c
	$(CC) $(CFLAGS) -o $@ $<

h618-vfd-test: h618-vfd-test.c
	$(CC) $(CFLAGS) -o $@ $<

install-binaries: $(BIN)
	install -d $(PREFIX)/sbin $(SYSTEMD_DIR)
	install -m 0755 h618-vfd-clock $(PREFIX)/sbin/h618-vfd-clock
	install -m 0755 h618-vfd-monitor $(PREFIX)/sbin/h618-vfd-monitor
	install -m 0755 h618-vfd-test $(PREFIX)/sbin/h618-vfd-test

install-clock: install-binaries
	install -m 0644 h618-vfd-clock.service $(SYSTEMD_DIR)/h618-vfd-clock.service
	systemctl daemon-reload
	systemctl disable --now h618-vfd-monitor.service h618-openvfd.service 2>/dev/null || true
	systemctl enable --now h618-vfd-clock.service

install-monitor: install-binaries
	install -m 0644 h618-vfd-clock.service $(SYSTEMD_DIR)/h618-vfd-clock.service
	install -m 0644 h618-vfd-monitor.service $(SYSTEMD_DIR)/h618-vfd-monitor.service
	systemctl daemon-reload
	systemctl disable --now h618-vfd-clock.service h618-openvfd.service 2>/dev/null || true
	systemctl enable --now h618-vfd-monitor.service

install: install-monitor
	@true

clean:
	rm -f $(BIN)
