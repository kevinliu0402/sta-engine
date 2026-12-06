#include "liberty.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>

#include "util.h"

namespace sta {

// ---------------------------------------------------------------- tables

static void segment(const std::vector<double>& idx, double x, size_t& i, double& t) {
  if (idx.size() < 2) {
    i = 0;
    t = 0;
    return;
  }
  auto it = std::upper_bound(idx.begin(), idx.end(), x);
  long k = static_cast<long>(it - idx.begin()) - 1;
  k = std::max(0L, std::min(k, static_cast<long>(idx.size()) - 2));
  i = static_cast<size_t>(k);
  t = (x - idx[i]) / (idx[i + 1] - idx[i]);
}

double Table::lookup(double x1, double x2) const {
  if (vals.empty()) return 0;
  if (idx1.empty()) return vals[0];
  size_t i, j;
  double t, u;
  segment(idx1, x1, i, t);
  if (idx2.empty()) {
    if (idx1.size() < 2) return vals[0];
    return vals[i] + t * (vals[i + 1] - vals[i]);
  }
  segment(idx2, x2, j, u);
  size_t n2 = idx2.size();
  auto v = [&](size_t a, size_t b) { return vals[a * n2 + b]; };
  size_t i1 = idx1.size() < 2 ? i : i + 1;
  size_t j1 = n2 < 2 ? j : j + 1;
  return (1 - t) * (1 - u) * v(i, j) + (1 - t) * u * v(i, j1) + t * (1 - u) * v(i1, j) + t * u * v(i1, j1);
}

double Table::eval(double a, double b) const {
  // a: input slew (delay tables) or constrained-pin slew (check tables)
  // b: output load (delay tables) or related-pin slew (check tables)
  auto pick = [&](TableVar v) {
    switch (v) {
      case TableVar::InputSlew:
      case TableVar::ConstrainedSlew:
        return a;
      case TableVar::OutputLoad:
      case TableVar::RelatedSlew:
        return b;
      case TableVar::None:
        break;
    }
    return 0.0;
  };
  return lookup(pick(var1), pick(var2));
}

// ---------------------------------------------------------------- arc helpers

bool is_delay_arc(ArcType t) {
  switch (t) {
    case ArcType::Combinational:
    case ArcType::CombinationalRise:
    case ArcType::CombinationalFall:
    case ArcType::RisingEdge:
    case ArcType::FallingEdge:
    case ArcType::Preset:
    case ArcType::Clear:
      return true;
    default:
      return false;
  }
}

bool is_check_arc(ArcType t) { return !is_delay_arc(t) && t != ArcType::Other; }

bool is_late_check(ArcType t) {
  return t == ArcType::SetupRising || t == ArcType::SetupFalling || t == ArcType::RecoveryRising ||
         t == ArcType::RecoveryFalling;
}

bool check_on_rising_clock(ArcType t) {
  return t == ArcType::SetupRising || t == ArcType::HoldRising || t == ArcType::RecoveryRising ||
         t == ArcType::RemovalRising;
}

const char* arc_type_name(ArcType t) {
  switch (t) {
    case ArcType::Combinational: return "combinational";
    case ArcType::CombinationalRise: return "combinational_rise";
    case ArcType::CombinationalFall: return "combinational_fall";
    case ArcType::RisingEdge: return "rising_edge";
    case ArcType::FallingEdge: return "falling_edge";
    case ArcType::Preset: return "preset";
    case ArcType::Clear: return "clear";
    case ArcType::SetupRising: return "setup_rising";
    case ArcType::SetupFalling: return "setup_falling";
    case ArcType::HoldRising: return "hold_rising";
    case ArcType::HoldFalling: return "hold_falling";
    case ArcType::RecoveryRising: return "recovery_rising";
    case ArcType::RecoveryFalling: return "recovery_falling";
    case ArcType::RemovalRising: return "removal_rising";
    case ArcType::RemovalFalling: return "removal_falling";
    case ArcType::Other: return "other";
  }
  return "?";
}

static ArcType parse_arc_type(const std::string& s) {
  static const std::unordered_map<std::string, ArcType> m = {
      {"combinational", ArcType::Combinational},     {"combinational_rise", ArcType::CombinationalRise},
      {"combinational_fall", ArcType::CombinationalFall}, {"rising_edge", ArcType::RisingEdge},
      {"falling_edge", ArcType::FallingEdge},        {"preset", ArcType::Preset},
      {"clear", ArcType::Clear},                     {"setup_rising", ArcType::SetupRising},
      {"setup_falling", ArcType::SetupFalling},      {"hold_rising", ArcType::HoldRising},
      {"hold_falling", ArcType::HoldFalling},        {"recovery_rising", ArcType::RecoveryRising},
      {"recovery_falling", ArcType::RecoveryFalling}, {"removal_rising", ArcType::RemovalRising},
      {"removal_falling", ArcType::RemovalFalling},
  };
  auto it = m.find(s);
  return it == m.end() ? ArcType::Other : it->second;
}

int LibCell::pin_index(const std::string& n) const {
  for (size_t i = 0; i < pins.size(); ++i)
    if (pins[i].name == n) return static_cast<int>(i);
  return -1;
}

// ---------------------------------------------------------------- lexer + syntax tree

namespace {

struct Node {
  std::string name;
  std::vector<std::string> args;
  std::string value;
  bool group = false;
  std::vector<Node> kids;

