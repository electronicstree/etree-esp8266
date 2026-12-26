/*
 * ESP8266 RTC slow-domain register block (RTC_GPIO for the GPIO16 pad).
 *
 * GPIO16 input/output and the wake status are forwarded through
 * SimulIDE's shared-arena bridge (system/simuliface.h).
 *
 * Deep sleep, the RTC counter and the hardware watchdog: Copyright (c) 2026
 * electronicstree.com
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "esp8266_rtc.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "system/runstate.h"
#include "target/xtensa/cpu.h"

static uint32_t rtc_count(void)
{
    return getQemu_ns() / ESP8266_RTC_TICK_NS;
}

/* The SDK measures the RTC clock: crystal clocks (26 MHz) in 256 ticks, bit
 * 31 = ready (register 0x70 of the GPIO block) */
uint32_t esp8266_rtc_calibration(void)
{
    return 0x80000000u | (uint32_t)(256ull * ESP8266_RTC_TICK_NS * 26 / 1000);
}

/*
 * Deep sleep: the CPU stands still and all pins float, only GPIO16 stays high.
 * At the wake-up time GPIO16 goes low; the chip starts again only when that
 * pin is wired to RST, as on the real chip.
 */
static void deep_sleep(Esp8266RtcState *s)
{
    int32_t ticks = s->reg[0x04 / 4] - rtc_count();

    s->sleeping = true;
    timer_del(s->wdt);
    e8_host_sleep(true);
    if ((s->reg[0x18 / 4] & 0x3f) && ticks > 0) {
        timer_mod(s->wake, getQemu_ns() + (int64_t)ticks * ESP8266_RTC_TICK_NS);
    }
    xtensa_runstall(cpu_env(first_cpu), true);
}

static void wake_cb(void *opaque)
{
    e8_host_sleep(false);
}

/*
 * Hardware watchdog: 0x00 control (bit 0 on), 0x04 and 0x08 = the lengths of
 * the two stages, 2^n * 0.8 ms, 0x14 = 0x73 feeds it. The first stage ends
 * with interrupt 8 (the SDK notes the reset reason there), the second one with
 * a reset.
 */
static void wdt_restart(Esp8266RtcState *s)
{
    if ((s->wdt_reg[0] & 1) && !s->sleeping) {
        s->wdt_warned = false;
        timer_mod(s->wdt, getQemu_ns() + (800000ll << (s->wdt_reg[1] & 0xf)));
    } else {
        timer_del(s->wdt);
    }
}

static void wdt_cb(void *opaque)
{
    Esp8266RtcState *s = opaque;

    if (!s->wdt_warned) {
        s->wdt_warned = true;
        timer_mod(s->wdt, getQemu_ns() + (800000ll << (s->wdt_reg[2] & 0xf)));
        qemu_irq_pulse(s->wdt_irq);
        return;
    }
    s->reset_cause = 4;
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

static uint64_t wdt_read(void *opaque, hwaddr addr, unsigned size)
{
    return ESP8266_RTC(opaque)->wdt_reg[addr / 4];
}

static void wdt_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Esp8266RtcState *s = opaque;

    qemu_log_mask(LOG_ESP_MMIO, "[wdt] %.6f %02x = %x\n", getQemu_ns() / 1e9, (int)addr, (int)value);
    if (addr != 0x14) {
        s->wdt_reg[addr / 4] = value;
    }
    if (addr == 0 || (addr == 0x14 && value == 0x73)) {
        wdt_restart(s);
    }
}

