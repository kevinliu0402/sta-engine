# Reference timing from Cadence Tempus for scripts/compare.py: every leaf pin
# and port, ideal clocks, no parasitics (pin capacitance only), same libraries.
#   NETLIST=<file.v> TOP=<module> SDC=<file.sdc> OUT=<dir> LIBS="<lib> ..." \
#     tempus -stylus -no_gui -files tempus_ref.tcl
set out $::env(OUT)
file mkdir $out
read_libs $::env(LIBS)
read_netlist $::env(NETLIST) -top $::env(TOP)
init_design
read_sdc $::env(SDC)
update_timing -full
report_analysis_summary > $out/summary.rpt
report_timing -late  -max_paths 5 > $out/setup_worst.rpt
report_timing -early -max_paths 5 > $out/hold_worst.rpt
check_timing -verbose > $out/check_timing.rpt
set attrs {arrival_max_rise arrival_max_fall arrival_min_rise arrival_min_fall
           slew_max_rise slew_max_fall slew_min_rise slew_min_fall slack_max slack_min}
proc dump {objs file attrs} {
  set cols [list [get_db $objs .name]]
  foreach a $attrs { lappend cols [get_db $objs .$a] }
  set f [open $file w]
  puts $f "pin\t[join $attrs \t]"
  set n [llength [lindex $cols 0]]
  for {set i 0} {$i < $n} {incr i} {
    set row {}
    foreach c $cols { lappend row [lindex $c $i] }
    puts $f [join $row \t]
  }
  close $f
  return $n
}
set np [dump [get_db pins] $out/pins.tsv $attrs]
set nq [dump [get_db ports] $out/ports.tsv $attrs]
puts "TEMPUS_REF done $np pins $nq ports"
exit
