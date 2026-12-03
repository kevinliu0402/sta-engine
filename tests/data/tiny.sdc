set period 1000
create_clock -name clk -period $period [get_ports clk]
set_clock_transition 20 [get_clocks clk]
set_clock_uncertainty -setup 50 [get_clocks clk]
set_clock_uncertainty -hold 10 [get_clocks clk]
set_input_transition 30 [remove_from_collection [all_inputs] [get_ports clk]]
set_input_delay 100 -clock clk [get_ports in]
set_output_delay 200 -clock clk [all_outputs]
set_load 3 [all_outputs]