static const MemoryRegionOps wdt_ops = {
    .read = wdt_read,
    .write = wdt_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static uint64_t esp8266_rtc_read(void *opaque, hwaddr addr, unsigned size)
{
    Esp8266RtcState *s = ESP8266_RTC(opaque);
    if( size != 4 || (addr & 3) || addr / 4 >= ARRAY_SIZE(s->reg) )
        return 0;

    /* RTC_GPIO_IN_DATA bit 0 is the input state of GPIO16. */
    if( addr == 0x8c ) {
        s->reg[addr / 4] = readReg(0x78c) & 1;
        e8_pin_access();
    }

    /* The Arduino SDK polls RTC offset 0x28 while bringing the analog/RF
     * domain out of sleep. This machine does not model RTC sleep, so report
     * the awake status bit to let startup continue. */
    if( addr == 0x1c ) return rtc_count();
    if( addr == 0x28 ) return s->reg[addr / 4] | 1;

    return s->reg[addr / 4];
}

static void esp8266_rtc_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Esp8266RtcState *s = ESP8266_RTC(opaque);
    if( size != 4 || (addr & 3) || addr / 4 >= ARRAY_SIZE(s->reg) )
        return;

    qemu_log_mask(LOG_ESP_MMIO, "[rtc] %.6f %02x = %x\n", getQemu_ns() / 1e9, (int)addr, (int)value);
    s->reg[addr / 4] = value;
    /* Bit 20 starts a sleep. The SDK also uses short ones of a few ms at the
     * start and before a deep sleep; these return at once here. Only the deep
     * sleep sets bit 5 of register 0x44. */
    if( addr == 0x08 && (value & BIT(20)) && (s->reg[0x44 / 4] & BIT(5)) ) {
        deep_sleep(s);
        return;
    }
    /* RTC_GPIO_OUT and RTC_GPIO_ENABLE control the module's GPIO16 pad. */
    if( addr == 0x68 || addr == 0x74 || addr == 0xa0 ) {
        writeReg(0x700 + addr, value);
        e8_pin_access();
    }
}

static const MemoryRegionOps esp8266_rtc_ops = {
    .read = esp8266_rtc_read,
    .write = esp8266_rtc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

void esp8266_rtc_reset(Esp8266RtcState *s)
{
    uint32_t store[4];

    /* The four RTC_STORE registers (0x30-0x3c) survive all but a power-on
     * and the RST pin (esp8266_link.c);
     * the SDK finds the reason of the reset there. */
    memcpy(store, &s->reg[0x30 / 4], sizeof(store));
    memset(s->reg, 0, sizeof(s->reg));
    memcpy(&s->reg[0x30 / 4], store, sizeof(store));
    memset(s->wdt_reg, 0, sizeof(s->wdt_reg));
    s->sleeping = false;
    timer_del(s->wake);
    timer_del(s->wdt);
    /* Boot ROM reset cause. RTC_STATE1 (0x14), bits 3:0, holds the hardware
     * reset code (1 = power-on, per components/esp8266/include/esp8266/
     * rtc_register.h). Offset 0x08 is set to 6 as observed during boot; its
     * meaning is not identified yet. */
    s->reg[0x08 / 4] = 6;
    s->reg[0x14 / 4] = s->reset_cause ? s->reset_cause : 1;
    if (s->reset_cause == 4) {
        s->reset_cause = 2;     /* a later restart is not the watchdog's */
    }
}

static void esp8266_rtc_init(Object *obj)
{
    Esp8266RtcState *s = ESP8266_RTC(obj);

    memory_region_init_io(&s->iomem, obj, &esp8266_rtc_ops, s, "esp8266.rtc", ESP8266_RTC_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    memory_region_init_io(&s->wdt_iomem, obj, &wdt_ops, s, "esp8266.wdt", ESP8266_WDT_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->wdt_iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->wdt_irq);
    s->wake = timer_new_ns(QEMU_CLOCK_VIRTUAL, wake_cb, s);
    s->wdt = timer_new_ns(QEMU_CLOCK_VIRTUAL, wdt_cb, s);
}

static const TypeInfo esp8266_rtc_info = {
    .name = TYPE_ESP8266_RTC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp8266RtcState),
    .instance_init = esp8266_rtc_init,
};

static void esp8266_rtc_register_types(void)
{
    type_register_static(&esp8266_rtc_info);
}

type_init(esp8266_rtc_register_types)
