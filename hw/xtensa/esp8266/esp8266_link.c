/*
 * Lockstep link between the ESP8266 machine and the circuit simulator:
 * shared memory + two events (e8link.h). The guest runs one time slice at a
 * time; every pin change carries its exact virtual time.
 *
 * -append "link=<tag> parent=<process id> slice=<us> ..."
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/cutils.h"
#include "system/cpu-timers.h"
#include "qemu/seqlock.h"
#include "qemu/thread.h"
#include "qemu/atomic.h"
#include "system/cpu-timers-internal.h"
#include "exec/icount.h"
#include "system/runstate.h"
#include "hw/core/cpu.h"
#include "target/xtensa/cpu.h"
#include "e8link.h"
#include "esp8266_link.h"
#include "esp8266_gpio.h"
#include "esp8266_uart.h"
#include "esp8266_host.h"

#define GPIOS 17

static Esp8266MachineState *g_ms;
static E32Shared *g_sh;
static HANDLE g_grant, g_reached, g_parent;
static QEMUTimer *g_timer;
static int64_t g_slice_ns = 100000;
static uint8_t g_pin_of_gpio[GPIOS];
static int8_t g_gpio_of_pin[E32LINK_MAX_PINS];
static bool g_en_low;           /* the reset pin is low */
static int g_last_runs = -1;    /* last E32_EV_RESET value sent */

bool e8_linked(void)
{
    return g_sh != NULL;
}

int e8_board_pin(int gpio)
{
    return g_sh && gpio >= 0 && gpio < GPIOS ? g_pin_of_gpio[gpio] : 0;
}

bool e8_option(const char *cmd, const char *name, char *to, size_t size)
{
    size_t n = strlen(name), i = 0;
    const char *p = cmd;

    while (p && (p = strstr(p, name))) {
        if ((p == cmd || p[-1] == ' ') && p[n] == '=') {
            for (p += n + 1; *p && *p != ' ' && i + 1 < size; p++) {
                to[i++] = *p;
            }
            to[i] = 0;
            return i > 0;
        }
        p += n;
    }
    return false;
}

void e8_fail(const char *fmt, ...)
{
    char text[400];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    error_report("%s", text);
    if (g_sh) {
        pstrcpy(g_sh->errorText, sizeof(g_sh->errorText), text);
        InterlockedExchange(&g_sh->engineState, E32_STATE_FAILED);
        SetEvent(g_reached);
    }
    exit(1);
}

void e8_push(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t r)
{
    E32Event e = { .ns = getQemu_ns(), .type = type, .a = a, .b = b, .c = c, .reserved = r };

    if (!g_sh) {
        return;
    }
    while (!e32_push_p(&g_sh->toModel, &e)) {   /* full: wait for the model */
        if (g_sh->quit) {
            exit(0);
        }
        SetEvent(g_reached);
        Sleep(1);
    }
}

/* A bus step took this long outside: the guest's clock catches up */
static void advance_clock(int64_t ns)
{
    if (ns <= 0) {
        return;
    }
    seqlock_write_lock(&timers_state.vm_clock_seqlock, &timers_state.vm_clock_lock);
    qatomic_set(&timers_state.qemu_icount_bias, timers_state.qemu_icount_bias + ns);
    seqlock_write_unlock(&timers_state.vm_clock_seqlock, &timers_state.vm_clock_lock);
    cpu_exit(CPU(g_ms->cpu));
}

/*
 * CPU at 160 MHz: an instruction takes half the time. The clock is
 * (instructions << shift) + bias, so the bias takes up the step.
 */
void e8_cpu_speed(uint32_t cpu_hz)
{
    static int base = -1;       /* shift at 80 MHz, from the command line */
    int old, shift;

    if (!icount_enabled()) {
        return;
    }
    old = qatomic_read(&timers_state.icount_time_shift);
    if (base < 0) {
        base = old;
    }
    shift = cpu_hz > 80000000 && base > 0 ? base - 1 : base;
    if (shift == old) {
        return;
    }
    {
        int64_t raw = icount_get_raw();

        seqlock_write_lock(&timers_state.vm_clock_seqlock, &timers_state.vm_clock_lock);
        qatomic_set(&timers_state.qemu_icount_bias, timers_state.qemu_icount_bias +
                    (raw << old) - (raw << shift));
        qatomic_set(&timers_state.icount_time_shift, shift);
        seqlock_write_unlock(&timers_state.vm_clock_seqlock, &timers_state.vm_clock_lock);
    }
    cpu_exit(first_cpu);        /* the instruction budget was for the old speed */
}

void e8_pin_access(void)
{
    if (g_ms && icount_enabled()) {
        advance_clock(E8_PIN_ACCESS_NS);
    }
}

