#pragma once

#include "hw/core/hw-error.h"
#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "net/net.h"
#include "esp_wifi_net.h"

struct Esp8266MachineState;

/* WDEV aperture: Wi-Fi MAC/PHY control block plus the RF and PHY
 * register windows.  Keep its register state separate from DPORT and
 * the AHB SLC (SDIO) block; the SLC is not the Wi-Fi MAC. */
#define TYPE_ESP8266_WDEV "wdev.esp8266"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266WdevState, ESP8266_WDEV)

#define ESP8266_WDEV_BASE 0x3ff20000
#define ESP8266_WDEV_SIZE 0x10000
#define ESP8266_WIFI_RF_BASE 0x60000500
#define ESP8266_WIFI_RF_SIZE 0x100
#define ESP8266_WIFI_PHY_BASE 0x60009800
#define ESP8266_WIFI_PHY_SIZE 0x600

struct Esp8266WdevState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    MemoryRegion rf;
    MemoryRegion phy;
    uint32_t reg[0x4000];
    uint64_t now_base;      /* the microsecond counter starts at a chip reset */
    /* Extint carrying the WDEV line, chosen on the first guest WDEV write
     * (guest code, so the firmware image is mapped). */
    bool irq_route_set;
    int irq_index;
    uint32_t access_count[0x4000];
    uint32_t rf_reg[0x40];
    uint32_t rf_access_count[0x40];
    uint32_t phy_reg[0x180];
    uint32_t phy_access_count[0x180];
    QEMUTimer mac_timer;
    uint64_t mac_epoch_ns;
    bool mac_irq_active;
    struct Esp8266MachineState *ms;
};

void esp8266_wdev_reset(Esp8266WdevState *s);

/* Wi-Fi MAC NIC, created only for "-nic model=esp8266_wifi". */
#define TYPE_ESP8266_WIFI "esp8266_wifi"
OBJECT_DECLARE_SIMPLE_TYPE(Esp8266WifiState, ESP8266_WIFI)

#define ESP8266_WIFI_TX_PENDING_MAX 8

struct Esp8266WifiState {
    SysBusDevice parent_obj;
    NICConf conf;
    EspWifiNetState net;
    struct Esp8266MachineState *ms;
    uint32_t rx_pos;      /* MAC-side RX DMA position (lldesc via +8) */
    bool tx_busy;         /* a frame is on the air */
    uint32_t tx_pending_desc[ESP8266_WIFI_TX_PENDING_MAX];
    unsigned tx_pending_ac[ESP8266_WIFI_TX_PENDING_MAX];
    unsigned tx_pending_head;
    unsigned tx_pending_count;
    QEMUTimer *tx_complete_timer;
};
