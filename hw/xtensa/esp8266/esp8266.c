/*
 * ESP8266 (Xtensa LX106) machine. Started from SimulIDE's esp8266-simul
 * machine (github.com/Arcachofo/qemu_qt, commit 2565115b71), changed by
 * electronicstree.com, 2026: own UART, no SimulIDE bridge, QEMU 11.
 *
 * -kernel <sketch .bin> -bios <64 KB mask ROM>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/hw-error.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/sysbus.h"
#include "hw/xtensa/xtensa_memory.h"
#include "hw/core/qdev-properties.h"
#include "esp_wifi_wpa.h"
#include "esp8266_gpio.h"
#include "esp8266_frc1.h"
#include "esp8266.h"
#include "esp8266_uart.h"
#include "hw/core/or-irq.h"
#include "system/reset.h"
#include "system/system.h"
#include "target/xtensa/cpu.h"
#include "hw/misc/unimp.h"
#include "core-lx106/core-isa.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "esp8266_hspi.h"
#include "system/address-spaces.h"
#include "net/net.h"
#include "esp_wifi_net.h"
#include "qemu/bswap.h"

#define TYPE_ESP8266_CPU    XTENSA_CPU_TYPE_NAME("lx106")

/* The user application is loaded at the start of the IRAM, there is
 * no boot ROM in the machine. */
#define ESP8266_IRAM_BASE   0x40000000
#define ESP8266_IROM_BASE   0x40200000
#define ESP8266_IROM_SIZE   0x100000
#define ESP8266_ROM_BASE    0x40000000
#define ESP8266_ROM_SIZE    0x10000

#define ESP8266_UART0_BASE  0x60000000
#define ESP8266_UART1_BASE  0x60000f00

#define ESP8266_GPIO_BASE   0x60000300
#define ESP8266_FRC_BASE    0x60000600

static void load_file(const char *name, const char *what, uint8_t *to, gsize min, gsize max)
{
    g_autofree char *data = NULL;
    g_autoptr(GError) err = NULL;
    gsize len = 0;

    /* Windows gives the arguments in the system's code page, glib wants UTF-8 */
    g_autofree char *utf8 = name ? g_locale_to_utf8(name, -1, NULL, NULL, NULL) : NULL;

    if (!name || !g_file_get_contents(utf8 ? utf8 : name, &data, &len, &err)) {
        e8_fail("%s: %s", what, name ? err->message : "no file given");
    }
    if (len < min || len > max) {
        e8_fail("%s: wrong size (%" G_GSIZE_FORMAT " bytes): %s", what, len, name);
    }
    memcpy(to, data, len);
}

static void stop_cb(void *opaque)
{
    fflush(stdout);
    fprintf(stderr, "stopped at the end of the test time\n");
    exit(0);
}

/* ESP8266_LOG: see esp8266_host.h, ESP8266_STOP=<simulated seconds>: test runs */
static void log_groups(void)
{
    const char *e = getenv("ESP8266_STOP");

    if (e) {
        timer_mod(timer_new_ms(QEMU_CLOCK_VIRTUAL, stop_cb, NULL), atoi(e) * 1000);
    }
    e = getenv("ESP8266_LOG");

    if (e) {
        qemu_loglevel |= (strchr(e, 'm') ? LOG_ESP_MMIO : 0) | (strchr(e, 'i') ? LOG_ESP_IRQ : 0) |
                         (strchr(e, 'w') ? LOG_ESP_WIFI : 0) | (strchr(e, 's') ? LOG_ESP_SCAN : 0);
    }
}

static void esp8266_reset(void *opaque)
{
    Esp8266MachineState *ms = opaque;

    cpu_reset(CPU(ms->cpu));
    e8_host_reset();
    esp8266_dport_reset(&ms->dport);
    esp8266_iomux_reset(&ms->iomux);
    esp8266_rtc_reset(&ms->rtc);
    esp8266_i2c_reset(&ms->i2c);
    esp8266_wdev_reset(&ms->wdev);
    esp8266_spi_reset(&ms->spi);
    /* UARTs are created after the first call from machine init, so skip
     * them until they exist. */
    for (int i = 0; i < 2; ++i) {
        if (ms->uart[i]) device_cold_reset(ms->uart[i]);
    }

    /* cpu_reset() set PC to the mask ROM reset vector (VECBASE + 0x80). The
     * ROM initialises DRAM and peripherals, then boots the flash image. The
     * SPI AHB cache is enabled here so IROM code (flash offset N at
     * 0x40200000 + N) can be fetched. */
    ms->spi.reg[ESP8266_SPI_FLASH_CTRL] |= ESP8266_SPI_FLASH_CTRL_ENABLE_AHB;
    memory_region_set_enabled(&ms->spi.cache, true);
    if (e8_linked()) {
        e8_link_reset();
    } else {
        xtensa_runstall(&ms->cpu->env, false);
        e8_host_resend();
    }
}

