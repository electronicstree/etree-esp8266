# etree-rom

Replacement for the boot ROM of the ESP8266, for the ESP8266 machine in QEMU. Copyright (c) 2026 electronicstree.com, MIT.
`gcc/`: arithmetic functions of GCC 10.3 libgcc, GPL-3.0 with the GCC Runtime Library Exception.

It contains no code of Espressif's mask ROM. Sources of information: the function addresses in the linker script of the
SDK, the headers and sources of ESP8266_RTOS_SDK (Apache-2.0) and of the ESP8266 Arduino core, the way the SDK libraries
call the ROM, published standards, and tests that call a function and look at its result (Rom_Compare).

- `start.S` start, exceptions, interrupts. `rom.c` text, tasks, UART, printf, flash, pins, boot. `crypto.c` MD5, SHA-1,
  HMAC, PBKDF2, RC4, AES. `symbols.txt` addresses. `radio.txt` order of the radio function table.
- `build.py` puts a jump at each address and packs the code into the gaps between them. `python -X utf8 build.py -v`
  also lists the functions that are not made (serial download, SDIO, old timers, heap): they print a message and stop.
- The radio functions do nothing, because the radio is simulated. It is made for the simulation, not for a real chip.
