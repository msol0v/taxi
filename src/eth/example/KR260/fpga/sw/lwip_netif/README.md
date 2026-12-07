# KR260: Standalone lwIP через SFP 10G, сборка A1

Адрес платы **192.168.100.1/24**, MAC **02:26:00:10:00:01**.
Компьютер подключён напрямую через SFP и имеет **192.168.100.200/24**.
Шлюз для такого соединения не нужен. PS Ethernet, используемый U-Boot для TFTP,
работает независимо от этого интерфейса.

## Загрузка готовых файлов

Нужно обновить **оба** файла из `deploy`: `fpga_sfp_10g.bit` и
`sfp_lwip_ping.elf`. Старый битстрим не содержит диагностического GPIO и
самопроверки; приложение A1 его отвергнет. Контрольные суммы — `deploy/SHA256SUMS`.
Скопируйте файлы в корень вашего TFTP-сервера 10.0.1.116, перезапустите плату,
остановите автозагрузку U-Boot и выполните:

```text
dhcp
setenv serverip 10.0.1.116
ping ${serverip}
tftpboot 0x10000000 fpga_sfp_10g.bit
fpga load 0 0x10000000 ${filesize}
tftpboot 0x10000000 sfp_lwip_ping.elf
bootelf -p 0x10000000
```

Точка входа нового ELF — **0x00200000**. Адрес TFTP `0x10000000` остаётся прежним:
`bootelf -p` сам переносит сегменты по адресам из ELF.

Ожидаемый успешный запуск (дата и значения AFI/PL могут отличаться):

```text
## Starting application at 0x00200000 ...
SFP lwIP app A1 built ...
AFI fd615000: ... -> ...
AFI fd360000: ... -> ...
AFI fd360014: ... -> ...
PS/PL configured: HPM0=32-bit, HPC0=128-bit
DMA loopback PASS: 60, 65, 1514 bytes
DMA ready; waiting for SFP 10G link. PL=...
SFP netif configured: 192.168.100.1/24, MAC 02:26:00:10:00:01
SFP link UP: 10GBASE-R; ping 192.168.100.1
```

После `SFP link UP` на компьютере:

```sh
ping -I 192.168.100.200 192.168.100.1
```

Пинг можно запустить заранее: ответы начнутся после поднятия линии.
Статическая ARP-запись не требуется. Если ранее она была добавлена, MAC должен
совпадать с указанным выше. Порт компьютера и модуль должны работать в 10GBASE-R.
Каждые 10 секунд выводятся регистры и программные счётчики TX/RX/errors.
Это диагностическая сборка для ARP/ping, не драйвер для полной скорости 10 Гбит/с.

## Что исправлено

- `kr260_platform.c`: перед доступом к PL устанавливает и проверяет ширину
  HPM0=32 и HPC0=128 через SMC resident ATF/PMUFW, освобождает reset HPC0.
  Загрузка одного битстрима из U-Boot не исполняет `psu_init.c` и не применяет
  эти настройки PS из Vivado. Используются маски, остальные биты сохраняются.
- `kr260_netif.c`: проверяет ID аппаратуры, reset/status и чтение записанных
  адресов. Нулевые чтения больше не считаются успешным reset. При старте
  проверяет передачу DDR → MM2S → S2MM → DDR для 60, 65 и 1514 байт.
- TX работает через очередь из восьми копий кадров и не блокирует RX или таймеры
  lwIP. Признак завершения — IOC в DMASR; разрешать прерывания для polling не нужно.
- Таймаут измеряется в миллисекундах. Сброс AXI DMA действует на оба канала:
  восстановление заново запускает TX, RX и очищает частичные кадры в FIFO.
- RX копируется в pbuf, приём снова запускается до передачи кадра в lwIP.
  Cache flush/invalidate выполняется для отдельных выровненных буферов.
- `main.c.example`: интерфейс поднимается после самопроверки, физический link
  определяется по статусу MAC/PCS. Gratuitous ARP при link-up — нормальная отправка.
- `configure_software_checksums.tcl`: software checksums; EL2 → EL1 AArch64
  с разрешённым доступом к таймеру. `sys_now.c` использует реальный CNTFRQ_EL0.
- `lscript.ld`: код и буферы с 2 MiB в DDR, вдали от ELF, загруженного по TFTP.
- `build_vitis_app.tcl`: перед каждой сборкой копирует исходники в Vitis workspace,
  чтобы не собирать случайно старую копию драйвера. В UART печатаются ID и время сборки.
- `fpga/rtl/fpga.sv`: управляемая диагностическая петля и reset FIFO,
  синхронизированные состояния SFP и счётчики принятых DMA кадров.
