#!/bin/sh
set -u

ok=1

info() {
    printf '%s\n' "$*"
}

warn() {
    printf 'WARN: %s\n' "$*" >&2
}

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    ok=0
}

info "H618 VFD platform check"
info "======================="

if [ -e /sys/class/gpio/export ]; then
    info "OK: GPIO sysfs export exists"
else
    fail "/sys/class/gpio/export is missing; enable CONFIG_GPIO_SYSFS or port to GPIO chardev"
fi

main_gpio=""
rtc_gpio=""
for chip in /sys/class/gpio/gpiochip*; do
    [ -e "$chip" ] || continue
    label=$(cat "$chip/label" 2>/dev/null || true)
    base=$(cat "$chip/base" 2>/dev/null || true)
    ngpio=$(cat "$chip/ngpio" 2>/dev/null || true)
    info "GPIO chip: label=${label:-?} base=${base:-?} ngpio=${ngpio:-?}"
    [ "$label" = "300b000.pinctrl" ] && main_gpio="$chip"
    [ "$label" = "7022000.pinctrl" ] && rtc_gpio="$chip"
done

if [ -n "$main_gpio" ]; then
    info "OK: main H618 GPIO controller 300b000.pinctrl found"
else
    fail "main H618 GPIO controller 300b000.pinctrl was not found"
fi

if [ -n "$rtc_gpio" ]; then
    info "OK: RTC GPIO controller 7022000.pinctrl found"
else
    warn "RTC GPIO controller 7022000.pinctrl was not found; not required for the display"
fi

if command -v cc >/dev/null 2>&1; then
    info "OK: C compiler found: $(command -v cc)"
else
    fail "C compiler 'cc' not found; install gcc or build elsewhere"
fi

if command -v systemctl >/dev/null 2>&1; then
    info "OK: systemd/systemctl found"
else
    fail "systemctl not found; service install targets require systemd"
fi

if [ -d /sys/class/net ]; then
    eth=$(ls /sys/class/net 2>/dev/null | awk '/^(eth|en)/ { print; exit }')
    if [ -n "$eth" ]; then
        info "OK: Ethernet-like interface detected: $eth"
    else
        warn "No Ethernet-like interface detected; network pages will show zero"
    fi
fi

if [ "$ok" -eq 1 ]; then
    info "Result: OK"
    exit 0
fi

info "Result: NOT READY"
exit 1
