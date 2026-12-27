/*
 * The ESP8266 pads: who drives each pin (GPIO, UART0, UART1, HSPI), pulls, and
 * the levels from the circuit.
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "e8link.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "esp8266_gpio.h"
#include "esp8266_uart.h"
#include "target/xtensa/cpu.h"
#include "hw/core/cpu.h"
#include "hw/core/clock.h"

#define GPIOS 17
enum { OUT_Z, OUT_LOW, OUT_HIGH, OUT_BUS, OUT_UNKNOWN };

static uint32_t g_apb_hz = 80000000;
static uint32_t g_out, g_enable;        /* GPIO0-15; bit 16 = GPIO16 */
static uint32_t g_mux[GPIOS], g_conf[16];
static bool g_pd16, g_swap;
static uint8_t g_sent[GPIOS], g_sent_pull[GPIOS];
static uint32_t g_sent_bus[7], g_sent_cs, g_sent_baud[2];
static uint32_t g_in = 0x17FFF;         /* levels outside: GPIO15 low, others high */
static uint32_t g_driven, g_level;      /* pins the chip drives, and their levels */
static uint32_t g_adc = 0;
static bool g_ready;

/* When may a pin read use the last known levels? See need_sync() */
static bool g_dirty;
static int64_t g_change_ns = -1000000000, g_release_ns = -1000000000, g_pulse_ns = -1000000000, g_sync_ns;
static int64_t g_edge_ns[GPIOS];

/* IO MUX offset / 4 -> GPIO */
static const uint8_t mux_gpio[17] = { 0xFF, 12, 13, 14, 15, 3, 1, 6, 7, 8, 9, 10, 11, 0, 2, 4, 5 };

static int func_of(int g)
{
    return ((g_mux[g] >> 4) & 3) | ((g_mux[g] >> 6) & 4);
}

static bool is_gpio(int g)
{
    return g == 16 || func_of(g) == (g == 0 || g == 2 || g == 4 || g == 5 ? 0 : 3);
}

int e8_uart_tx_pin(int uart)
{
    if (uart) {
        return func_of(2) == 2 ? 2 : -1;
    }
    if (g_swap) {
        return func_of(15) == 4 ? 15 : -1;
    }
    return func_of(1) == 0 ? 1 : func_of(2) == 4 ? 2 : -1;
}

static int uart_rx_pin(void)
{
    return g_swap ? (func_of(13) == 4 ? 13 : -1) : func_of(3) == 0 ? 3 : -1;
}

static int hspi_pin(int g)
{
    return func_of(g) == 2 ? g : -1;
}

static void set_bus(int bus, uint32_t pins, uint32_t extra, uint32_t *sent_extra)
{
    if (g_sent_bus[bus] != pins || *sent_extra != extra) {
        g_sent_bus[bus] = pins;
        *sent_extra = extra;
        e8_push(E32_EV_BUSPINS, bus, pins, extra, 0);
    }
}

