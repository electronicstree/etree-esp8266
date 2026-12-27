xtensa_ss = ss.source_set()
xtensa_ss.add(files(
  'mx_pic.c',
  'pic_cpu.c',
  'xtensa_memory.c',
))
xtensa_ss.add(when: 'CONFIG_ESP8266', if_true: files(
  'esp8266/esp8266.c', 'esp8266/esp8266_dport.c', 'esp8266/esp8266_frc1.c', 'esp8266/esp8266_gpio.c',
  'esp8266/esp8266_host.c', 'esp8266/esp8266_hspi.c', 'esp8266/esp8266_link.c', 'esp8266/esp8266_i2c.c', 'esp8266/esp8266_iomux.c', 'esp8266/esp8266_rtc.c',
  'esp8266/esp8266_spi.c', 'esp8266/esp8266_uart.c', 'esp8266/esp8266_wifi.c', 'esp8266/esp_wifi_net.c',
  'esp8266/esp_wifi_packet.c', 'esp8266/esp_wifi_wpa.c'))
xtensa_ss.add(when: 'CONFIG_XTENSA_SIM', if_true: files('sim.c'))
xtensa_ss.add(when: 'CONFIG_XTENSA_VIRT', if_true: files('virt.c'))
xtensa_ss.add(when: 'CONFIG_XTENSA_XTFPGA', if_true: files('xtfpga.c'))

hw_arch += {'xtensa': xtensa_ss}
