// SDC reader: a small Tcl subset (set, $var, [cmd], {lists}) and the timing
// commands used by the constraint files in this project. Unknown commands are
// an error, so a constraint is never silently dropped.
#pragma once
#include <string>
#include <vector>

#include "verilog.h"

namespace sta {

struct Clock {
  std::string name;
  double period = 0;
  double rise = 0, fall = 0;  // waveform edges
  std::vector<int> ports;     // source ports
  double transition = 0;      // ideal clock slew at the clock pins
  double unc_setup = 0, unc_hold = 0;
};

struct PortConstraint {
  // index 0 = max (late), 1 = min (early)
  bool has_in[2] = {false, false};
  double in_delay[2] = {0, 0};
  int in_clock = -1;
  bool in_clock_fall = false;
  bool has_out[2] = {false, false};
  double out_delay[2] = {0, 0};
  int out_clock = -1;
  bool has_in_slew = false;
  double in_slew = 0;
  double load = 0;
  bool false_from = false;  // set_false_path -from <port>
  bool false_to = false;    // set_false_path -to <port>
};

struct Sdc {
  std::vector<Clock> clocks;
  std::vector<PortConstraint> ports;  // indexed like Netlist::ports
  double max_transition = 0;          // 0 = not set
  std::vector<int> ideal_nets;        // set_ideal_network -no_propagate
  int clock_index(const std::string& name) const;
};

Sdc read_sdc(const std::string& text, const Netlist& nl, const std::string& file = "<sdc>");

}  // namespace sta
