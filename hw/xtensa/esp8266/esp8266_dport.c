/*
 * ESP8266 DPORT register block (cache/SPI control, MAC address cheat).
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "esp8266_dport.h"
#include "esp8266_host.h"

#define ESP8266_DPORT_SPI       0x03
#define ESP8266_DPORT_MACADDR   0x14

/* DPORT_CTL_REG (0x3ff00014): bit 0 = DOUBLE_CLK, CPU 160 MHz when set,
 * 80 MHz when clear. APB stays at 80 MHz. */
#define ESP8266_DPORT_CTL_OFFSET    0x14
#define ESP8266_DPORT_CTL_DOUBLE    (1U << 0)
#define ESP8266_CPU_80_HZ           80000000U
#define ESP8266_CPU_160_HZ          160000000U
#define ESP8266_APB_HZ              80000000U

static Esp8266DportState *the_dport;

bool esp8266_dport_nmi_source(void)
{
    return the_dport && (the_dport->reg[0] & 0x1e) == 0x0e;
}

static uint64_t esp8266_dport_read(void *opaque, hwaddr addr, unsigned size)
{
    Esp8266DportState *s = ESP8266_DPORT(opaque);

    if ((addr & 3) || size != 4) {
        return 0;
    }
    return s->reg[(addr / 4) % ARRAY_SIZE(s->reg)];
}

static void esp8266_dport_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Esp8266DportState *s = ESP8266_DPORT(opaque);

    if ((addr & 3) || size != 4) {
        return;
    }

    unsigned reg = (addr / 4) % ARRAY_SIZE(s->reg);
    uint32_t old = s->reg[reg];
    s->reg[reg] = value;
    if (reg == ESP8266_DPORT_SPI && (value & 1)) {
        /* The cache/SPI operation completes synchronously in this model. */
        s->reg[reg] |= 2;
    }

    if (addr == 0x28) {
        writeReg(0xe28, value);
    }
    /* Only a change of DOUBLE_CLK alters the CPU clock */
    if (addr == ESP8266_DPORT_CTL_OFFSET &&
        ((old ^ value) & ESP8266_DPORT_CTL_DOUBLE)) {
        uint32_t cpu_hz = (value & ESP8266_DPORT_CTL_DOUBLE)
                          ? ESP8266_CPU_160_HZ : ESP8266_CPU_80_HZ;
        updtSimuFreq(cpu_hz, ESP8266_APB_HZ);
    }
}

static const MemoryRegionOps esp8266_dport_ops = {
    .read = esp8266_dport_read,
    .write = esp8266_dport_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

void esp8266_dport_reset(Esp8266DportState *s)
{
    memset(s->reg, 0, sizeof(s->reg));
    updtSimuFreq(ESP8266_CPU_80_HZ, ESP8266_APB_HZ);    /* a reset ends 160 MHz */
    /* last three bytes of the MAC address: one per part (option id=) */
    s->reg[ESP8266_DPORT_MACADDR + 0] = 0x00234567 | (s->chip_id << 24);
    s->reg[ESP8266_DPORT_MACADDR + 1] = 0x89ab0000 | ((s->chip_id >> 8) & 0xffff);
    s->reg[ESP8266_DPORT_MACADDR + 2] = 0x00008000;
}

static void esp8266_dport_init(Object *obj)
{
    Esp8266DportState *s = ESP8266_DPORT(obj);

    the_dport = s;
    memory_region_init_io(&s->iomem, obj, &esp8266_dport_ops, s,
                          "esp8266.dport", ESP8266_DPORT_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static const TypeInfo esp8266_dport_info = {
    .name = TYPE_ESP8266_DPORT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp8266DportState),
    .instance_init = esp8266_dport_init,
};

static void esp8266_dport_register_types(void)
{
    type_register_static(&esp8266_dport_info);
}

type_init(esp8266_dport_register_types)
