# Run from any directory after make. Fail on setup/hold or bus-skew violations.
set here [file dirname [file normalize [info script]]]
set hw [file normalize [file join $here .. .. fpga_10g]]
open_project [file join $hw fpga.xpr]
open_run impl_1
report_timing_summary -file [file join $hw checked_timing.rpt]
report_cdc -details -file [file join $hw checked_cdc.rpt]
set skew [report_bus_skew -return_string]
set f [open [file join $hw checked_bus_skew.rpt] w]
puts $f $skew
close $f
foreach delay {max min} {
    if {[llength [get_timing_paths -delay_type $delay -slack_lesser_than 0 -max_paths 1]]} {
        error "Timing violation ($delay); see checked_timing.rpt"
    }
}
if {[string first "VIOLATED" $skew] >= 0} {error "Bus skew violation"}
puts "KR260 TIMING AND BUS SKEW PASS"
close_project
