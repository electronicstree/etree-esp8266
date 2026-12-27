/*
 * Helpers used by the ESP8266 device models: virtual time, APB clock and the
 * hand-over of pin registers. The device models started as SimulIDE's
 * (github.com/Arcachofo/qemu_qt, GPL-2.0-or-later) and call these functions.
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ESP8266_HOST_H
#define ESP8266_HOST_H

#include "qemu/timer.h"
#include "qemu/log.h"

/* Extra log groups, switched on with the environment variable ESP8266_LOG
 * (letters: m registers, i interrupts, w Wi-Fi, s scan). */
#define LOG_ESP_MMIO  (1u << 25)
#define LOG_ESP_IRQ   (1u << 26)
#define LOG_ESP_WIFI  (1u << 27)
#define LOG_ESP_SCAN  (1u << 28)

typedef void (*SimuApbFreqObserver)(void *opaque, uint32_t apb_hz);

static inline uint64_t getQemu_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

uint32_t esp8266_sar_sample(void);
/* A pin register access takes this long on the I/O bus (with the memw before
 * it). Fitted to the core's software I2C, whose delays were measured on real
 * chips; as a normal 16 ns instruction 400 kHz became 540 kHz. */
#define E8_PIN_ACCESS_NS 120
void e8_pin_access(void);
void e8_cpu_speed(uint32_t cpu_hz);
void e8_host_sleep(bool on);     /* deep sleep: all pins float, GPIO16 high; off: GPIO16 low */
uint64_t readReg(uint64_t addr);
void writeReg(uint64_t addr, uint64_t value);
void updtSimuFreq(uint32_t cpu_hz, uint32_t apb_hz);
uint32_t simuGetApbFreq(void);
void simuSetApbFreq(uint32_t apb_hz);
void simuApbFreqRegister(SimuApbFreqObserver cb, void *opaque);
void simuApbFreqUnregister(SimuApbFreqObserver cb, void *opaque);

/* Extra access points: none yet */
static inline size_t qemu_wifi_ap_option_count(void) { return 0; }
static inline const char *qemu_wifi_ap_option_get(size_t i) { return ""; }

#endif
