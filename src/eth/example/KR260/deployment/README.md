# Перенос проекта KR260 SFP 10G

Снимок имеющихся результатов сборки. Улучшения производительности до 5 Гбит/с
ещё не внесены. Образы в этом каталоге при подготовке коммита не пересобирались.

Клонировать нужно весь репозиторий taxi: HDL использует относительные ссылки
на общие модули. Команды ниже выполняются из src/eth/example/KR260.

## Готовые файлы

- fpga_sfp_10g.bit — битстрим SFP 10G с AXI DMA.
- fpga.xsa — описание аппаратуры для Vitis 2022.1.
- sfp_lwip_ping.elf — приложение ping, IP 192.168.100.1/24.
- perf.elf — UDP iperf client.
- perfserver.elf — UDP iperf server.
- SHA256SUMS — контрольные суммы файлов.

ELF скопированы из Debug соответствующих приложений Vitis, битстрим и XSA —
из fpga/fpga_10g. Старый каталог sw/lwip_netif/deploy не использовался.

Проверка после переноса:

```sh
cd deployment
sha256sum -c SHA256SUMS
```

## Загрузка через U-Boot

Скопировать битстрим и нужный ELF в каталог TFTP-сервера. Адрес сервера
ниже заменить, если он отличается. После включения платы остановить U-Boot:

```text
dhcp
setenv serverip 10.0.1.116
ping ${serverip}
tftpboot 0x10000000 fpga_sfp_10g.bit
fpga load 0 0x10000000 ${filesize}
tftpboot 0x10000000 perfserver.elf
bootelf -p 0x10000000
```

Вместо perfserver.elf можно загрузить sfp_lwip_ping.elf или perf.elf.
Приложения запускаются на A53 поверх загрузочной конфигурации U-Boot/ATF.
Дождаться сообщения SFP link UP. На SFP компьютера установить
192.168.100.200/24 и MTU 9000 для jumbo-кадров.

## Сборка из исходников

Нужны Vivado и Vitis 2022.1, GNU make. Путь /opt/Xilinx заменить на свой.

```sh
source /opt/Xilinx/Vivado/2022.1/settings64.sh
make -C fpga/fpga_10g
source /opt/Xilinx/Vitis/2022.1/settings64.sh
xsct -nodisp fpga/sw/lwip_netif/create_vitis_workspace.tcl
```

Скрипт создаёт платформу и приложение ping в новом workspace. Для сборки
программы с сохранённой аппаратурой вместо сборки Vivado можно сначала
скопировать deployment/fpga.xsa и deployment/fpga_sfp_10g.bit в
fpga/fpga_10g под именами fpga.xsa и fpga.bit.

Для iperf создать в той же платформе два Standalone-приложения с шаблоном
Empty Application(C), имена perf и perfserver. Импортировать исходники
соответственно из fpga/sw/vitis_workspace/perf/src и
fpga/sw/vitis_workspace/perfserver/src, включая lscript.ld.
Использовать платформу kr260_platform и домен standalone_domain,
созданные скриптом: он также настраивает lwIP и программные checksum.

Повторная сборка ping в существующем workspace:

```sh
xsct -nodisp fpga/sw/lwip_netif/build_vitis_app.tcl
```

Сборка не обновляет файлы этого каталога автоматически. После изменения
исходников образы и SHA256SUMS нужно обновить вместе.
