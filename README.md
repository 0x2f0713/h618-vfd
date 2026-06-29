# H618 FD650 Front-Panel Monitor

Small userspace clock/metrics driver for the Transpeed/Vontar H618 7-segment front panel.

This project intentionally does not require a custom kernel VFD driver or a device-tree binding. The display is driven from userspace through kernel GPIO sysfs using the GPIOs recovered from the Android DTB.

Recovered hardware mapping from the Android DTB:

- Controller protocol: FD650/FD655-style 2-wire protocol
- Data base address: `0x68`
- GPIO clock: `PI11`, Linux GPIO `267`
- GPIO data: `PI12`, Linux GPIO `268`
- Normal/standby front LEDs: `PH6`/`PH7`, Linux GPIO `230`/`231`
- Brightness: `FD650_BRIGHTNESS_LEVEL 2` in `h618-vfd-clock.c`

Install on the board:

```sh
cd /root/h618-vfd-fd650
make check
make clean all
make install
```

`make install` enables `h618-vfd-monitor.service`. To restore clock-only mode:

```sh
make install-clock
```

Monitor display cycle:

- `HH:MM` for 8 seconds
- `C 37` CPU usage percent for 3 seconds
- `r 62` RAM usage percent for 3 seconds
- `t 54` CPU/SOC temperature in Celsius for 3 seconds
- `d125` Ethernet download speed for 3 seconds
- `u842` Ethernet upload speed for 3 seconds
- `U 12` uptime hours, or `U05d` uptime days, for 3 seconds

Network pages are Ethernet-only. They use compact auto-scale formatting: KB/s below 1000 KB/s, then MB/s above that.

Service commands:

```sh
systemctl status h618-vfd-monitor.service
systemctl restart h618-vfd-monitor.service
systemctl disable --now h618-vfd-monitor.service
```

Dot/status test utility:

```sh
systemctl stop h618-vfd-clock.service
h618-vfd-test 1234 2 0x80      # Set bit 7 on digit index 2, then hold display.
h618-vfd-test 1234 4 0x01      # Set bit 0 on extra/status byte, then hold display.
h618-vfd-test 1234 2 0x80 500 0x71  # Same test with an explicit FD650 mode byte.
h618-vfd-test 1234 0x72 0xff   # Raw write to a candidate status address.
systemctl start h618-vfd-clock.service
```

Digit/status index mapping used by the utility:

- `0..3`: visible digits, left to right
- `4`: extra/status byte at FD650 address `0x70`
- `5`: hidden/status byte at FD650 address `0x66`

The old generic `h618-openvfd.service` is intentionally disabled because OpenVFD's bundled FD628 path did not match this panel.

## Kernel and Device Tree Notes

Required kernel support:

- Allwinner H616/H618 pinctrl GPIO support, which exposes GPIO chip `300b000.pinctrl`
- GPIO sysfs support at `/sys/class/gpio/export`
- `systemd` for the provided services

No extra DT overlay is required on the tested Armbian image. The Android DTB node was only used to recover the physical wiring:

- `fd628_gpio_clk = <&pio 8 11 0>` -> `PI11` -> Linux GPIO `267`
- `fd628_gpio_dat = <&pio 8 12 0>` -> `PI12` -> Linux GPIO `268`

If a future image does not expose `/sys/class/gpio/export`, this userspace driver will not be able to request the pins. In that case either enable `CONFIG_GPIO_SYSFS` in the kernel or port the daemon to the GPIO character-device API. A reference DT overlay is included at `dt/sun50i-h618-fd650-vfd.dtso`, but it is metadata only; it does not replace GPIO kernel support and does not create a kernel display driver.