static void refresh(void)
{
    uint32_t bus = 0, driven = 0, level = 0;
    int tx0 = e8_uart_tx_pin(0), rx0 = uart_rx_pin(), tx1 = e8_uart_tx_pin(1);
    int clk = hspi_pin(14), mosi = -1, miso = -1, cs = -1;
    int64_t now = getQemu_ns();

    if (!g_ready) {
        return;
    }
    if (clk >= 0) {
        mosi = hspi_pin(13);
        miso = hspi_pin(12);
        cs = hspi_pin(15);
    }
#define BUS_PIN(g) ((g) >= 0 ? (bus |= 1u << (g), (uint32_t)e8_board_pin(g)) : 0u)
    {
        uint32_t u0 = BUS_PIN(tx0) | (BUS_PIN(rx0) << 8), u1 = BUS_PIN(tx1);
        uint32_t sp = BUS_PIN(clk) | (BUS_PIN(mosi) << 8) | (BUS_PIN(miso) << 16), c = BUS_PIN(cs);

        set_bus(6, u0, u0 ? esp8266_uart_baud(0) : 0, &g_sent_baud[0]);
        set_bus(4, u1, u1 ? esp8266_uart_baud(1) : 0, &g_sent_baud[1]);
        set_bus(2, sp, c, &g_sent_cs);
    }
    for (int g = 0; g < GPIOS; g++) {
        int out = OUT_Z, bp, pull;
        bool high = (g_out >> g) & 1;

        if (g == 16) {
            pull = g_pd16 ? 2 : 0;
        } else {
            pull = g_mux[g] & BIT(7) ? 1 : g_mux[g] & BIT(6) ? 2 : 0;
        }
        if (bus & (1u << g)) {
            out = OUT_BUS;
        } else if (is_gpio(g) && ((g_enable >> g) & 1) && !(high && g < 16 && (g_conf[g] & BIT(2)))) {
            out = high ? OUT_HIGH : OUT_LOW;
            driven |= 1u << g;
            level |= (uint32_t)high << g;
        }
        if (out == g_sent[g] && pull == g_sent_pull[g]) {
            continue;
        }
        if (getenv("ESP8266_PINLOG")) {
            static const char *const name[] = { "Z", "0", "1", "bus" };

            fprintf(stderr, "[pin] %.7f GPIO%d = %s pull %d\n", now / 1e9, g, name[out], pull);
        }
        bp = e8_board_pin(g);
        if (bp && pull != g_sent_pull[g]) {
            e8_push(E32_EV_PULL, bp, pull, 0, 0);
        }
        if (out != g_sent[g]) {
            if (bp && out == OUT_Z) {
                e8_push(E32_EV_PIN_DIR, bp, 0, 0, 0);
            } else if (bp && out != OUT_BUS) {
                e8_push(E32_EV_PIN_OUT, bp, out == OUT_HIGH, 0, 0);
            }
            if (g_sent[g] == OUT_HIGH && now - g_edge_ns[g] < 200000 && out == OUT_LOW) {
                g_pulse_ns = now;               /* end of a short pulse after a pause */
            }
            if (out == OUT_HIGH) {              /* a pause of 5 ms before: maybe a trigger */
                g_edge_ns[g] = now - g_edge_ns[g] > 5000000 ? now : now - 1000000;
            } else {
                g_edge_ns[g] = now;
            }
            if (out == OUT_Z && g_sent[g] != OUT_UNKNOWN) {
                g_release_ns = now;
            }
            g_change_ns = now;
        }
        g_dirty = true;
        g_sent[g] = out;
        g_sent_pull[g] = pull;
    }
    g_driven = driven;
    g_level = level;
}

/*
 * Inputs normally arrive at the slice boundaries, up to two slices late. That
 * is not good enough when the sketch reads the answer to something it did
 * itself (software I2C, one-wire, shift registers, echo pulses): then the
 * circuit is asked for the levels of this very moment.
 */
static bool need_sync(void)
{
    int64_t now = getQemu_ns(), age = now - g_change_ns, step = now - g_sync_ns;

    if (!e8_linked()) {
        return false;
    }
    if (g_dirty) {
        return true;
    }
    if (now - g_release_ns < 6000000 || now - g_pulse_ns < 40000000) {
        return step >= 2000;
    }
    return age < 300000 && step >= MAX(2000, age / 4);
}

static uint32_t pin_levels(void)
{
    if (need_sync()) {
        e8_host_levels(e8_call(E32_EV_SYNC, 0, 0, 0));
        g_dirty = false;
        g_sync_ns = getQemu_ns();
    }
    return (g_in & ~g_driven) | (g_level & g_driven);
}

uint64_t readReg(uint64_t addr)
{
    switch (addr) {
    case 0x318:
        return pin_levels() & 0xFFFF;
    case 0x78c:
        return (pin_levels() >> 16) & 1;
    }
    return 0;
}

