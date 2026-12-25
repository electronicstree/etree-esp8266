/* ESP8266 UART. Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "hw/core/sysbus.h"
#include "qemu/timer.h"

#define TYPE_ESP8266_UART "uart.esp8266"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266UartState, ESP8266_UART)

struct Esp8266UartState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer tx_timer, rx_timer;
    uint32_t reg[0x20];
    uint8_t rx[128], tx[128];
    unsigned rx_head, rx_count, tx_head, tx_count;
    unsigned index;
};

uint32_t esp8266_uart_baud(int index);
void esp8266_uart_rx(Esp8266UartState *s, uint8_t c);
