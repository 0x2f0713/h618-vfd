#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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

#define CLOCK_SECONDS 8
#define METRIC_SECONDS 3

static int fd_clk = -1;
static int fd_dat = -1;
static int fd_normal = -1;
static int fd_standby = -1;
static volatile sig_atomic_t running = 1;
static unsigned int delay_us = 500;

struct cpu_sample {
    unsigned long long total;
    unsigned long long idle;
    int valid;
};

struct net_sample {
    unsigned long long rx_bytes;
    unsigned long long tx_bytes;
    time_t ts;
    int valid;
};

struct metrics {
    int cpu_pct;
    int ram_pct;
    int temp_c;
    unsigned long long rx_bps;
    unsigned long long tx_bps;
    unsigned long long uptime_sec;
};

static struct cpu_sample prev_cpu;
static struct net_sample prev_net;
static char eth_ifname[64];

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

    switch (c) {
    case ' ':
        return 0x00;
    case '-':
        return 0x40;
    case 'C':
        return 0x39;
    case 'G':
        return 0x3d;
    case 'U':
        return 0x3e;
    case 'd':
        return 0x5e;
    case 'h':
        return 0x74;
    case 'r':
        return 0x50;
    case 't':
        return 0x78;
    case 'u':
        return 0x1c;
    default:
        return 0x00;
    }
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

static int read_first_int(const char *path, int *out)
{
    FILE *fp = fopen(path, "r");

    if (!fp)
        return -1;
    int ret = fscanf(fp, "%d", out) == 1 ? 0 : -1;
    fclose(fp);
    return ret;
}

static int read_cpu_sample(struct cpu_sample *sample)
{
    FILE *fp = fopen("/proc/stat", "r");
    unsigned long long user, nice, system, idle, iowait, irq, softirq, steal;

    if (!fp)
        return -1;

    int ret = fscanf(fp, "cpu  %llu %llu %llu %llu %llu %llu %llu %llu",
        &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal);
    fclose(fp);
    if (ret < 8)
        return -1;

    sample->idle = idle + iowait;
    sample->total = user + nice + system + idle + iowait + irq + softirq + steal;
    sample->valid = 1;
    return 0;
}

static int read_cpu_pct(void)
{
    struct cpu_sample cur;

    if (read_cpu_sample(&cur) < 0)
        return 0;
    if (!prev_cpu.valid) {
        prev_cpu = cur;
        return 0;
    }

    unsigned long long total_delta = cur.total - prev_cpu.total;
    unsigned long long idle_delta = cur.idle - prev_cpu.idle;
    prev_cpu = cur;

    if (!total_delta || idle_delta > total_delta)
        return 0;

    return (int)(((total_delta - idle_delta) * 100 + total_delta / 2) / total_delta);
}

static int read_ram_pct(void)
{
    FILE *fp = fopen("/proc/meminfo", "r");
    char key[64];
    char unit[32];
    unsigned long long value;
    unsigned long long total = 0;
    unsigned long long available = 0;

    if (!fp)
        return 0;

    while (fscanf(fp, "%63s %llu %31s", key, &value, unit) >= 2) {
        if (strcmp(key, "MemTotal:") == 0)
            total = value;
        else if (strcmp(key, "MemAvailable:") == 0)
            available = value;

        if (total && available)
            break;
    }
    fclose(fp);

    if (!total || available > total)
        return 0;
    return (int)(((total - available) * 100 + total / 2) / total);
}

