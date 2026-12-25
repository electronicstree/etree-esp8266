/*
 * ESP8266 UART0 / UART1: 128-byte FIFOs, bytes leave at the programmed baud
 * rate. Text of UART0 goes to stdout, UART1 to stderr (no link yet).
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/irq.h"
#include "esp8266_uart.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "e8link.h"

static Esp8266UartState *the_uart[2];

enum { R_FIFO, R_RAW, R_ST, R_ENA, R_CLR, R_CLKDIV, R_AUTOBAUD, R_STATUS, R_CONF0, R_CONF1 };
#define INT_RXFULL  BIT(0)
#define INT_TXEMPTY BIT(1)
#define INT_RXTOUT  BIT(8)

static void uart_update(Esp8266UartState *s)
{
    unsigned full = s->reg[R_CONF1] & 0x7f, empty = (s->reg[R_CONF1] >> 8) & 0x7f;

    if (s->rx_count && s->rx_count >= full) {
        s->reg[R_RAW] |= INT_RXFULL;
    }
    if (s->tx_count <= empty) {
        s->reg[R_RAW] |= INT_TXEMPTY;
    }
    qemu_set_irq(s->irq, (s->reg[R_RAW] & s->reg[R_ENA]) != 0);
}

static int64_t uart_byte_ns(Esp8266UartState *s)
{
    uint32_t c = s->reg[R_CONF0], div = MAX(s->reg[R_CLKDIV] & 0xfffff, 1);
    /* half bits: start + data + parity + stop */
    unsigned stop = (c >> 4) & 3;
    unsigned half = 2 + 2 * (5 + ((c >> 2) & 3)) + ((c & 2) ? 2 : 0) + (stop ? stop + 1 : 2);

    return (int64_t)div * half * 25 / 4;    /* 12.5 ns per clock, half bits */
}

uint32_t esp8266_uart_baud(int index)
{
    Esp8266UartState *s = the_uart[index];

    return s ? 80000000 / MAX(s->reg[R_CLKDIV] & 0xfffff, 1) : 115200;
}

/* The next byte starts now */
static void uart_start_byte(Esp8266UartState *s)
{
    int pin = e8_uart_tx_pin(s->index);

    if (e8_linked() && pin >= 0) {
        e8_push(E32_EV_UART_TX, s->index, s->tx[s->tx_head], esp8266_uart_baud(s->index), e8_board_pin(pin));
    }
    timer_mod(&s->tx_timer, getQemu_ns() + uart_byte_ns(s));
}

static void uart_tx_cb(void *opaque)
{
    Esp8266UartState *s = opaque;
    uint8_t c = s->tx[s->tx_head];

    s->tx_head = (s->tx_head + 1) % 128;
    s->tx_count--;
    if (!e8_linked()) {
        fputc(c, s->index ? stderr : stdout);
    }
    if (c == '\n') {
        fflush(s->index ? stderr : stdout);
    }
    if (s->tx_count) {
        uart_start_byte(s);
    }
    uart_update(s);
}

void esp8266_uart_rx(Esp8266UartState *s, uint8_t c)
{
    if (s->rx_count < 128) {
        s->rx[(s->rx_head + s->rx_count++) % 128] = c;
    }
    timer_mod(&s->rx_timer, getQemu_ns() + 2 * uart_byte_ns(s));
    uart_update(s);
}

static void uart_rx_timeout(void *opaque)
{
    Esp8266UartState *s = opaque;

    if (s->rx_count && (s->reg[R_CONF1] & BIT(31))) {
        s->reg[R_RAW] |= INT_RXTOUT;
        uart_update(s);
    }
}

static uint64_t uart_read(void *opaque, hwaddr addr, unsigned size)
{
    Esp8266UartState *s = opaque;
    uint32_t v;

    switch (addr / 4) {
    case R_FIFO:
        if (!s->rx_count) {
            return 0;
        }
        v = s->rx[s->rx_head];
        s->rx_head = (s->rx_head + 1) % 128;
        s->rx_count--;
        return v;
    case R_ST:
        return s->reg[R_RAW] & s->reg[R_ENA];
    case R_CLR:
        return 0;
    case R_STATUS:
        return s->rx_count | (s->tx_count << 16) | BIT(15) | BIT(31);
    default:
        return addr / 4 < ARRAY_SIZE(s->reg) ? s->reg[addr / 4] : 0;
    }
}

static void uart_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Esp8266UartState *s = opaque;

    switch (addr / 4) {
    case R_FIFO:
        if (s->tx_count < 128) {
            s->tx[(s->tx_head + s->tx_count++) % 128] = value;
            if (s->tx_count == 1) {
                uart_start_byte(s);
            }
        }
        break;
    case R_RAW:
    case R_ST:
    case R_STATUS:
        break;
    case R_CLR:
        s->reg[R_RAW] &= ~value;
        break;
    case R_CONF0:
        s->reg[R_CONF0] = value;
        if (value & BIT(17)) {
            s->rx_count = 0;
        }
        if (value & BIT(18)) {
            s->tx_count = 0;
            timer_del(&s->tx_timer);
        }
        break;
    default:
        if (addr / 4 < ARRAY_SIZE(s->reg)) {
            s->reg[addr / 4] = value;
        }
        if (addr / 4 == R_CLKDIV) {
            writeReg(0, 0);
        }
        break;
    }
    uart_update(s);
}

static const MemoryRegionOps uart_ops = {
    .read = uart_read,
    .write = uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void uart_reset(DeviceState *dev)
{
    Esp8266UartState *s = ESP8266_UART(dev);

    memset(s->reg, 0, sizeof(s->reg));
    s->reg[R_CLKDIV] = 694;
    s->reg[R_CONF0] = 0x1c;
    s->reg[R_CONF1] = 0x6060;
    s->rx_count = s->tx_count = 0;
    timer_del(&s->tx_timer);
    timer_del(&s->rx_timer);
    qemu_irq_lower(s->irq);
}

static void uart_realize(DeviceState *dev, Error **errp)
{
    Esp8266UartState *s = ESP8266_UART(dev);

    the_uart[s->index] = s;
}

static void uart_init(Object *obj)
{
    Esp8266UartState *s = ESP8266_UART(obj);

    memory_region_init_io(&s->iomem, obj, &uart_ops, s, "esp8266.uart", 0x80);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    timer_init_ns(&s->tx_timer, QEMU_CLOCK_VIRTUAL, uart_tx_cb, s);
    timer_init_ns(&s->rx_timer, QEMU_CLOCK_VIRTUAL, uart_rx_timeout, s);
}

static void uart_class_init(ObjectClass *klass, const void *data)
{
    DEVICE_CLASS(klass)->realize = uart_realize;
    device_class_set_legacy_reset(DEVICE_CLASS(klass), uart_reset);
}

static const TypeInfo uart_info = {
    .name = TYPE_ESP8266_UART,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp8266UartState),
    .instance_init = uart_init,
    .class_init = uart_class_init,
};

static void uart_register_types(void)
{
    type_register_static(&uart_info);
}

type_init(uart_register_types)
