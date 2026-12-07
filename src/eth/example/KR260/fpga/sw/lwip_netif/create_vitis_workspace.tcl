# Create/build a Vitis 2022.1 Standalone lwIP application for the KR260 XSA.
set script_dir [file dirname [file normalize [info script]]]
set workspace [file normalize [file join $script_dir .. vitis_workspace]]
set xsa [file normalize [file join $script_dir .. .. fpga_10g fpga.xsa]]

if {![file exists $xsa]} {
    error "Hardware XSA not found: $xsa"
}

setws $workspace
platform create -name kr260_platform -hw $xsa -proc psu_cortexa53_0 -os standalone -arch 64-bit
platform active kr260_platform
domain active standalone_domain
bsp setlib -name lwip211
bsp config no_sys_no_timers false
bsp config tcp_ip_rx_checksum_offload false
bsp config tcp_ip_tx_checksum_offload false
bsp config hypervisor_guest true
platform generate
source [file join $script_dir configure_software_checksums.tcl]
configure_software_checksums $workspace

app create -name sfp_lwip_ping -platform kr260_platform -domain standalone_domain -template "Empty Application(C)"

set app_src [file join $workspace sfp_lwip_ping src]
file copy -force [file join $script_dir kr260_netif.c] $app_src
file copy -force [file join $script_dir kr260_netif.h] $app_src
file copy -force [file join $script_dir sys_now.c] $app_src
foreach name {kr260_platform.c kr260_platform.h lscript.ld} {
    file copy -force [file join $script_dir $name] $app_src
}
file copy -force [file join $script_dir main.c.example] [file join $app_src main.c]

app build -name sfp_lwip_ping

set deploy [file normalize [file join $script_dir deploy]]
file mkdir $deploy
file copy -force [file join $script_dir .. .. fpga_10g fpga.bit] \
    [file join $deploy fpga_sfp_10g.bit]
file copy -force [file join $workspace sfp_lwip_ping Debug sfp_lwip_ping.elf] \
    [file join $deploy sfp_lwip_ping.elf]
