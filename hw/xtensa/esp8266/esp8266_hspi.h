/* ESP8266 HSPI (SPI1) master. Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "hw/core/sysbus.h"

#define TYPE_ESP8266_HSPI "spi.esp8266.hspi"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266HspiState, ESP8266_HSPI)

struct Esp8266HspiState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    uint32_t reg[64];
};
