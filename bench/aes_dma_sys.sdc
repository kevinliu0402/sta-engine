#####################################################################
# aes_dma_sys: one clock, aclk at 1 GHz, with the same budget as the AES signoff
# SDC (pnr_opt/design/aes.sdc): 20 ps clock transition, 50/20 ps setup/hold
# uncertainty, 200 ps max transition, 50 ps input transition, 0/200 ps I/O delay,
# 2.573 fF output load. Units: ps / fF (set by the tool script).
#####################################################################
set sdc_version 2.1
current_design aes_dma_sys

create_clock -name aclk -period 1000 [get_ports aclk]
set_clock_transition 20 [get_clocks aclk]
set_clock_uncertainty -setup 50 [get_clocks aclk]
set_clock_uncertainty -hold  20 [get_clocks aclk]
set_max_transition 200 [current_design]

set data_in [remove_from_collection [all_inputs] [get_ports {aclk aresetn}]]
set_input_transition 50 $data_in
set_input_delay  -max -clock aclk 200 $data_in
set_input_delay  -min -clock aclk   0 $data_in
set_output_delay -max -clock aclk 200 [all_outputs]
set_output_delay -min -clock aclk   0 [all_outputs]
set_load 2.573 [all_outputs]

# aresetn: asynchronous assert; released through the 2-flop reset synchronizers,
# whose outputs reach the reset pins as timed recovery/removal paths
set_input_transition 50 [get_ports aresetn]
set_false_path -from [get_ports aresetn]