  const Node* kid(const char* n) const {
    for (auto& k : kids)
      if (k.name == n) return &k;
    return nullptr;
  }
  const std::string* attr(const char* n) const {
    for (auto& k : kids)
      if (!k.group && k.name == n && k.args.empty()) return &k.value;
    return nullptr;
  }
};

enum class Tk : std::uint8_t { Word, Str, Punct, End };
struct Tok {
  Tk k = Tk::End;
  std::string s;
  char c = 0;
};

class Parser {
 public:
  Parser(const std::string& text, const std::string& file, const std::unordered_set<std::string>* only)
      : p_(text.data()), end_(text.data() + text.size()), file_(file), only_(only) {}

  Node parse_library() {
    Tok t = next();
    if (t.k != Tk::Word || t.s != "library") fail("expected 'library'");
    Node lib;
    lib.name = "library";
    expect('(');
    lib.args = read_args();
    expect('{');
    lib.group = true;
    parse_body(lib);
    return lib;
  }

 private:
  const char* p_;
  const char* end_;
  std::string file_;
  const std::unordered_set<std::string>* only_;
  int line_ = 1;

  [[noreturn]] void fail(const std::string& msg) {
    throw Error(file_ + ":" + std::to_string(line_) + ": " + msg);
  }

  void skip_ws() {
    for (;;) {
      while (p_ < end_ && (std::isspace(static_cast<unsigned char>(*p_)) || *p_ == '\\')) {
        if (*p_ == '\n') ++line_;
        ++p_;
      }
      if (p_ + 1 < end_ && p_[0] == '/' && p_[1] == '*') {
        p_ += 2;
        while (p_ + 1 < end_ && !(p_[0] == '*' && p_[1] == '/')) {
          if (*p_ == '\n') ++line_;
          ++p_;
        }
        p_ = std::min(p_ + 2, end_);
        continue;
      }
      if (p_ + 1 < end_ && p_[0] == '/' && p_[1] == '/') {
        while (p_ < end_ && *p_ != '\n') ++p_;
        continue;
      }
      break;
    }
  }

  Tok next() {
    skip_ws();
    Tok t;
    if (p_ >= end_) return t;
    char c = *p_;
    if (c == '"') {
      const char* s = ++p_;
      while (p_ < end_ && *p_ != '"') {
        if (*p_ == '\n') ++line_;
        ++p_;
      }
      if (p_ >= end_) fail("unterminated string");
      t.k = Tk::Str;
      t.s.assign(s, p_);
      ++p_;
      return t;
    }
    if (std::strchr("(){}:;,", c)) {
      ++p_;
      t.k = Tk::Punct;
      t.c = c;
      return t;
    }
    const char* s = p_;
    while (p_ < end_ && !std::isspace(static_cast<unsigned char>(*p_)) && !std::strchr("(){}:;,\"", *p_)) ++p_;
    t.k = Tk::Word;
    t.s.assign(s, p_);
    return t;
  }

  bool peek_punct(char c) {
    skip_ws();
    return p_ < end_ && *p_ == c;
  }