static void apply_inputs(void)
{
    E32Event e;

    while (e32_pop_p(&g_sh->toEngine, &e)) {
        switch (e.type) {
        case E32_EV_PIN_IN:
            if (e.a < E32LINK_MAX_PINS && g_gpio_of_pin[e.a] >= 0) {
                e8_host_input(g_gpio_of_pin[e.a], e.b != 0);
            }
            break;
        case E32_EV_UART_RX:
            if (e.a == 0) {
                esp8266_uart_rx(ESP8266_UART(g_ms->uart[0]), e.b);
            }
            break;
        case E32_EV_ADC:
            e8_host_adc(e.b);
            break;
        case E32_EV_EN:
            if (g_en_low != !e.b) {
                g_en_low = !e.b;
                g_ms->rtc.reset_cause = 2;
                memset(&g_ms->rtc.reg[0x30 / 4], 0, 16);   /* the pin clears RTC_STORE */
                qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
            }
            break;
        }
    }
}

/* The guest stands still here until the simulator has done the step */
uint32_t e8_call(int type, uint32_t a, uint32_t b, uint32_t c)
{
    HANDLE h[2] = { g_grant, g_parent };
    LONG seq = InterlockedIncrement(&g_sh->busReqSeq);
    uint32_t r;

    e8_push(type, a, b, c, seq);
    SetEvent(g_reached);
    while (InterlockedCompareExchange(&g_sh->busRespSeq, 0, 0) != seq) {
        if (g_sh->quit || WaitForMultipleObjects(2, h, FALSE, 200) == WAIT_OBJECT_0 + 1) {
            exit(0);
        }
    }
    r = g_sh->busResp;
    advance_clock(g_sh->busElapsedNs);
    apply_inputs();     /* what happened before the answer */
    return r;
}

static void lockstep_cb(void *opaque)
{
    HANDLE h[2] = { g_grant, g_parent };
    int64_t now = getQemu_ns(), grant, next;

    e32_store64(&g_sh->reachedNs, now);
    SetEvent(g_reached);
    for (;;) {
        if (g_sh->quit) {
            exit(0);
        }
        grant = e32_load64(&g_sh->grantNs);
        if (grant > now) {
            break;
        }
        if (WaitForMultipleObjects(2, h, FALSE, 200) == WAIT_OBJECT_0 + 1) {
            exit(0);        /* the simulator is gone */
        }
    }
    apply_inputs();
    e8_host_slice();
    next = now + g_slice_ns;
    timer_mod(g_timer, MIN(next, grant));
}

void e8_link_init(Esp8266MachineState *ms, const char *cmd)
{
    char tag[64], map[128], grant[128], reached[128], v[32];
    unsigned long parent;
    HANDLE hmap;

    g_ms = ms;
    if (!e8_option(cmd, "link", tag, sizeof(tag)) || !e8_option(cmd, "parent", v, sizeof(v))) {
        return;
    }
    parent = strtoul(v, NULL, 10);
    if (e8_option(cmd, "slice", v, sizeof(v)) && atof(v) >= 1) {
        g_slice_ns = atof(v) * 1000;
    }
    if (!icount_enabled()) {
        e8_fail("-icount is needed with a link");
    }
    e32_names(tag, map, grant, reached);
    hmap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, map);
    if (!hmap) {
        e8_fail("link %s not found", map);
    }
    g_sh = MapViewOfFile(hmap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(E32Shared));
    if (!g_sh || g_sh->magic != E32LINK_MAGIC || g_sh->version != E32LINK_VERSION ||
        g_sh->structSize != sizeof(E32Shared)) {
        g_sh = NULL;
        e8_fail("link version mismatch (model and engine are from different releases)");
    }
    g_grant = OpenEventA(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, grant);
    g_reached = OpenEventA(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, reached);
    g_parent = OpenProcess(SYNCHRONIZE, FALSE, parent);
    if (!g_grant || !g_reached || !g_parent) {
        e8_fail("cannot open the link events or the parent process");
    }
    memset(g_gpio_of_pin, 0xFF, sizeof(g_gpio_of_pin));
    for (int i = 1; i <= g_sh->pinmap[0] && i < E32LINK_MAX_PINS; i++) {
        int gpio = g_sh->pinmap[i];

        if (gpio >= 0 && gpio < GPIOS) {
            g_pin_of_gpio[gpio] = i;
            g_gpio_of_pin[i] = gpio;
        }
    }
}

void e8_link_start(void)
{
    if (!g_sh) {
        return;
    }
    g_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, lockstep_cb, NULL);
    timer_mod(g_timer, getQemu_ns() + g_slice_ns);
    e32_store64(&g_sh->baseNs, getQemu_ns());
    e32_store64(&g_sh->reachedNs, getQemu_ns());
    g_sh->sliceNs = g_slice_ns;
    InterlockedExchange(&g_sh->engineState, E32_STATE_RUNNING);
    e8_link_reset();
    SetEvent(g_reached);
}

/* Called at the end of every chip reset */
void e8_link_reset(void)
{
    if (!g_sh || g_sh->engineState != E32_STATE_RUNNING) {
        return;
    }
    xtensa_runstall(&g_ms->cpu->env, g_en_low);
    if (!(g_en_low && g_last_runs == 0)) {
        g_last_runs = !g_en_low;
        e8_push(E32_EV_RESET, 0, !g_en_low, 0, 0);
        e8_host_resend();
    }
}
