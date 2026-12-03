// Structural (gate-level) Verilog reader. Parses every module in the file,
// then flattens the hierarchy under the top module into library-cell
// instances and bit-level nets. Instance and pin names use '/' as the
// hierarchy separator, as STA tools report them.
#pragma once
#include <string>
#include <vector>

#include "liberty.h"

namespace sta {

struct Instance {
  std::string name;          // full hierarchical name, e.g. u_core/g123
  const LibCell* cell = nullptr;
  std::vector<int> pin_net;  // net per library pin, -1 if unconnected
};

struct Port {
  std::string name;  // bit name, e.g. data[3] or clk
  std::string base;  // declared name, e.g. data
  PinDir dir = PinDir::Input;
  int net = -1;
};

// Nets 0 and 1 are the constants 1'b0 and 1'b1.
struct Netlist {
  std::vector<Instance> insts;
  std::vector<Port> ports;
  std::vector<std::string> net_names;
  static constexpr int kConst0 = 0, kConst1 = 1;
  size_t num_nets() const { return net_names.size(); }
  bool is_const(int net) const { return net == kConst0 || net == kConst1; }
};

// Names of all cells instantiated in the file (used to filter the libraries).
std::vector<std::string> cell_types_in_verilog(const std::string& text);

Netlist read_verilog(const std::string& text, const std::string& top, const Library& lib,
                     const std::string& file = "<verilog>");

}  // namespace sta
