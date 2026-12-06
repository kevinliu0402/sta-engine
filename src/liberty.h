// Liberty (.lib) reader: NLDM delay, transition and constraint tables.
//
// Only what timing needs is kept: pin capacitances (including the
// *_capacitance_range pair used for early analysis), timing arcs and their
// lookup tables. Power, PG pins, driver waveforms and cells not used by the
// netlist are skipped while reading.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sta {

enum class TableVar : std::uint8_t { None, InputSlew, OutputLoad, ConstrainedSlew, RelatedSlew };

// A 1-D or 2-D lookup table. vals is row-major: one row per index_1 entry.
// Lookups interpolate linearly between the two nearest points and extrapolate
// linearly from the edge segment outside the index range.
struct Table {
  TableVar var1 = TableVar::None, var2 = TableVar::None;
  std::vector<double> idx1, idx2;
  std::vector<double> vals;

  bool valid() const { return !vals.empty(); }
  double lookup(double x1, double x2) const;
  // Picks x1/x2 from the named quantities according to var1/var2.
  double eval(double in_or_constrained_slew, double load_or_related_slew) const;
};

enum class ArcType : std::uint8_t {
  Combinational,
  CombinationalRise,  // output rise only
  CombinationalFall,  // output fall only
  RisingEdge,         // clock rise -> output (flop launch)
  FallingEdge,
  Preset,
  Clear,
  SetupRising,
  SetupFalling,
  HoldRising,
  HoldFalling,
  RecoveryRising,
  RecoveryFalling,
  RemovalRising,
  RemovalFalling,
  Other  // min_pulse_width, non_seq_*, three_state_*: not timed here
};

enum class Sense : std::uint8_t { Positive, Negative, NonUnate };

bool is_delay_arc(ArcType t);
bool is_check_arc(ArcType t);
bool is_late_check(ArcType t);    // setup, recovery
bool check_on_rising_clock(ArcType t);
const char* arc_type_name(ArcType t);

struct LibArc {
  int from = -1, to = -1;  // pin indices in the cell (from = related_pin)
  ArcType type = ArcType::Combinational;
  Sense sense = Sense::NonUnate;
  Table cell_rise, cell_fall, rise_tran, fall_tran;  // delay arcs
  Table rise_con, fall_con;                          // check arcs (constrained pin rise / fall)
  std::string when;
};

enum class PinDir : std::uint8_t { Input, Output, Inout, Internal };

struct LibPin {
  std::string name;
  PinDir dir = PinDir::Input;
  double rise_cap = 0, fall_cap = 0;          // late analysis
  double rise_cap_min = 0, fall_cap_min = 0;  // early analysis (low end of the range)
  bool is_clock = false;
};

struct LibCell {
  std::string name;
  std::vector<LibPin> pins;
  std::vector<LibArc> arcs;
  int pin_index(const std::string& name) const;
};

class Library {
 public:
  // Reads one Liberty file and adds its cells. If only_cells is non-null,
  // cells not in the set are skipped (much faster for large libraries).
  void read(const std::string& path, const std::unordered_set<std::string>* only_cells = nullptr);
  // Parses Liberty text directly (used by the tests).
  void read_text(const std::string& text, const std::string& name,
                 const std::unordered_set<std::string>* only_cells = nullptr);
  const LibCell* find(const std::string& cell) const;
  size_t size() const { return cells_.size(); }

 private:
  std::unordered_map<std::string, std::unique_ptr<LibCell>> cells_;
};

}  // namespace sta
