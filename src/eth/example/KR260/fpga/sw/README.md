# KR260: Standalone lwIP через SFP 10G

Исходники трёх приложений для одного и того же битстрима:

- `lwip_netif/` — драйвер SFP/DMA, настройка PS/PL и приложение для ping.
- `vitis_workspace/perf/src/` — UDP iperf client на плате.
- `vitis_workspace/perfserver/src/` — UDP iperf server на плате.

Адрес платы — `192.168.100.1/24`, компьютера — `192.168.100.200/24`.
Для сборки нужен Vitis 2022.1 и платформа из `fpga/fpga_10g/fpga.xsa`.
`lwip_netif/create_vitis_workspace.tcl` создаёт платформу и приложение ping;
`lwip_netif/build_vitis_app.tcl` пересобирает ping. Для iperf client/server
создайте два Standalone-приложения в этой платформе и используйте сохранённые
исходники из соответствующих каталогов `src`.

Драйвер работает опросом: основной цикл вызывает `kr260_netif_poll()` и
`sys_check_timeouts()`. Битстрим загружается в U-Boot перед ELF. Готовые ELF,
битстрим и служебные файлы Vitis в этот коммит не входят.
