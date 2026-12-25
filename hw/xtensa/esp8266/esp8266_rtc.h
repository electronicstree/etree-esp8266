#pragma once

#include "hw/core/hw-error.h"
#include "hw/core/sysbus.h"

#define TYPE_ESP8266_RTC "rtc.esp8266"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266RtcState, ESP8266_RTC)

#define ESP8266_RTC_BASE 0x60000700
#define ESP8266_RTC_SIZE 0x100

struct Esp8266RtcState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    uint32_t reset_cause;       /* 0 before the first reset, then 2 */
    uint32_t reg[0x40];
};

void esp8266_rtc_reset(Esp8266RtcState *s);