  void expect(char c) {
    Tok t = next();
    if (t.k != Tk::Punct || t.c != c) fail(std::string("expected '") + c + "'");
  }

  std::vector<std::string> read_args() {  // after '(' up to and including ')'
    std::vector<std::string> a;
    for (;;) {
      Tok t = next();
      if (t.k == Tk::End) fail("unexpected end of file in ( )");
      if (t.k == Tk::Punct && t.c == ')') return a;
      if (t.k == Tk::Punct && t.c == ',') continue;
      if (t.k == Tk::Punct) fail(std::string("unexpected '") + t.c + "' in ( )");
      a.push_back(t.s);
    }
  }

  void skip_group() {  // after '{', skip to the matching '}'
    int depth = 1;
    while (p_ < end_ && depth > 0) {
      char c = *p_;
      if (c == '"') {
        ++p_;
        while (p_ < end_ && *p_ != '"') {
          if (*p_ == '\n') ++line_;
          ++p_;
        }
      } else if (c == '/' && p_ + 1 < end_ && p_[1] == '*') {
        p_ += 2;
        while (p_ + 1 < end_ && !(p_[0] == '*' && p_[1] == '/')) {
          if (*p_ == '\n') ++line_;
          ++p_;
        }
        ++p_;
      } else if (c == '{') {
        ++depth;
      } else if (c == '}') {
        --depth;
      } else if (c == '\n') {
        ++line_;
      }
      ++p_;
    }
    if (depth) fail("unbalanced { }");
  }

  bool skip(const std::string& name, const std::vector<std::string>& args) {
    static const std::unordered_set<std::string> drop = {
        "internal_power",       "leakage_power",     "pg_pin",
        "input_voltage",        "output_voltage",    "normalized_driver_waveform",
        "power_lut_template",   "operating_conditions", "receiver_capacitance",
        "output_current_rise",  "output_current_fall", "ccsn_first_stage",
        "ccsn_last_stage",      "dynamic_current",   "ff",
        "latch",                "statetable",        "test_cell",
        "wire_load",            "wire_load_selection", "type",
        "power_supply",         "intrinsic_parasitic", "leakage_current"};
    if (drop.count(name)) return true;
    if (name == "cell" && only_ && (args.empty() || !only_->count(args[0]))) return true;
    return false;
  }

