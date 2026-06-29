#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define GPIO_NORMAL_LED 230
#define GPIO_STANDBY_LED 231
#define GPIO_CLK 267
#define GPIO_DAT 268

#define FD650_BASE 0x68
#define FD650_MODE 0x48
#define FD650_DISPLAY_ON 0x01
#define FD650_DISPLAY_OFF 0x00
#define FD650_BRIGHTNESS_LEVEL 2 /* 0..7, 7 maps to full brightness. */

static int fd_clk = -1;
static int fd_dat = -1;
static int fd_normal = -1;
static int fd_standby = -1;
static volatile sig_atomic_t running = 1;
static unsigned int delay_us = 500;

static void die(const char *what)
{
    fprintf(stderr, "%s: %s\n", what, strerror(errno));
    exit(1);
}

static void write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);

    if (fd < 0)
        die(path);
    if (write(fd, text, strlen(text)) < 0)
        die(path);
    close(fd);
}

static void export_gpio(unsigned int gpio)
{
    char path[128];

    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%u", gpio);
    if (access(path, F_OK) == 0)
        return;

    char num[32];
    snprintf(num, sizeof(num), "%u", gpio);
    write_text("/sys/class/gpio/export", num);
}

static int open_gpio_value(unsigned int gpio)
{
    char path[128];

    export_gpio(gpio);
    usleep(20000);

    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%u/direction", gpio);
    write_text(path, "out");

    snprintf(path, sizeof(path), "/sys/class/gpio/gpio%u/value", gpio);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        die(path);
    return fd;
}

static void sleep_delay(void)
{
    struct timespec ts = {
        .tv_sec = delay_us / 1000000,
        .tv_nsec = (long)(delay_us % 1000000) * 1000,
    };
    nanosleep(&ts, NULL);
}

static void gpio_set_fd(int fd, int value)
{
    const char c = value ? '1' : '0';

    if (pwrite(fd, &c, 1, 0) < 0)
        die("gpio value write");
}

static void clk_set(int value)
{
    gpio_set_fd(fd_clk, value);
}

static void dat_set(int value)
{
    gpio_set_fd(fd_dat, value);
}

static void bus_idle(void)
{
    clk_set(1);
    dat_set(1);
    sleep_delay();
}

static void start_condition(void)
{
    dat_set(1);
    clk_set(1);
    sleep_delay();
    dat_set(0);
    sleep_delay();
    clk_set(0);
    sleep_delay();
}

static void stop_condition(void)
{
    dat_set(0);
    sleep_delay();
    clk_set(1);
    sleep_delay();
    dat_set(1);
    sleep_delay();
}

static void ack_pulse(void)
{
    dat_set(1);
    sleep_delay();
    clk_set(1);
    sleep_delay();
    clk_set(0);
    sleep_delay();
    dat_set(0);
    sleep_delay();
}

static void write_byte(uint8_t val)
{
    for (int i = 0; i < 8; i++) {
        int bit = (val >> (7 - i)) & 1;

        clk_set(0);
        sleep_delay();
        dat_set(bit);
        sleep_delay();
        clk_set(1);
        sleep_delay();
    }
    clk_set(0);
    sleep_delay();
    ack_pulse();
}

static void write_pair(uint8_t cmd, uint8_t data)
{
    start_condition();
    write_byte(cmd);
    write_byte(data);
    stop_condition();
}

static uint8_t display_on_command(void)
{
    return (uint8_t)((((FD650_BRIGHTNESS_LEVEL + 1) & 0x07) << 4) | FD650_DISPLAY_ON);
}

static uint8_t seg7_code(char c)
{
    static const uint8_t digits[] = {
        0x3f, 0x06, 0x5b, 0x4f, 0x66,
        0x6d, 0x7d, 0x07, 0x7f, 0x6f,
    };

    if (c >= '0' && c <= '9')
        return digits[c - '0'];
    if (c == '-')
        return 0x40;
    return 0x00;
}

static void display_text(const char text[4], int colon)
{
    for (unsigned int i = 0; i < 4; i++) {
        uint8_t code = seg7_code(text[i]);

        if (colon && i == 1)
            code |= 0x80;
        write_pair(FD650_BASE + i * 2, code);
    }
    write_pair(FD650_BASE + 8, 0x00);
    write_pair(FD650_MODE, display_on_command());
}

static void display_blank(void)
{
    for (unsigned int i = 0; i < 5; i++)
        write_pair(FD650_BASE + i * 2, 0x00);
    write_pair(FD650_MODE, FD650_DISPLAY_OFF);
}

static void handle_signal(int sig)
{
    (void)sig;
    running = 0;
}

static void init_gpios(void)
{
    fd_clk = open_gpio_value(GPIO_CLK);
    fd_dat = open_gpio_value(GPIO_DAT);
    fd_normal = open_gpio_value(GPIO_NORMAL_LED);
    fd_standby = open_gpio_value(GPIO_STANDBY_LED);

    gpio_set_fd(fd_normal, 0);
    gpio_set_fd(fd_standby, 1);
    bus_idle();
}

int main(int argc, char **argv)
{
    if (argc > 1)
        delay_us = (unsigned int)strtoul(argv[1], NULL, 0);

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    init_gpios();

    while (running) {
        time_t now = time(NULL);
        struct tm tm_now;
        char text[5];

        localtime_r(&now, &tm_now);
        snprintf(text, sizeof(text), "%02d%02d", tm_now.tm_hour, tm_now.tm_min);
        display_text(text, tm_now.tm_sec % 2 == 0);
        sleep(1);
    }

    display_blank();
    bus_idle();

    close(fd_clk);
    close(fd_dat);
    close(fd_normal);
    close(fd_standby);
    return 0;
}
