# KR260: Standalone lwIP через SFP 10G

Исходники трёх приложений для одного и того же битстрима:

- `lwip_netif/` — драйвер SFP/DMA, настройка PS/PL и приложение для ping.
- `vitis_workspace/perf/src/` — UDP iperf client на плате.
- `vitis_workspace/perfserver/src/` — UDP iperf server на плате.

Адрес платы — `192.168.100.1/24`, компьютера — `192.168.100.200/24`.
Для сборки нужен Vitis 2022.2 и платформа из `fpga/fpga_10g/fpga.xsa`.
`lwip_netif/create_vitis_workspace.tcl` создаёт платформу и приложение ping;
`lwip_netif/build_vitis_app.tcl` пересобирает ping.
`lwip_netif/build_perf.tcl` создаёт отдельную платформу из XSA и собирает
клиент и сервер iperf с оптимизацией `-O2`.

Драйвер работает опросом: основной цикл вызывает `kr260_netif_poll()` и
`sys_check_timeouts()`. Битстрим загружается в U-Boot перед ELF. Готовые ELF,
битстрим и служебные файлы Vitis в этот коммит не входят.

## Драйвер Scatter Gather

`kr260_netif.c` во всех трёх приложениях использует SG, MTU 9000 и polling.
TX: 64 дескриптора, каждый указывает на `pbuf->payload` своего фрагмента.
Драйвер удерживает ссылку на цепочку до завершения последнего дескриптора.
RX: 16 дескрипторов и 32 выровненных буфера по 9216 байт, обёрнутых в
`pbuf_custom`. DMA пишет прямо в payload; буфер возвращается в пул только
после последнего `pbuf_free()`. При исчерпании пула приём ждёт освобождения
буферов, не перезаписывая данные стека. Общий RX-пул занимает около 290 КиБ.

Внешние `PBUF_REF` копируются для безопасной асинхронной передачи; собственные
RX pbuf, обычные `PBUF_RAM` и `PBUF_POOL` передаются без копии. После `udp_send`
можно вызвать `pbuf_free`, но нельзя повторно записывать данные в ещё передаваемый
буфер. `ERR_MEM` означает заполненное TX-кольцо: вызовите `kr260_netif_poll`
и повторите отправку. Все вызовы драйвера и освобождение pbuf — из одного
NO_SYS-цикла, не из прерываний. Адреса CPU/DMA должны совпадать.

Требования: AXI DMA SG, DRE обоих каналов, `M_AXI_SG` подключён к DDR с
назначенным адресным сегментом; отключён status/control stream. BSP:
`NO_SYS=1`, `ETH_PAD_SIZE=0`, `LWIP_SUPPORT_CUSTOM_PBUF=1` (в текущем BSP
включается через IP_FRAG), программные checksum. Изменения BSP нужно применять
к самой библиотеке lwIP, а не только к приложению.

При инициализации выполняется аппаратный SG loopback на цепочках из двух pbuf:
60, 65, 1514 и 9014 байт. Ожидаемая строка UART:
`DMA SG loopback PASS: 60, 65, 1514, 9014 bytes`. Только после неё включается
обычная работа с SFP. Ошибки SG/данных и таймаут TX вызывают сброс обоих каналов.
Если сброс не завершился, буферы не освобождаются: нужен перезапуск приложения/PL.

Для клиента и сервера добавлен отдельный скрипт сборки с обновлением платформы
из `fpga_10g/fpga.xsa`. Он использует `vitis_sg_workspace`, исходники приложений
остаются в `vitis_workspace/perf/src` и `vitis_workspace/perfserver/src`.
Из каталога `sw`:

```sh
source /tools/Xilinx/Vitis/2022.2/settings64.sh
xsct -nodisp lwip_netif/build_perf.tcl
```

Результат: `lwip_netif/deploy/perf.elf`, `perfserver.elf`,
`fpga_sfp_10g.bit` из того же XSA и `SHA256SUMS`.
Загружайте один ELF за раз. Клиент отправляет UDP на `192.168.100.200:5001`,
сервер слушает порт 5001. Для jumbo настройте MTU 9000 также на ПК.

В экспортированном Tcl восстановлены генерация wrapper и адреса DDR для
`axi_dma/Data_SG`; без SG-сегментов дескрипторы недоступны DMA.
В драйвере для 40-битной адресации TAIL записывается младшим словом, затем
старшим: именно запись MSB фиксирует адрес и запускает обработку.
См. [AMD PG021, TAILDESC_MSB](https://docs.amd.com/r/en-US/pg021_axi_dma/MM2S_TAILDESC_MSB-MM2S-DMA-Tail-Descriptor-Pointer-Register-Offset-14h).

Проверка колец и владения памятью на ПК (из каталога `sw`):

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -Ilwip_netif/tests/include lwip_netif/tests/test_sg.c -o /tmp/kr260_test_sg
/tmp/kr260_test_sg
```

Тест моделирует MMIO; согласованность кеша и AXI проверяются только на плате.
Источники: [пример AMD AXI DMA SG polling](https://github.com/Xilinx/embeddedsw/blob/master/XilinxProcessorIPLib/drivers/axidma/examples/xaxidma_example_sg_poll.c),
[пример custom pbuf для zero-copy RX от lwIP](https://github.com/lwip-tcpip/lwip/blob/master/doc/ZeroCopyRx.c).