  void parse_body(Node& parent) {
    for (;;) {
      Tok t = next();
      if (t.k == Tk::End) fail("unexpected end of file in group " + parent.name);
      if (t.k == Tk::Punct && t.c == '}') return;
      if (t.k == Tk::Punct && t.c == ';') continue;
      if (t.k == Tk::Punct) fail(std::string("unexpected '") + t.c + "'");
      Node n;
      n.name = t.s;
      Tok u = next();
      if (u.k == Tk::Punct && u.c == ':') {
        Tok v = next();
        if (v.k == Tk::Punct) fail("missing value for " + n.name);
        n.value = v.s;
        // A simple attribute ends with ';' or, when that is missing (ASAP7
        // writes "area : 0.2" this way), at the end of the line.
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r')) ++p_;
        if (p_ < end_ && *p_ == ';') ++p_;
        parent.kids.push_back(std::move(n));
      } else if (u.k == Tk::Punct && u.c == '(') {
        n.args = read_args();
        if (peek_punct('{')) {
          next();
          if (skip(n.name, n.args)) {
            skip_group();
            continue;
          }
          n.group = true;
          parse_body(n);
        } else if (peek_punct(';')) {
          next();
        }
        parent.kids.push_back(std::move(n));
      } else {
        fail("expected ':' or '(' after " + n.name);
      }
    }
  }
};

struct Template {
  TableVar var1 = TableVar::None, var2 = TableVar::None;
  std::vector<double> idx1, idx2;
};

TableVar parse_var(const std::string& s) {
  if (s == "input_net_transition" || s == "input_transition_time") return TableVar::InputSlew;
  if (s == "total_output_net_capacitance") return TableVar::OutputLoad;
  if (s == "constrained_pin_transition") return TableVar::ConstrainedSlew;
  if (s == "related_pin_transition") return TableVar::RelatedSlew;
  return TableVar::None;
}

struct Units {
  double time = 1;  // to ps
  double cap = 1;   // to fF
};

double index_scale(TableVar v, const Units& u) {
  return v == TableVar::OutputLoad ? u.cap : (v == TableVar::None ? 1 : u.time);
}

Table build_table(const Node& n, const std::unordered_map<std::string, Template>& tpl, const Units& u,
                  const std::string& where) {
  Table t;
  const std::string tname = n.args.empty() ? "scalar" : n.args[0];
  if (tname != "scalar") {
    auto it = tpl.find(tname);
    if (it == tpl.end()) throw Error(where + ": unknown table template " + tname);
    t.var1 = it->second.var1;
    t.var2 = it->second.var2;
    t.idx1 = it->second.idx1;
    t.idx2 = it->second.idx2;
  }
  for (const auto& k : n.kids) {
    if (k.name == "index_1" && !k.args.empty()) t.idx1 = parse_number_list(k.args[0]);
    if (k.name == "index_2" && !k.args.empty()) t.idx2 = parse_number_list(k.args[0]);
    if (k.name == "index_3") throw Error(where + ": 3-D tables are not supported");
    if (k.name == "values")
      for (const auto& row : k.args) {
        auto r = parse_number_list(row);
        t.vals.insert(t.vals.end(), r.begin(), r.end());
      }
  }
  if (t.var2 == TableVar::None) t.idx2.clear();
  if (t.var1 == TableVar::None) t.idx1.clear();
  size_t want = std::max<size_t>(1, t.idx1.size()) * std::max<size_t>(1, t.idx2.size());
  if (t.vals.size() != want)
    throw Error(where + ": table has " + std::to_string(t.vals.size()) + " values, expected " +
                std::to_string(want));
  for (auto& x : t.idx1) x *= index_scale(t.var1, u);
  for (auto& x : t.idx2) x *= index_scale(t.var2, u);
  for (auto& x : t.vals) x *= u.time;
  return t;
}

Units parse_units(const Node& lib) {
  Units u;
  if (auto tu = lib.attr("time_unit")) {
    std::string s = *tu;
    double mult = 1;
    size_t k = 0;
    while (k < s.size() && (std::isdigit(static_cast<unsigned char>(s[k])) || s[k] == '.')) ++k;
    if (k) mult = to_double(s.substr(0, k), "time_unit");
    std::string unit = s.substr(k);
    double ps = unit == "ps" ? 1 : unit == "ns" ? 1e3 : unit == "fs" ? 1e-3 : unit == "us" ? 1e6 : 0;
    if (ps == 0) throw Error("unsupported time_unit " + s);
    u.time = mult * ps;
  }
  for (const auto& k : lib.kids)
    if (k.name == "capacitive_load_unit" && k.args.size() == 2) {
      double ff = k.args[1] == "ff" ? 1 : k.args[1] == "pf" ? 1e3 : 0;
      if (ff == 0) throw Error("unsupported capacitive_load_unit " + k.args[1]);
      u.cap = to_double(k.args[0], "capacitive_load_unit") * ff;
    }
  return u;
}

std::vector<std::string> split_ws(const std::string& s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    size_t j = i;
    while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
    if (j > i) out.push_back(s.substr(i, j - i));
    i = j;
  }
  return out;
}

std::unique_ptr<LibCell> build_cell(const Node& c, const std::unordered_map<std::string, Template>& tpl,
                                    const Units& u) {
  auto cell = std::make_unique<LibCell>();
  cell->name = c.args.at(0);
  std::vector<const Node*> pin_nodes;
  for (auto& k : c.kids) {
    if (!k.group) continue;
    if (k.name == "bus" || k.name == "bundle")
      throw Error("cell " + cell->name + ": bus/bundle pins are not supported");
    if (k.name != "pin") continue;
    for (const auto& pname : k.args) {
      LibPin p;
      p.name = pname;
      if (auto d = k.attr("direction"))
        p.dir = *d == "output" ? PinDir::Output : *d == "inout" ? PinDir::Inout
                : *d == "internal" ? PinDir::Internal : PinDir::Input;
      double cap = 0;
      if (auto v = k.attr("capacitance")) cap = to_double(*v, "capacitance");
      p.rise_cap = p.fall_cap = cap;
      if (auto v = k.attr("rise_capacitance")) p.rise_cap = to_double(*v, "rise_capacitance");
      if (auto v = k.attr("fall_capacitance")) p.fall_cap = to_double(*v, "fall_capacitance");
      p.rise_cap_min = p.rise_cap;
      p.fall_cap_min = p.fall_cap;
      for (const auto& a : k.kids) {
        if (a.name == "rise_capacitance_range" && a.args.size() == 2)
          p.rise_cap_min = to_double(a.args[0], "rise_capacitance_range");
        if (a.name == "fall_capacitance_range" && a.args.size() == 2)
          p.fall_cap_min = to_double(a.args[0], "fall_capacitance_range");
      }
      p.rise_cap *= u.cap;
      p.fall_cap *= u.cap;
      p.rise_cap_min *= u.cap;
      p.fall_cap_min *= u.cap;
      if (auto v = k.attr("clock")) p.is_clock = *v == "true";
      cell->pins.push_back(p);
      pin_nodes.push_back(&k);
    }
  }
  for (size_t pi = 0; pi < cell->pins.size(); ++pi) {
    const Node& pn = *pin_nodes[pi];
    for (auto& t : pn.kids) {
      if (!t.group || t.name != "timing") continue;
      const std::string where = cell->name + "/" + cell->pins[pi].name;
      const std::string* rp = t.attr("related_pin");
      if (!rp) throw Error(where + ": timing group without related_pin");
      LibArc proto;
      proto.to = static_cast<int>(pi);
      if (auto tt = t.attr("timing_type")) proto.type = parse_arc_type(*tt);
      if (proto.type == ArcType::Other) continue;
      if (auto ts = t.attr("timing_sense"))
        proto.sense = *ts == "positive_unate" ? Sense::Positive
                      : *ts == "negative_unate" ? Sense::Negative : Sense::NonUnate;
      if (auto w = t.attr("when")) proto.when = *w;
      for (auto& tb : t.kids) {
        if (!tb.group) continue;
        Table* dst = tb.name == "cell_rise"         ? &proto.cell_rise
                     : tb.name == "cell_fall"       ? &proto.cell_fall
                     : tb.name == "rise_transition" ? &proto.rise_tran
                     : tb.name == "fall_transition" ? &proto.fall_tran
                     : tb.name == "rise_constraint" ? &proto.rise_con
                     : tb.name == "fall_constraint" ? &proto.fall_con : nullptr;
        if (dst) *dst = build_table(tb, tpl, u, where + " " + tb.name);
      }
      for (const auto& rel : split_ws(*rp)) {
        LibArc a = proto;
        a.from = cell->pin_index(rel);
        if (a.from < 0) throw Error(where + ": related_pin " + rel + " not found");
        cell->arcs.push_back(std::move(a));
      }
    }
  }
  return cell;
}

}  // namespace

