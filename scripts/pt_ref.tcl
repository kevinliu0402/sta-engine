# Reference timing from Synopsys PrimeTime for scripts/compare.py: every leaf
# pin and port, ideal clocks, no parasitics (pin capacitance only).
#   NETLIST=<file.v> TOP=<module> SDC=<file.sdc> OUT=<dir> DBS="<lib.db> ..." \
#     pt_shell -f pt_ref.tcl
set out $::env(OUT)
file mkdir $out
set search_path [list .]
set link_path [concat * $::env(DBS)]
set timing_save_pin_arrival_and_slack true
read_verilog $::env(NETLIST)
current_design $::env(TOP)
link_design
# source, not read_sdc: the constraint files use Tcl collections (remove_from_collection)
source -echo $::env(SDC)
update_timing -full
report_global_timing > $out/global_timing.rpt
report_timing -delay_type max -max_paths 5 -significant_digits 4 -transition_time -capacitance > $out/setup_worst.rpt
report_timing -delay_type min -max_paths 5 -significant_digits 4 -transition_time -capacitance > $out/hold_worst.rpt
check_timing -verbose > $out/check_timing.rpt
proc v {x} { if {$x eq ""} { return NC } ; if {[string is double -strict $x]} { return [format %.4f $x] } ; return $x }
proc dump {objs file} {
  set attrs {max_rise_arrival max_fall_arrival min_rise_arrival min_fall_arrival
             actual_rise_transition_max actual_fall_transition_max
             actual_rise_transition_min actual_fall_transition_min max_slack min_slack}
  set f [open $file w]
  puts $f "pin\tarrival_max_rise\tarrival_max_fall\tarrival_min_rise\tarrival_min_fall\tslew_max_rise\tslew_max_fall\tslew_min_rise\tslew_min_fall\tslack_max\tslack_min"
  set n 0
  foreach_in_collection o $objs {
    set row [list [get_attribute $o full_name]]
    foreach a $attrs { lappend row [v [get_attribute -quiet $o $a]] }
    puts $f [join $row \t]
    incr n
  }
  close $f
  return $n
}
set np [dump [get_pins -hierarchical * -filter "is_hierarchical == false"] $out/pins.tsv]
set nq [dump [get_ports *] $out/ports.tsv]
puts "PT_REF done $np pins $nq ports"
exit
