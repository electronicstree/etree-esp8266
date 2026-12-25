#pragma once

#include "hw/core/sysbus.h"
#include "hw/core/hw-error.h"

#define TYPE_ESP8266_GPIO "gpio.esp8266"
#define ESP8266_GPIO(obj) OBJECT_CHECK(Esp8266GpioState, (obj), TYPE_ESP8266_GPIO)

typedef struct Esp8266GpioState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    uint32_t gpio_out;
    uint32_t gpio_enable;
    uint32_t gpio_in;
    uint32_t gpio_status;
    uint32_t gpio_pin[16];
} Esp8266GpioState;

void esp8266_gpio_input(uint32_t value);     /* levels of GPIO0-15 changed */
void esp8266_gpio_set_input(Esp8266GpioState *s, uint32_t value);
