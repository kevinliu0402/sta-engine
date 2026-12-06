// Graph-based static timing analysis on a flattened netlist.
//
// Scope (see README): ideal clocks, no parasitics (zero wire delay, pin
// capacitance only), NLDM tables, late (max) and early (min) analysis with
// separate rise/fall arrival times and worst-slew merging. Checks: setup,
// hold, recovery, removal and output-port delays, single-cycle paths.
#pragma once
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "liberty.h"
#include "sdc.h"
#include "verilog.h"

namespace sta {

enum Mode : std::uint8_t { kLate = 0, kEarly = 1 };
enum Edge : std::uint8_t { kRise = 0, kFall = 1 };

struct Options {
  bool preset_clear_arcs = false;  // time async set/reset -> Q arcs (off in most signoff tools)
};

// A vertex is one instance pin or one top-level port.
struct Vertex {
  int inst = -1;  // -1 for a port
  int pin = -1;   // library pin index, or port index for ports
  int net = -1;
};

// A timing edge: net connection (arc == nullptr) or a library delay arc.
struct EdgeT {
  int from = -1, to = -1;
  const LibArc* arc = nullptr;
};

enum class CheckKind : std::uint8_t { Setup, Hold, Recovery, Removal, OutputSetup, OutputHold };
const char* check_name(CheckKind k);
bool is_late(CheckKind k);

struct Endpoint {
  int vertex = -1;
  CheckKind kind = CheckKind::Setup;
  int edge = kRise;  // data edge at the endpoint
  double arrival = 0, required = 0, slack = 0;
  double margin = 0;  // library setup/hold/recovery/removal value or output delay
};

struct PathPoint {
  int vertex;
  int edge;
  double arrival, slew, delay, load;
  const LibArc* arc;  // arc into this point (nullptr for a net or start point)
};

class Timer {
 public:
  Timer(const Netlist& nl, const Sdc& sdc, Options opt = {});

  void run();  // full update: arrivals, checks, required times

  // Pin values (NaN when not timed).
  double arrival(int v, Mode m, Edge e) const { return at(arr_, v, m, e); }
  double slew(int v, Mode m, Edge e) const { return at(slew_, v, m, e); }
  double required(int v, Mode m, Edge e) const { return at(req_, v, m, e); }
  double slack(int v, Mode m) const;  // worst over rise/fall

  const std::vector<Vertex>& vertices() const { return vtx_; }
  std::string vertex_name(int v) const;
  int find_vertex(const std::string& name) const;
  const std::vector<Endpoint>& endpoints() const { return ends_; }
  std::vector<PathPoint> trace(const Endpoint& ep) const;

  // Late rise load of a net in fF (pin capacitance plus set_load, plus wire cap if set).
  double net_load(int net) const { return net_cap_[static_cast<size_t>(net) * 4]; }

  // Adds a lumped wire capacitance in fF to every net's load (one entry per net,
  // e.g. estimated from a placement), replacing any earlier wire caps. Call
  // run() afterwards. Wire delay is set separately (set_wire_delay).
  void set_wire_cap(const std::vector<double>& cap_per_net);

  // Sets an RC delay and a slew degradation (ps) on each net edge, driver to
  // load (indexed like edges(); entries of cell arcs are ignored). The slew at
  // the load becomes sqrt(slew^2 + degradation^2). Empty vectors restore zero
  // wire delay. Call run() afterwards.
  void set_wire_delay(std::vector<double> delay_per_edge, std::vector<double> slew_per_edge);

  // Resistive-shielding model of each net seen from its driver: a pi load with
  // c_near (fF) at the driver, then r (ohm), then the rest of the net's load.
  // A cell arc driving such a net is timed with an effective capacitance
  // instead of the total load: Ceff = c_near + c_far * (1 - (1 - exp(-T/tau)) / (T/tau)),
  // tau = r * c_far, T = output ramp time (slew / 0.8, 10-90% slews), iterated
  // with the arc's slew table. One entry per net; r <= 0 keeps the total load.
  // Empty vector turns it off. Call run() afterwards.
  struct PiLoad {
    double c_near = 0, r = 0;
  };
  void set_net_pi(std::vector<PiLoad> pi_per_net);

  // True for pins of the ideal clock network (clock ports through buffers and
  // inverters up to the register clock pins).
  bool is_clock_pin(int v) const { return clock_of_[static_cast<size_t>(v)] >= 0; }

  size_t num_edges() const { return edges_.size(); }
  const std::vector<EdgeT>& edges() const { return edges_; }
  size_t num_clock_pins() const { return clock_pins_; }
  size_t num_loops_broken() const { return loops_; }

 private:
  const Netlist& nl_;
  const Sdc& sdc_;
  Options opt_;
  std::vector<Vertex> vtx_;
  std::vector<int> inst_base_;
  std::vector<EdgeT> edges_;
  std::vector<std::vector<int>> out_, in_;  // edge ids
  std::vector<double> net_cap_;             // [net*4 + mode*2 + edge]
  std::vector<double> pin_cap_;             // net_cap_ without wire caps
  std::vector<double> wire_d_, wire_s_;     // per edge; empty = no wire delay
  std::vector<PiLoad> pi_;                  // per net; empty = lumped load
  std::vector<int> clock_of_;               // clock index at clock-network vertices, else -1
  std::vector<char> clock_inv_;
  std::vector<char> ideal_;                 // vertex on an ideal (no_propagate) net
  std::vector<int> topo_;
  std::vector<double> arr_, slew_, req_;    // [v*4 + mode*2 + edge]
  // Arrival comes only from inputs without a clock (no input delay, or a
  // false path -from the port). Such arrivals are reported but never checked,
  // and a clocked arrival always replaces them.
  std::vector<char> unclocked_;
  struct Pred {
    int edge_id = -1, from_edge = 0;
  };
  std::vector<Pred> pred_;
  std::vector<Endpoint> ends_;
  size_t clock_pins_ = 0, loops_ = 0;

  static size_t idx(int v, int m, int e) { return static_cast<size_t>(v) * 4 + static_cast<size_t>(m) * 2 + static_cast<size_t>(e); }
  static double at(const std::vector<double>& a, int v, Mode m, Edge e) { return a[idx(v, m, e)]; }

  void build();
  void mark_clocks();
  void levelize();
  void seed();
  void propagate();
  void checks();
  void backward();

  double load(int v, int m, int e) const;
  // Output edges an arc produces from an input edge (bit 0 rise, bit 1 fall).
  static int out_edges(const LibArc& a, int in_edge);
  double effective_cap(const Table& st, double in_slew, double c, int net) const;
  bool arc_delay(const LibArc& a, int from_v, int to_v, int m, int in_e, int out_e, double& d, double& s) const;
};

}  // namespace sta
