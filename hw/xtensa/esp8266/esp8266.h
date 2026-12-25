#pragma once

#include "hw/core/hw-error.h"
#include "hw/core/boards.h"
#include "hw/core/sysbus.h"
#include "target/xtensa/cpu.h"
#include "esp8266_iomux.h"
#include "esp8266_rtc.h"
#include "esp8266_i2c.h"
#include "esp8266_dport.h"
#include "esp8266_spi.h"
#include "esp8266_wifi.h"

#define TYPE_ESP8266_MACHINE MACHINE_TYPE_NAME("esp8266")

OBJECT_DECLARE_SIMPLE_TYPE(Esp8266MachineState, ESP8266_MACHINE)

struct Esp8266MachineState {
    MachineState parent;
    XtensaCPU *cpu;
    DeviceState *uart[2];
    DeviceState *gpio;
    Esp8266DportState dport;
    Esp8266IomuxState iomux;
    Esp8266RtcState rtc;
    Esp8266I2CState i2c;
    Esp8266SpiState spi;
    Esp8266WdevState wdev;
    Esp8266WifiState *wifi;
    uint32_t fw_entry;
};