void writeReg(uint64_t addr, uint64_t value)
{
    if (addr == 0x300) {
        g_out = (g_out & BIT(16)) | (value & 0xFFFF);
    } else if (addr == 0x30c) {
        g_enable = (g_enable & BIT(16)) | (value & 0xFFFF);
    } else if (addr >= 0x328 && addr < 0x368) {
        g_conf[(addr - 0x328) / 4] = value;
    } else if (addr == 0x768) {
        g_out = deposit32(g_out, 16, 1, value & 1);
    } else if (addr == 0x774) {
        g_enable = deposit32(g_enable, 16, 1, value & 1);
    } else if (addr == 0x7a0) {
        g_pd16 = value & BIT(3);
    } else if (addr >= 0x804 && addr <= 0x840) {
        g_mux[mux_gpio[(addr - 0x800) / 4]] = value;
    } else if (addr == 0xe28) {     /* DPORT: UART0 on GPIO15 / GPIO13 */
        g_swap = value & BIT(2);
    } else if (addr != 0) {         /* 0: a UART changed its baud rate */
        return;
    }
    refresh();
}

void e8_host_sleep(bool on)
{
    memset(g_mux, 0, sizeof(g_mux));
    memset(g_conf, 0, sizeof(g_conf));
    g_swap = g_pd16 = false;
    g_enable = BIT(16);
    g_out = on ? BIT(16) : 0;
    refresh();
}

void e8_host_reset(void)
{
    g_ready = false;
    g_out = g_enable = 0;
    g_pd16 = g_swap = false;
    memset(g_conf, 0, sizeof(g_conf));
}

/* After a reset the simulator has forgotten all pins: send everything */
void e8_host_resend(void)
{
    memset(g_sent, OUT_UNKNOWN, sizeof(g_sent));
    memset(g_sent_pull, 0xFF, sizeof(g_sent_pull));
    memset(g_sent_bus, 0, sizeof(g_sent_bus));
    g_ready = true;
    refresh();
}

void e8_host_input(int gpio, int level)
{
    uint32_t v;

    g_in = deposit32(g_in, gpio, 1, level);
    v = (g_in & ~g_driven) | (g_level & g_driven);
    esp8266_gpio_input(v & 0xFFFF);
}

void e8_host_levels(uint32_t mask)
{
    for (int g = 0; g < GPIOS; g++) {
        if (e8_board_pin(g) && !(g_driven & (1u << g))) {
            g_in = deposit32(g_in, g, 1, (mask >> g) & 1);
        }
    }
}

void e8_host_adc(uint32_t value)
{
    g_adc = MIN(value, 1024);
}

void e8_host_slice(void)
{
}

/*
 * One raw sample of the A0 converter for the result the sketch shall see. The
 * SDK corrects the low byte ((x - 21) * 279 / 256), averages 8 samples of 11
 * bits to 10 bits and multiplies by 12 / 11; the register is inverted.
 */
uint32_t esp8266_sar_sample(void)
{
    uint32_t want = 2 * ((g_adc * 11 + 6) / 12), low = want & 0xFF, x = 21;

    while (x < 255 && (((x + 1 - 21) * 279) >> 8) <= low) {
        x++;
    }
    return ~((want & 0x700) | x);
}

void updtSimuFreq(uint32_t cpu_hz, uint32_t apb_hz)
{
    XtensaCPU *cpu = XTENSA_CPU(first_cpu);
    CPUXtensaState *env = &cpu->env;
    uint64_t now = getQemu_ns();

    g_apb_hz = apb_hz;
    /* the cycle counter goes on from its value at the new speed */
    env->ccount_base += (uint32_t)clock_ns_to_ticks(cpu->clock, now - env->time_base);
    env->time_base = now;
    clock_set_hz(cpu->clock, cpu_hz);
    e8_cpu_speed(cpu_hz);
}

uint32_t simuGetApbFreq(void)
{
    return g_apb_hz;
}

void simuSetApbFreq(uint32_t apb_hz)
{
    g_apb_hz = apb_hz;      /* always 80 MHz on this chip */
}

void simuApbFreqRegister(SimuApbFreqObserver cb, void *opaque)
{
}

void simuApbFreqUnregister(SimuApbFreqObserver cb, void *opaque)
{
}
