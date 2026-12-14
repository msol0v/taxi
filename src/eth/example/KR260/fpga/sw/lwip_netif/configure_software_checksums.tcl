# Configure lwIP for this custom MAC path, which has no checksum offload.
proc configure_software_checksums {workspace} {
    set bsp_root [file join $workspace kr260_platform psu_cortexa53_0 standalone_domain bsp psu_cortexa53_0]
    set lwip_src [file join $bsp_root libsrc lwip211_v1_8 src]
    set template [file join $lwip_src contrib ports xilinx include lwipopts.h]
    set generated [file join $bsp_root include lwipopts.h]
    set exported [file join $workspace kr260_platform export kr260_platform sw kr260_platform standalone_domain bspinclude include lwipopts.h]
    set lib_export [file join $workspace kr260_platform export kr260_platform sw kr260_platform standalone_domain bsplib lib liblwip4.a]
    set xil_export [file join $workspace kr260_platform export kr260_platform sw kr260_platform standalone_domain bsplib lib libxil.a]
    # The BSP generator selects the A53 assembly and copies it to libsrc/.../src/boot.S;
    # this selected copy is the one compiled into libxil.a.
    set boot_source [file join $bsp_root libsrc standalone_v8_0 src boot.S]
    set macros [dict create \
        CHECKSUM_GEN_TCP 1 CHECKSUM_GEN_UDP 1 CHECKSUM_GEN_IP 1 \
        CHECKSUM_CHECK_TCP 1 CHECKSUM_CHECK_UDP 1 CHECKSUM_CHECK_IP 1 \
        LWIP_FULL_CSUM_OFFLOAD_RX 0 LWIP_FULL_CSUM_OFFLOAD_TX 0]

    set f [open $template r]
    set lines [split [read $f] "\n"]
    close $f
    set out {}
    foreach line $lines {
        if {[regexp {^#define[ \t]+([A-Za-z0-9_]+)} $line -> macro] && [dict exists $macros $macro]} {
            set line "#define $macro [dict get $macros $macro]"
        }
        lappend out $line
    }
    set f [open $template w]
    puts -nonewline $f [join $out "\n"]
    close $f

    # U-Boot on ZynqMP enters the ELF from EL2. The stock Standalone boot code
    # only accepts EL3 or EL1, so switch EL2 -> EL1 before its normal setup.
    set f [open $boot_source r]
    set boot [read $f]
    close $f
    set from "\tcmp\tx0, #0x4\n\tbeq\tInitEL1\n\n\tb \terror"
    set to "\tcmp\tx0, #0x4\n\tbeq\tInitEL1\n\n\tcmp\tx0, #0x8\n\tbeq\tInitEL2\n\n\tb \terror\nInitEL2:\n\tmov\tx2, #0x80000000\n\tmsr\tHCR_EL2, x2\n\tmov\tx2, #3\n\tmsr\tCNTHCTL_EL2, x2\n\tmsr\tCNTVOFF_EL2, xzr\n\tisb\n\tmov\tx1, #0x3c5\n\tmsr\tSPSR_EL2, x1\n\tldr\tx1, =InitEL1\n\tmsr\tELR_EL2, x1\n\tisb\n\teret"
    if {[string first $to $boot] >= 0} {
        # Переход EL2 -> EL1 уже добавлен предыдущей сборкой.
    } elseif {[string first $from $boot] < 0} {
        error "Cannot locate the Standalone EL-level dispatch in $boot_source"
    } else {
        set boot [string replace $boot [string first $from $boot] [expr {[string first $from $boot] + [string length $from] - 1}] $to]
    }
    set f [open $boot_source w]
    puts -nonewline $f $boot
    close $f

    # Rebuild the platform libraries so both software checksums and EL2 startup
    # are present in the exported libraries used by the application linker.
    set bsp_make_root [file dirname $bsp_root]
    exec make -C $bsp_make_root clean > /tmp/kr260-bsp-clean.log 2>@1
    exec make -C $bsp_make_root all > /tmp/kr260-bsp-build.log 2>@1

    file copy -force $generated $exported
    file copy -force [file join $bsp_root lib liblwip4.a] $lib_export
    file copy -force [file join $bsp_root lib libxil.a] $xil_export
}