static void esp8266_machine_init(MachineState *machine)
{
    Esp8266MachineState *ms = ESP8266_MACHINE(machine);

    ms->cpu = XTENSA_CPU(cpu_create(machine->cpu_type));
    ms->cpu->env.sregs[PRID] = 0;
    ms->fw_entry = ESP8266_IRAM_BASE;
    //updtCpuFreqHz(80000000);
    updtSimuFreq(80000000, 80000000);
    log_groups();
    e8_link_init(ms, machine->kernel_cmdline);

    /* Peripheral devices are created and realized before the first
     * esp8266_reset() below: their instance_init builds the MMIO regions,
     * timers and backing stores that the reset helpers touch. Address
     * mapping happens later, next to the other window mappings. */
    object_initialize_child( OBJECT(machine), "dport", &ms->dport, TYPE_ESP8266_DPORT);
    {
        char id[16];

        ms->dport.chip_id = e8_option(machine->kernel_cmdline, "id", id, sizeof(id)) ?
                            strtoul(id, NULL, 16) & 0xffffff : 0xcdef01;
    }
    object_initialize_child( OBJECT(machine), "iomux", &ms->iomux, TYPE_ESP8266_IOMUX);
    object_initialize_child( OBJECT(machine), "rtc"  , &ms->rtc  , TYPE_ESP8266_RTC);
    object_initialize_child( OBJECT(machine), "i2c"  , &ms->i2c  , TYPE_ESP8266_I2C);
    object_initialize_child( OBJECT(machine), "spi"  , &ms->spi  , TYPE_ESP8266_SPI);
    object_initialize_child( OBJECT(machine), "wdev" , &ms->wdev , TYPE_ESP8266_WDEV);
    ms->wdev.ms = ms;
    sysbus_realize( SYS_BUS_DEVICE(&ms->dport), &error_fatal);
    sysbus_realize( SYS_BUS_DEVICE(&ms->iomux), &error_fatal);
    sysbus_realize( SYS_BUS_DEVICE(&ms->rtc)  , &error_fatal);
    sysbus_realize( SYS_BUS_DEVICE(&ms->i2c)  , &error_fatal);
    sysbus_realize( SYS_BUS_DEVICE(&ms->spi)  , &error_fatal);
    sysbus_realize( SYS_BUS_DEVICE(&ms->wdev) , &error_fatal);

    /* The lx106 config defines two reset vectors: RESET0 at 0x50000000
     * (unmapped) and RESET1 at 0x40000080 (ROM).  cpu_reset() selects
     * between them via env->static_vectors, so we must call this before
     * the first reset. */
    xtensa_select_static_vectors(&ms->cpu->env, 1);

    qemu_register_reset(esp8266_reset, ms);
    /* Need MMU initialized prior to ELF loading,
     * so that ELF gets loaded into virtual addresses */
    esp8266_reset(ms);

    /* Create the local memories described by the LX106 core config. */
    xtensa_create_memory_regions(&ms->cpu->env.config->instrom, "esp8266.instrom", get_system_memory());
    xtensa_create_memory_regions(&ms->cpu->env.config->instram, "esp8266.instram", get_system_memory());
    xtensa_create_memory_regions(&ms->cpu->env.config->datarom, "esp8266.datarom", get_system_memory());
    xtensa_create_memory_regions(&ms->cpu->env.config->dataram, "esp8266.dataram", get_system_memory());
    xtensa_create_memory_regions(&ms->cpu->env.config->sysrom , "esp8266.sysrom" , get_system_memory());
    xtensa_create_memory_regions(&ms->cpu->env.config->sysram , "esp8266.sysram" , get_system_memory());

    memory_region_add_subregion(get_system_memory(), ESP8266_DPORT_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->dport), 0));

    /* The LX106 core reports an XLMI data RAM at 0x3ff00000 (256 KiB).  The
     * lower 64 KiB of that range collides with the DPORT peripheral, so the
     * remaining gap (0x3ff10000..0x3ff3ffff) is mapped here as RAM.  The SDK
     * firmware accesses it early during startup (e.g. 0x3ff20c00) and stalls
     * with an unaligned/PIF error if it is left unmapped. */
    {
        static MemoryRegion xlmigap;
        memory_region_init_ram(&xlmigap, NULL, "esp8266.xlmi-gap", 0x30000, &error_abort);
        memory_region_add_subregion(get_system_memory(), 0x3ff10000, &xlmigap);
    }

    /* -kernel: the sketch's .bin (flash offset 0), -bios: the 64 KB mask ROM */
    {
        char mb[8];
        int size = e8_option(machine->kernel_cmdline, "flash", mb, sizeof(mb)) ? atoi(mb) : 4;

        ms->spi.flash_code = size == 1 ? 0x14 : size == 2 ? 0x15 : 0x16;
        load_file(machine->kernel_filename, "firmware (-kernel)", ms->spi.flash_image, 1,
                  (gsize)(1 << (ms->spi.flash_code - 0x14)) * MiB);
    }
    if (ms->spi.flash_image[0] != 0xe9) {
        e8_fail("the firmware is not an ESP8266 .bin file (no 0xE9 at the start)");
    }
    {
        g_autofree uint8_t *rom = g_malloc0(ESP8266_ROM_SIZE);

        load_file(machine->firmware, "boot ROM (-bios)", rom, ESP8266_ROM_SIZE, ESP8266_ROM_SIZE);
        rom_add_blob_fixed("esp8266.rom", rom, ESP8266_ROM_SIZE, ESP8266_ROM_BASE);
    }

    /* UART0 and UART1 share interrupt 5 */
    {
        DeviceState *orgate = qdev_new(TYPE_OR_IRQ);

        object_property_set_int(OBJECT(orgate), "num-lines", 2, &error_fatal);
        qdev_realize_and_unref(orgate, NULL, &error_fatal);
        qdev_connect_gpio_out(orgate, 0, xtensa_get_extints(&ms->cpu->env)[5]);
        for (int i = 0; i < 2; ++i) {
            ms->uart[i] = qdev_new(TYPE_ESP8266_UART);
            ESP8266_UART(ms->uart[i])->index = i;
            sysbus_realize_and_unref(SYS_BUS_DEVICE(ms->uart[i]), &error_fatal);
            memory_region_add_subregion(get_system_memory(), i ? ESP8266_UART1_BASE : ESP8266_UART0_BASE,
                                        sysbus_mmio_get_region(SYS_BUS_DEVICE(ms->uart[i]), 0));
            sysbus_connect_irq(SYS_BUS_DEVICE(ms->uart[i]), 0, qdev_get_gpio_in(orgate, i));
        }
    }

    /* GPIO */
    DeviceState *gpio = qdev_new(TYPE_ESP8266_GPIO);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(gpio), &error_fatal);
    memory_region_add_subregion(get_system_memory(), ESP8266_GPIO_BASE, sysbus_mmio_get_region(SYS_BUS_DEVICE(gpio), 0));
    /* GPIO interrupt output is extint 4 (ETS_GPIO_INUM). The GPIO model
     * latches edge/level events from the SimulIDE input notification. */
    sysbus_connect_irq(SYS_BUS_DEVICE(gpio), 0,
                       xtensa_get_extints(&ms->cpu->env)[4]);
    ms->gpio = gpio;

    /* SPI flash controller: register interface plus an AHB cache window at
     * 0x40200000 that mirrors the flash image. */
    memory_region_add_subregion(get_system_memory(), ESP8266_SPI0_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->spi), 0));
    memory_region_add_subregion(get_system_memory(), ESP8266_IROM_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->spi), 1));

    /* FRC1 is a 23-bit countdown timer; external input 7 maps to IRQ 9.
     * FRC2 is the up-counter with the alarm that drives the SDK's os_timer
     * queue (ETS_FRC2_INUM = IRQ 10, external input 8). */
    DeviceState *frc = qdev_new(TYPE_ESP8266_FRC1);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(frc), &error_fatal);
    sysbus_connect_irq(SYS_BUS_DEVICE(frc), 0, xtensa_get_extints(&ms->cpu->env)[7]);
    sysbus_connect_irq(SYS_BUS_DEVICE(frc), 1, xtensa_get_extints(&ms->cpu->env)[8]);
    sysbus_connect_irq(SYS_BUS_DEVICE(&ms->rtc), 0, xtensa_get_extints(&ms->cpu->env)[6]);
    sysbus_connect_irq(SYS_BUS_DEVICE(frc), 2, xtensa_get_extints(&ms->cpu->env)[12]);
    /* UART0 occupies 0x60000000..0x600001e3 and does not overlap the FRC
     * block at 0x60000600; the explicit priority is defensive only. */
    memory_region_add_subregion_overlap(get_system_memory(), ESP8266_FRC_BASE, sysbus_mmio_get_region(SYS_BUS_DEVICE(frc), 0), 2);

    /* Peripheral windows touched by the ROM during initialization. */
    memory_region_add_subregion(get_system_memory(), ESP8266_IOMUX_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->iomux), 0));

    memory_region_add_subregion(get_system_memory(), ESP8266_RTC_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->rtc), 0));
    memory_region_add_subregion_overlap(get_system_memory(), ESP8266_WDT_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->rtc), 1), 1);

    memory_region_add_subregion(get_system_memory(), ESP8266_I2C_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->i2c), 0));

    memory_region_add_subregion(get_system_memory(), ESP8266_WDEV_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->wdev), 0));

    memory_region_add_subregion_overlap(get_system_memory(), ESP8266_WIFI_RF_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->wdev), 1), 1);

    memory_region_add_subregion(get_system_memory(), ESP8266_WIFI_PHY_BASE,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->wdev), 2));

    /* Wi-Fi MAC */
    {
        DeviceState *nic = qdev_new(TYPE_ESP8266_WIFI);

        ms->wifi = ESP8266_WIFI(nic);
        ms->wifi->ms = ms;
        qemu_configure_nic_device(nic, true, NULL);
        {
            /* wifi=0: no networks; ssid=<name in hex digits> */
            char v[80], name[40] = "";
            bool off = e8_option(machine->kernel_cmdline, "wifi", v, sizeof(v)) && v[0] == '0';

            if (e8_option(machine->kernel_cmdline, "ssid", v, sizeof(v))) {
                for (int i = 0; i < 32 && v[2 * i] && v[2 * i + 1]; i++) {
                    char hex[3] = { v[2 * i], v[2 * i + 1], 0 };

                    name[i] = strtoul(hex, NULL, 16);
                }
            }
            esp_wifi_net_access_points(off, name);
        }
        {
            /* pass=<password in hex digits>, WPA2; empty = open network */
            char v[140], pass[65] = "";

            if (e8_option(machine->kernel_cmdline, "pass", v, sizeof(v))) {
                for (int i = 0; i < 64 && v[2 * i] && v[2 * i + 1]; i++) {
                    char hex[3] = { v[2 * i], v[2 * i + 1], 0 };

                    pass[i] = strtoul(hex, NULL, 16);
                }
            }
            esp_wpa_set_password(pass);
        }
        sysbus_realize_and_unref(SYS_BUS_DEVICE(nic), &error_fatal);
    }

    {
        DeviceState *hspi = qdev_new(TYPE_ESP8266_HSPI);

        sysbus_realize_and_unref(SYS_BUS_DEVICE(hspi), &error_fatal);
        memory_region_add_subregion(get_system_memory(), 0x60000100,
                                    sysbus_mmio_get_region(SYS_BUS_DEVICE(hspi), 0));
    }
    create_unimplemented_device("esp8266.sdio", 0x60000e00, 0x100);

    ms->fw_entry = ESP8266_IRAM_BASE;
    /* The ROM boots the flash image; re-run the full reset so cpu_reset()
     * puts the CPU back into kernel mode (the earlier esp8266_reset() call
     * ran before the ROM was loaded). */
    esp8266_reset(ms);
    e8_link_start();
}

static void esp8266_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    mc->desc = "Espressif ESP8266 machine";
    mc->init = esp8266_machine_init;
    mc->max_cpus = 1;
    mc->default_cpus = 1;
    mc->default_ram_size = 0;
    mc->default_cpu_type = TYPE_ESP8266_CPU;
}

static const TypeInfo esp8266_info = {
    .name = TYPE_ESP8266_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(Esp8266MachineState),
    .class_init = esp8266_machine_class_init,
};

static void esp8266_machine_type_init(void)
{
    type_register_static(&esp8266_info);
}

type_init(esp8266_machine_type_init);
