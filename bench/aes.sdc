# AES core (secworks aes, top "aes"), 1 GHz: the course-flow constraints with the
# project variables filled in (clk_name = clk, clk_period = 1000). Units ps / fF.
create_clock -name clk -period 1000 [get_ports clk]
set_clock_transition 20 [get_clocks clk]
set_clock_uncertainty -setup 50 [get_clocks clk]
set_clock_uncertainty -hold  20 [get_clocks clk]

set_max_transition 200 [current_design]

set data_inputs [remove_from_collection [all_inputs] [get_ports clk]]
set_input_transition 50 $data_inputs
set_input_delay  -max -clock [get_clocks clk] 200 $data_inputs
set_input_delay  -min -clock [get_clocks clk]   0 $data_inputs
set_output_delay -max -clock [get_clocks clk] 200 [all_outputs]
set_output_delay -min -clock [get_clocks clk]   0 [all_outputs]
set_load 2.573 [all_outputs]

# reset_n only drives asynchronous SETN/RESETN pins
set_false_path -from [get_ports reset_n]
