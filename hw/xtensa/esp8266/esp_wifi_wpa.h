/*
 * WPA2-PSK (Wi-Fi with a password) for the virtual access point and the
 * virtual station. All frames between the chip's MAC and them pass here.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ESP_WIFI_WPA_H
#define ESP_WIFI_WPA_H

#include "esp_wifi_net.h"

/* pass: of the first access point, and what the station uses to join the
 * chip's soft-AP. Empty = open network. */
void esp_wpa_set_password(const char *pass);
void esp_wpa_reset(EspWifiNetState *s);
/* false: the frame was for this module (or must be thrown away) */
bool esp_wpa_from_chip(EspWifiNetState *s, mac80211_frame *frame);
/* false: do not deliver the frame now; it may have been kept for later */
bool esp_wpa_to_chip(EspWifiNetState *s, mac80211_frame *frame);

#endif