static int thermal_type_is_preferred(const char *path)
{
    FILE *fp = fopen(path, "r");
    char type[128];
    int preferred = 0;

    if (!fp)
        return 0;
    if (fgets(type, sizeof(type), fp)) {
        for (char *p = type; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        preferred = strstr(type, "cpu") || strstr(type, "soc");
    }
    fclose(fp);
    return preferred;
}

static int read_temp_c(void)
{
    DIR *dir = opendir("/sys/class/thermal");
    struct dirent *ent;
    int fallback = -1;
    int preferred = -1;

    if (!dir)
        return -1;

    while ((ent = readdir(dir)) != NULL) {
        char temp_path[256];
        char type_path[256];
        int milli;

        if (strncmp(ent->d_name, "thermal_zone", 12) != 0)
            continue;

        snprintf(temp_path, sizeof(temp_path), "/sys/class/thermal/%s/temp", ent->d_name);
        if (read_first_int(temp_path, &milli) < 0)
            continue;
        if (milli <= 0 || milli > 200000)
            continue;

        int c = (milli + 500) / 1000;
        if (fallback < 0)
            fallback = c;

        snprintf(type_path, sizeof(type_path), "/sys/class/thermal/%s/type", ent->d_name);
        if (thermal_type_is_preferred(type_path)) {
            preferred = c;
            break;
        }
    }
    closedir(dir);

    return preferred >= 0 ? preferred : fallback;
}

static int is_ethernet_name(const char *name)
{
    return strncmp(name, "eth", 3) == 0 || strncmp(name, "en", 2) == 0;
}

static int is_excluded_net_name(const char *name)
{
    return strcmp(name, "lo") == 0 ||
        strncmp(name, "tailscale", 9) == 0 ||
        strncmp(name, "docker", 6) == 0 ||
        strncmp(name, "br-", 3) == 0 ||
        strncmp(name, "veth", 4) == 0 ||
        strncmp(name, "wl", 2) == 0 ||
        strncmp(name, "wlan", 4) == 0;
}

static void detect_ethernet_ifname(void)
{
    DIR *dir = opendir("/sys/class/net");
    struct dirent *ent;

    eth_ifname[0] = '\0';
    if (!dir)
        return;

    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.' || is_excluded_net_name(ent->d_name))
            continue;
        if (is_ethernet_name(ent->d_name)) {
            snprintf(eth_ifname, sizeof(eth_ifname), "%s", ent->d_name);
            break;
        }
    }
    closedir(dir);
}

static int read_net_bytes(const char *ifname, unsigned long long *rx, unsigned long long *tx)
{
    FILE *fp = fopen("/proc/net/dev", "r");
    char line[512];

    if (!fp)
        return -1;

    while (fgets(line, sizeof(line), fp)) {
        char *colon = strchr(line, ':');
        char name[64];

        if (!colon)
            continue;
        *colon = '\0';
        char *p = line;
        while (isspace((unsigned char)*p))
            p++;
        snprintf(name, sizeof(name), "%s", p);
        if (strcmp(name, ifname) != 0)
            continue;

        unsigned long long vals[16] = {0};
        int count = sscanf(colon + 1,
            "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
            &vals[0], &vals[1], &vals[2], &vals[3], &vals[4], &vals[5], &vals[6], &vals[7],
            &vals[8], &vals[9], &vals[10], &vals[11], &vals[12], &vals[13], &vals[14], &vals[15]);
        fclose(fp);
        if (count < 16)
            return -1;
        *rx = vals[0];
        *tx = vals[8];
        return 0;
    }

    fclose(fp);
    return -1;
}

static void update_net_speeds(struct metrics *m)
{
    struct net_sample cur = {0};

    if (!eth_ifname[0])
        detect_ethernet_ifname();
    if (!eth_ifname[0] || read_net_bytes(eth_ifname, &cur.rx_bytes, &cur.tx_bytes) < 0) {
        m->rx_bps = 0;
        m->tx_bps = 0;
        return;
    }

    cur.ts = time(NULL);
    cur.valid = 1;

    if (prev_net.valid && cur.ts > prev_net.ts) {
        unsigned long long dt = (unsigned long long)(cur.ts - prev_net.ts);

        if (cur.rx_bytes >= prev_net.rx_bytes)
            m->rx_bps = (cur.rx_bytes - prev_net.rx_bytes) / dt;
        if (cur.tx_bytes >= prev_net.tx_bytes)
            m->tx_bps = (cur.tx_bytes - prev_net.tx_bytes) / dt;
    }
    prev_net = cur;
}

static unsigned long long read_uptime_sec(void)
{
    FILE *fp = fopen("/proc/uptime", "r");
    double seconds;

    if (!fp)
        return 0;
    int ret = fscanf(fp, "%lf", &seconds);
    fclose(fp);
    if (ret != 1 || seconds < 0)
        return 0;
    return (unsigned long long)seconds;
}

