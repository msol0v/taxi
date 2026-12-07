# Rebuild the existing Vitis application.
set script_dir [file dirname [file normalize [info script]]]
set workspace [file normalize [file join $script_dir .. vitis_workspace]]
set deploy [file normalize [file join $script_dir deploy]]
setws $workspace
platform active kr260_platform
if {[info exists ::env(KR260_UPDATE_HW)] && $::env(KR260_UPDATE_HW) eq "1"} {
    platform config -updatehw [file normalize [file join $script_dir .. .. fpga_10g fpga.xsa]]
    platform generate
}
domain active standalone_domain
bsp config tcp_ip_rx_checksum_offload false
bsp config tcp_ip_tx_checksum_offload false
bsp config hypervisor_guest true
bsp regenerate
source [file join $script_dir configure_software_checksums.tcl]
configure_software_checksums $workspace
set app_src [file join $workspace sfp_lwip_ping src]
foreach name {kr260_netif.c kr260_netif.h kr260_platform.c kr260_platform.h sys_now.c lscript.ld} {
    file copy -force [file join $script_dir $name] $app_src
}
file copy -force [file join $script_dir main.c.example] [file join $app_src main.c]
app clean -name sfp_lwip_ping
app build -name sfp_lwip_ping
file mkdir $deploy
file copy -force [file join $workspace sfp_lwip_ping Debug sfp_lwip_ping.elf] \
    [file join $deploy sfp_lwip_ping.elf]
