/*
 * ESP8266 HSPI (SPI1) as a master: every byte is clocked in the circuit while
 * the guest waits. Register facts: SDK spi_register.h and SimulIDE's model.
 * Without a link MISO reads what MOSI sent (a wire between the two pins).
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "esp8266_hspi.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "e8link.h"

enum { R_CMD = 0x00 / 4, R_ADDR = 0x04 / 4, R_CTRL = 0x08 / 4, R_CLOCK = 0x18 / 4, R_USER = 0x1c / 4,
       R_USER1 = 0x20 / 4, R_USER2 = 0x24 / 4, R_PIN = 0x2c / 4, R_SLAVE = 0x30 / 4, R_W0 = 0x40 / 4 };

static uint32_t hspi_mode(Esp8266HspiState *s)
{
    uint32_t clk = s->reg[R_CLOCK], hz = 80000000;
    bool cpol = s->reg[R_PIN] & BIT(29), edge = s->reg[R_USER] & BIT(7);

    if (!(clk & BIT(31))) {
        hz /= (extract32(clk, 18, 13) + 1) * (extract32(clk, 12, 6) + 1);
    }
    return cpol | ((edge ^ cpol) << 1) | (s->reg[R_CTRL] & BIT(26) ? 4 : 0) | (MAX(hz / 1000, 1) << 8);
}

static uint8_t hspi_byte(uint32_t mode, uint8_t v)
{
    return e8_linked() ? e8_call(E32_EV_SPI, 0, (uint32_t)v << 8, mode) : v;
}

static void hspi_run(Esp8266HspiState *s)
{
    uint32_t user = s->reg[R_USER], user1 = s->reg[R_USER1], mode = hspi_mode(s);
    uint32_t out = user & BIT(27) ? (extract32(user1, 17, 9) + 8) / 8 : 0;
    uint32_t in = user & BIT(28) ? (extract32(user1, 8, 9) + 8) / 8 : 0;
    bool duplex = user & BIT(0), cs = (user & (BIT(4) | BIT(5))) && !(s->reg[R_PIN] & BIT(0));
    uint8_t *w = (uint8_t *)&s->reg[R_W0], *tx = w + (user & BIT(25) ? 32 : 0), *rx = w + (user & BIT(24) ? 32 : 0);
    uint8_t got[64], *lim = w + 64;
    uint32_t n = 0;

    if (cs) {
        e8_push(E32_EV_SPI, 0, 1, mode, 0);
    }
    if (user & BIT(31)) {       /* command phase */
        for (uint32_t i = 0; i < (extract32(s->reg[R_USER2], 28, 4) + 8) / 8; i++) {
            hspi_byte(mode, s->reg[R_USER2] >> (8 * i));
        }
    }
    if (user & BIT(30)) {       /* address phase, from the top bits */
        for (uint32_t i = 0; i < (extract32(user1, 26, 6) + 8) / 8; i++) {
            hspi_byte(mode, s->reg[R_ADDR] >> (24 - 8 * i));
        }
    }
    if (user & BIT(29)) {
        for (uint32_t i = 0; i < (extract32(user1, 0, 8) + 8) / 8; i++) {
            hspi_byte(mode, 0xff);
        }
    }
    for (uint32_t i = 0; i < out && tx + i < lim; i++) {
        uint8_t r = hspi_byte(mode, tx[i]);

        if (duplex && n < sizeof(got)) {
            got[n++] = r;
        }
    }
    if (!duplex || !out) {
        while (n < in && n < sizeof(got)) {
            got[n++] = hspi_byte(mode, 0xff);
        }
    }
    if (duplex || in) {
        for (uint32_t i = 0; i < n && rx + i < lim; i++) {
            rx[i] = got[i];
        }
    }
    if (cs) {
        e8_push(E32_EV_SPI, 0, 1 | (1u << 10), mode, 0);
    }
    s->reg[R_CMD] &= ~BIT(18);
    s->reg[R_SLAVE] |= BIT(4);
}

static uint64_t hspi_read(void *opaque, hwaddr addr, unsigned size)
{
    Esp8266HspiState *s = opaque;

    return s->reg[addr / 4];
}

static void hspi_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Esp8266HspiState *s = opaque;

    s->reg[addr / 4] = value;
    if (addr / 4 == R_CMD && (value & BIT(18))) {
        hspi_run(s);
    }
}

static const MemoryRegionOps hspi_ops = {
    .read = hspi_read,
    .write = hspi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hspi_reset(DeviceState *dev)
{
    memset(ESP8266_HSPI(dev)->reg, 0, sizeof(ESP8266_HSPI(dev)->reg));
}

static void hspi_init(Object *obj)
{
    Esp8266HspiState *s = ESP8266_HSPI(obj);

    memory_region_init_io(&s->iomem, obj, &hspi_ops, s, "esp8266.hspi", 0x100);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static void hspi_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), hspi_reset);
}

static const TypeInfo hspi_info = {
    .name = TYPE_ESP8266_HSPI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp8266HspiState),
    .instance_init = hspi_init,
    .class_init = hspi_class_init,
};

static void hspi_register_types(void)
{
    type_register_static(&hspi_info);
}

type_init(hspi_register_types)