static void read_metrics(struct metrics *m)
{
    memset(m, 0, sizeof(*m));
    m->cpu_pct = read_cpu_pct();
    m->ram_pct = read_ram_pct();
    m->temp_c = read_temp_c();
    m->uptime_sec = read_uptime_sec();
    update_net_speeds(m);
}

static void format_label_value(char out[5], char label, int value)
{
    if (value < 0) {
        snprintf(out, 5, "%c--", label);
    } else if (value < 10) {
        snprintf(out, 5, "%c  %d", label, value);
    } else if (value < 100) {
        snprintf(out, 5, "%c %02d", label, value);
    } else {
        snprintf(out, 5, "%c%03d", label, value > 999 ? 999 : value);
    }
}

static void format_speed(char out[5], char label, unsigned long long bps)
{
    unsigned long long kb = (bps + 512) / 1024;

    if (kb < 1000) {
        if (kb < 10)
            snprintf(out, 5, "%c  %llu", label, kb);
        else if (kb < 100)
            snprintf(out, 5, "%c %02llu", label, kb);
        else
            snprintf(out, 5, "%c%03llu", label, kb);
        return;
    }

    unsigned long long mb = (bps + 512 * 1024ULL) / (1024 * 1024ULL);
    if (mb < 10)
        snprintf(out, 5, "%c  %llu", label, mb);
    else if (mb < 100)
        snprintf(out, 5, "%c %02llu", label, mb);
    else if (mb < 1000)
        snprintf(out, 5, "%c%03llu", label, mb);
    else {
        unsigned long long gb = (mb + 512) / 1024;
        snprintf(out, 5, "%c%lluG", label, gb > 9 ? 9 : gb);
    }
}

static void format_uptime(char out[5], unsigned long long seconds)
{
    unsigned long long days = seconds / 86400;
    unsigned long long hours = seconds / 3600;

    if (days > 0) {
        if (days < 100)
            snprintf(out, 5, "U%02llud", days);
        else
            snprintf(out, 5, "U999");
    } else if (hours < 10) {
        snprintf(out, 5, "U  %llu", hours);
    } else if (hours < 100) {
        snprintf(out, 5, "U %02llu", hours);
    } else {
        snprintf(out, 5, "U%03llu", hours > 999 ? 999 : hours);
    }
}

static void format_page(char out[5], int page, const struct metrics *m)
{
    memset(out, ' ', 4);
    out[4] = '\0';

    switch (page) {
    case 1:
        format_label_value(out, 'C', m->cpu_pct);
        break;
    case 2:
        format_label_value(out, 'r', m->ram_pct);
        break;
    case 3:
        format_label_value(out, 't', m->temp_c);
        break;
    case 4:
        format_speed(out, 'd', m->rx_bps);
        break;
    case 5:
        format_speed(out, 'u', m->tx_bps);
        break;
    case 6:
        format_uptime(out, m->uptime_sec);
        break;
    default: {
        time_t now = time(NULL);
        struct tm tm_now;

        localtime_r(&now, &tm_now);
        snprintf(out, 5, "%02d%02d", tm_now.tm_hour, tm_now.tm_min);
        break;
    }
    }
}

static int page_for_elapsed(unsigned int elapsed)
{
    if (elapsed < CLOCK_SECONDS)
        return 0;
    return 1 + (elapsed - CLOCK_SECONDS) / METRIC_SECONDS;
}

int main(int argc, char **argv)
{
    const unsigned int cycle_seconds = CLOCK_SECONDS + 6 * METRIC_SECONDS;
    unsigned int elapsed = 0;

    if (argc > 1)
        delay_us = (unsigned int)strtoul(argv[1], NULL, 0);

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    init_gpios();
    detect_ethernet_ifname();

    while (running) {
        struct metrics m;
        char text[5];
        int page = page_for_elapsed(elapsed % cycle_seconds);

        read_metrics(&m);
        format_page(text, page, &m);
        display_text(text, page == 0 && time(NULL) % 2 == 0);
        sleep(1);
        elapsed++;
    }

    display_blank();
    bus_idle();

    close(fd_clk);
    close(fd_dat);
    close(fd_normal);
    close(fd_standby);
    return 0;
}
