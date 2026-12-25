/*
 * Lockstep link between the ESP8266 machine and the circuit simulator.
 *
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef ESP8266_LINK_H
#define ESP8266_LINK_H

#include "esp8266.h"

bool e8_linked(void);
int e8_board_pin(int gpio);             /* 0 = not on this module */
void e8_push(int type, uint32_t a, uint32_t b, uint32_t c, uint32_t r);
uint32_t e8_call(int type, uint32_t a, uint32_t b, uint32_t c);
void e8_link_init(Esp8266MachineState *ms, const char *cmd);
void e8_link_start(void);
void e8_link_reset(void);
bool e8_option(const char *cmd, const char *name, char *to, size_t size);
void G_NORETURN G_GNUC_PRINTF(1, 2) e8_fail(const char *fmt, ...);

/* esp8266_host.c */
void e8_host_reset(void);
void e8_host_resend(void);
void e8_host_input(int gpio, int level);
void e8_host_levels(uint32_t mask);
void e8_host_adc(uint32_t value);
void e8_host_slice(void);
int e8_uart_tx_pin(int uart);

#endif