- `fpga/rtl/fpga_core.sv`: экспорт статуса PHY, индикаторы, backpressure вместо
  отбрасывания TX-кадров при полном FIFO. RX с плохим FCS отбрасывается.
- `fpga/fpga_10g/zynq_dma_bd.tcl`: GPIO диагностики и SmartConnect для его адресации.

Самопроверка отключает внутреннюю петлю до запуска lwIP. Обычный режим:

```text
lwIP TX → очередь → DDR → MM2S → TX FIFO → MAC/PCS → SFP
lwIP RX ← pbuf    ← DDR ← S2MM ← RX FIFO ← MAC/PCS ← SFP
```

## Регистры диагностики

AXI DMA: `0xA0000000`, direct-register mode, SG выключен.
AXI GPIO: `0xA0010000`.

| Смещение | Значение |
| --- | --- |
| 0x00 | Control: bit 0 — loopback, bit 1 — reset обоих Ethernet FIFO |
| 0x08 | Status: описан ниже |

Status: [31:24]=0xA1; [23:16]=RX packet counter; [15:8]=TX packet counter;
[7]=RX tvalid; [6]=TX tready; [5]=TX fault; [4]=RX LOS; [3]=module absent;
[2]=RX reset; [1]=TX reset; [0]=10G RX status.
Счётчики 8-битные, переполняются и обнуляются при reset FIFO.

- `wrong bitstream or PS/PL bus width`: проверьте, что загружены оба новых файла.
- `ATF ... failed`: resident boot firmware отказала в настройке PS; код ошибки в UART.
- `DMA reset/readback failed`: некорректный доступ к DMA или неверный режим DMA.
- `DMA loopback failed`: DDR/AXI/DMA не прошёл проверку, SFP в ней не участвует.
- Нет `SFP link UP`: посмотрите биты Status, модуль, кабель и режим порта компьютера.
- `DMA recovery`: выводятся адреса/длины/CR/SR обоих каналов; RX тоже перезапускается.

## Пересборка (Vivado/Vitis 2022.1)

Из корня KR260:

```sh
source /opt/Xilinx/Vivado/2022.1/settings64.sh
make -C fpga/fpga_10g
vivado -mode batch -nojournal -nolog -source fpga/sw/lwip_netif/check_hardware.tcl
source /opt/Xilinx/Vitis/2022.1/settings64.sh
KR260_UPDATE_HW=1 xsct -nodisp fpga/sw/lwip_netif/build_vitis_app.tcl
cp fpga/fpga_10g/fpga.bit fpga/sw/lwip_netif/deploy/fpga_sfp_10g.bit
```

Для изменения только C-кода достаточно `xsct -nodisp .../build_vitis_app.tcl`.
Для нового workspace: `xsct -nodisp fpga/sw/lwip_netif/create_vitis_workspace.tcl`.
Приложение предназначено для запуска из U-Boot на A53, с работающими ATF/PMUFW
и PL clock/reset. Оно не переинициализирует DDR и весь PS поверх U-Boot.

## Проверки

```sh
# Реальный lwIP + драйвер, модель регистров/DDR DMA, ASan/UBSan:
make -C fpga/sw/lwip_netif/tests
# fpga_core, включая MAC/PCS, через cocotb/Verilator:
PATH="$HOME/.local/bin:$PATH" make -C fpga/tb/fpga_core
```

C-тест: ARP request/reply, ICMP echo/checksums, отбрасывание плохой checksum,
очередь TX, отказ при нулевых регистрах, восстановление после TX timeout и RX error.
RTL: два теста TX/RX, кадры до 1514 байт, padding ARP, паузы AXIS, отбрасывание bad FCS.
Физический обмен с конкретной платой и модулем подтверждается запуском на плате;
программные и RTL-тесты его не заменяют.

Использованные первичные источники:

- [AMD/Xilinx simple polling example](https://github.com/Xilinx/embeddedsw/blob/xilinx_v2022.1/XilinxProcessorIPLib/drivers/axidma/examples/xaxidma_example_simple_poll.c)
- [AXI DMA API: reset обоих каналов](https://xilinx.github.io/embeddedsw.github.io/axidma/doc/html/api/group___a_x_i_d_m_a.html)
- [PG021: DMA status](https://docs.amd.com/r/en-US/pg021_axi_dma/S2MM_DMASR-S2MM-DMA-Status-Register-Offset-34h)
- [Xilinx ATF: AFI register configuration](https://github.com/Xilinx/arm-trusted-firmware/blob/master/plat/xilinx/zynqmp/pm_service/pm_api_ioctl.c)
- [KR260 BIST: AFI setup отдельно от bitstream](https://github.com/Xilinx/kria-apps-firmware/blob/main/boards/kr260/bist/kr260-bist.dtsi)
