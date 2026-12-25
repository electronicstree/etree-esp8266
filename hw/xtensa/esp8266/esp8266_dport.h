#pragma once

#include "hw/core/hw-error.h"
#include "hw/core/sysbus.h"

#define TYPE_ESP8266_DPORT "dport.esp8266"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266DportState, ESP8266_DPORT)

#define ESP8266_DPORT_BASE 0x3ff00000
#define ESP8266_DPORT_SIZE 0x10000

struct Esp8266DportState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    uint32_t reg[0x40];
    uint32_t chip_id;
};

bool esp8266_dport_nmi_source(void);
void esp8266_dport_reset(Esp8266DportState *s);