void Library::read(const std::string& path, const std::unordered_set<std::string>* only_cells) {
  read_text(read_file(path), path, only_cells);
}

void Library::read_text(const std::string& text, const std::string& name,
                        const std::unordered_set<std::string>* only_cells) {
  Parser parser(text, name, only_cells);
  Node lib = parser.parse_library();
  Units u = parse_units(lib);
  std::unordered_map<std::string, Template> tpl;
  for (const auto& k : lib.kids) {
    if (!k.group || k.name != "lu_table_template" || k.args.empty()) continue;
    Template t;
    if (auto v = k.attr("variable_1")) t.var1 = parse_var(*v);
    if (auto v = k.attr("variable_2")) t.var2 = parse_var(*v);
    for (const auto& i : k.kids) {
      if (i.name == "index_1" && !i.args.empty()) t.idx1 = parse_number_list(i.args[0]);
      if (i.name == "index_2" && !i.args.empty()) t.idx2 = parse_number_list(i.args[0]);
    }
    tpl[k.args[0]] = t;
  }
  for (const auto& k : lib.kids) {
    if (!k.group || k.name != "cell" || k.args.empty()) continue;
    auto cell = build_cell(k, tpl, u);
    std::string cname = cell->name;
    cells_[cname] = std::move(cell);
  }
}

const LibCell* Library::find(const std::string& cell) const {
  auto it = cells_.find(cell);
  return it == cells_.end() ? nullptr : it->second.get();
}

}  // namespace sta
