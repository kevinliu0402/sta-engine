#include "sdc.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <unordered_map>

#include "util.h"

namespace sta {

int Sdc::clock_index(const std::string& name) const {
  for (size_t i = 0; i < clocks.size(); ++i)
    if (clocks[i].name == name) return static_cast<int>(i);
  return -1;
}

namespace {

// A Tcl value: a string, or a collection of design objects.
struct Value {
  enum Kind : std::uint8_t { Str, Ports, Clocks, Nets, Design } kind = Str;
  std::string s;
  std::vector<int> items;
  static Value str(std::string x) {
    Value v;
    v.s = std::move(x);
    return v;
  }
};

class Interp {
 public:
  Interp(const Netlist& nl, Sdc& sdc, std::string file) : nl_(nl), sdc_(sdc), file_(std::move(file)) {
    sdc_.ports.assign(nl.ports.size(), PortConstraint{});
  }

  void run(const std::string& script) { eval(script); }

 private:
  const Netlist& nl_;
  Sdc& sdc_;
  std::string file_;
  int line_ = 1;
  std::unordered_map<std::string, Value> vars_;

  [[noreturn]] void fail(const std::string& m) const { throw Error(file_ + ":" + std::to_string(line_) + ": " + m); }

  // ------------------------------------------------------------ Tcl parsing

  Value eval(const std::string& s) {
    Value last;
    size_t i = 0;
    while (i < s.size()) {
      // skip blank space and command separators
      while (i < s.size() && (std::isspace(static_cast<unsigned char>(s[i])) || s[i] == ';')) {
        if (s[i] == '\n') ++line_;
        ++i;
      }
      if (i >= s.size()) break;
      if (s[i] == '#') {
        while (i < s.size() && s[i] != '\n') {
          if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '\n') ++i, ++line_;
          ++i;
        }
        continue;
      }
      int cmd_line = line_;
      std::vector<Value> words;
      for (;;) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' ||
                                (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '\n'))) {
          if (s[i] == '\\') {
            ++i;
            ++line_;
          }
          ++i;
        }
        if (i >= s.size() || s[i] == '\n' || s[i] == ';') break;
        words.push_back(word(s, i));
      }
      if (!words.empty()) {
        int save = line_;
        line_ = cmd_line;
        last = exec(words);
        line_ = save;
      }
    }
    return last;
  }

  // Matching close for an open brace/bracket at s[i]; returns index of the close.
  size_t match(const std::string& s, size_t i, char open, char close) {
    int depth = 0;
    for (size_t k = i; k < s.size(); ++k) {
      if (s[k] == '\\') {
        ++k;
        continue;
      }
      if (s[k] == open) ++depth;
      else if (s[k] == close && --depth == 0) return k;
    }
    fail(std::string("missing '") + close + "'");
  }

  Value word(const std::string& s, size_t& i) {
    if (s[i] == '{') {
      size_t e = match(s, i, '{', '}');
      Value v = Value::str(s.substr(i + 1, e - i - 1));
      for (char c : v.s)
        if (c == '\n') ++line_;
      i = e + 1;
      return v;
    }
    bool quoted = s[i] == '"';
    if (quoted) ++i;
    std::string text;
    Value only;  // a word that is exactly one substitution keeps its collection
    int parts = 0;
    bool single = true;
    while (i < s.size()) {
      char c = s[i];
      if (quoted ? c == '"' : (std::isspace(static_cast<unsigned char>(c)) || c == ';')) break;
      if (c == '[') {
        size_t e = match(s, i, '[', ']');
        Value v = eval(s.substr(i + 1, e - i - 1));
        i = e + 1;
        ++parts;
        only = v;
        text += to_string(v);
      } else if (c == '$') {
        size_t k = i + 1;
        std::string name;
        if (k < s.size() && s[k] == '{') {
          size_t e = s.find('}', k);
          name = s.substr(k + 1, e - k - 1);
          k = e + 1;
        } else {
          while (k < s.size() && (std::isalnum(static_cast<unsigned char>(s[k])) || s[k] == '_' || s[k] == ':')) ++k;
          name = s.substr(i + 1, k - i - 1);
        }
        auto it = vars_.find(name);
        if (it == vars_.end()) fail("no such variable $" + name);
        i = k;
        ++parts;
        only = it->second;
        text += to_string(it->second);
      } else if (c == '\\' && i + 1 < s.size()) {
        text += s[i + 1];
        i += 2;
        single = false;
      } else {
        text += c;
        ++i;
        single = false;
      }
    }
    if (quoted) {
      if (i >= s.size()) fail("missing '\"'");
      ++i;
    }
    if (parts == 1 && single) return only;
    return Value::str(text);
  }

  std::string to_string(const Value& v) const {
    if (v.kind == Value::Str) return v.s;
    std::string out;
    for (int x : v.items) {
      if (!out.empty()) out += ' ';
      out += object_name(v.kind, x);
    }
    return out;
  }

  std::string object_name(Value::Kind k, int x) const {
    switch (k) {
      case Value::Ports: return nl_.ports[static_cast<size_t>(x)].name;
      case Value::Clocks: return sdc_.clocks[static_cast<size_t>(x)].name;
      case Value::Nets: return nl_.net_names[static_cast<size_t>(x)];
      default: return "design";
    }
  }

  static std::vector<std::string> list_items(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
      while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
      if (i >= s.size()) break;
      if (s[i] == '{') {
        size_t e = s.find('}', i);
        out.push_back(s.substr(i + 1, e - i - 1));
        i = e + 1;
      } else {
        size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        out.push_back(s.substr(i, j - i));
        i = j;
      }
    }
    return out;
  }

  // ------------------------------------------------------------ objects

  Value ports_matching(const std::vector<std::string>& pats) {
    Value v;
    v.kind = Value::Ports;
    for (const auto& pat : pats) {
      bool any = false;
      for (size_t p = 0; p < nl_.ports.size(); ++p)
        if (glob_match(pat.c_str(), nl_.ports[p].name.c_str()) || glob_match(pat.c_str(), nl_.ports[p].base.c_str())) {
          v.items.push_back(static_cast<int>(p));
          any = true;
        }
      if (!any) fail("get_ports: no port matches " + pat);
    }
    return v;
  }

  Value clocks_matching(const std::vector<std::string>& pats) {
    Value v;
    v.kind = Value::Clocks;
    for (const auto& pat : pats) {
      bool any = false;
      for (size_t c = 0; c < sdc_.clocks.size(); ++c)
        if (glob_match(pat.c_str(), sdc_.clocks[c].name.c_str())) {
          v.items.push_back(static_cast<int>(c));
          any = true;
        }
      if (!any) fail("get_clocks: no clock matches " + pat);
    }
    return v;
  }

  Value nets_matching(const std::vector<std::string>& pats) {
    Value v;
    v.kind = Value::Nets;
    for (const auto& pat : pats) {
      bool any = false;
      for (size_t n = 2; n < nl_.net_names.size(); ++n)
        if (glob_match(pat.c_str(), nl_.net_names[n].c_str())) {
          v.items.push_back(static_cast<int>(n));
          any = true;
        }
      if (!any) fail("get_nets: no net matches " + pat);
    }
    return v;
  }

  Value as_ports(const Value& v) {
    if (v.kind == Value::Ports) return v;
    if (v.kind == Value::Str) return ports_matching(list_items(v.s));
    fail("expected ports");
  }
  Value as_clocks(const Value& v) {
    if (v.kind == Value::Clocks) return v;
    if (v.kind == Value::Str) return clocks_matching(list_items(v.s));
    fail("expected clocks");
  }

  // ------------------------------------------------------------ options

  struct Args {
    std::map<std::string, Value> opt;  // -flag -> value (empty Str for booleans)
    std::vector<Value> pos;
    bool has(const char* f) const { return opt.count(f) != 0; }
  };

  Args parse_args(const std::vector<Value>& w, const std::set<std::string>& with_value,
                  const std::set<std::string>& flags) {
    Args a;
    for (size_t k = 1; k < w.size(); ++k) {
      if (w[k].kind == Value::Str && w[k].s.size() > 1 && w[k].s[0] == '-' &&
          !std::isdigit(static_cast<unsigned char>(w[k].s[1])) && w[k].s[1] != '.') {
        const std::string& f = w[k].s;
        if (with_value.count(f)) {
          if (k + 1 >= w.size()) fail(f + " needs a value");
          a.opt[f] = w[++k];
        } else if (flags.count(f)) {
          a.opt[f] = Value{};
        } else {
          fail(w[0].s + ": unsupported option " + f);
        }
      } else {
        a.pos.push_back(w[k]);
      }
    }
    return a;
  }

  double num(const Value& v, const char* what) { return to_double(to_string(v), what); }

  // ------------------------------------------------------------ commands

  Value exec(const std::vector<Value>& w) {
    const std::string cmd = w[0].s;
    if (cmd == "set") {
      if (w.size() == 2) {
        auto it = vars_.find(w[1].s);
        if (it == vars_.end()) fail("no such variable " + w[1].s);
        return it->second;
      }
      if (w.size() != 3) fail("set: wrong number of arguments");
      vars_[w[1].s] = w[2];
      return w[2];
    }
    if (cmd == "current_design") {
      Value v;
      v.kind = Value::Design;
      return v;
    }
    if (cmd == "set_sdc_version" || cmd == "set_units" || cmd == "puts") return {};
    if (cmd == "get_ports") {
      auto a = parse_args(w, {}, {"-quiet"});
      std::vector<std::string> pats;
      for (const auto& p : a.pos)
        for (const auto& x : list_items(to_string(p))) pats.push_back(x);
      return ports_matching(pats);
    }
    if (cmd == "get_clocks") {
      auto a = parse_args(w, {}, {"-quiet"});
      std::vector<std::string> pats;
      for (const auto& p : a.pos)
        for (const auto& x : list_items(to_string(p))) pats.push_back(x);
      return clocks_matching(pats);
    }
    if (cmd == "get_nets") {
      auto a = parse_args(w, {}, {"-quiet", "-hierarchical"});
      std::vector<std::string> pats;
      for (const auto& p : a.pos)
        for (const auto& x : list_items(to_string(p))) pats.push_back(x);
      return nets_matching(pats);
    }
    if (cmd == "all_inputs" || cmd == "all_outputs") {
      Value v;
      v.kind = Value::Ports;
      PinDir want = cmd == "all_inputs" ? PinDir::Input : PinDir::Output;
      for (size_t p = 0; p < nl_.ports.size(); ++p)
        if (nl_.ports[p].dir == want || nl_.ports[p].dir == PinDir::Inout) v.items.push_back(static_cast<int>(p));
      return v;
    }
    if (cmd == "remove_from_collection") {
      if (w.size() != 3) fail("remove_from_collection: expected two collections");
      Value a = w[1], b = w[2];
      if (a.kind == Value::Str) a = as_ports(a);
      if (b.kind == Value::Str) b = a.kind == Value::Ports ? as_ports(b) : as_clocks(b);
      std::set<int> drop(b.items.begin(), b.items.end());
      Value r;
      r.kind = a.kind;
      for (int x : a.items)
        if (!drop.count(x)) r.items.push_back(x);
      return r;
    }
    if (cmd == "create_clock") {
      auto a = parse_args(w, {"-name", "-period", "-waveform"}, {"-add"});
      if (!a.has("-period")) fail("create_clock: -period is required");
      Clock c;
      c.period = num(a.opt["-period"], "-period");
      c.rise = 0;
      c.fall = c.period / 2;
      if (a.has("-waveform")) {
        auto e = list_items(to_string(a.opt["-waveform"]));
        if (e.size() != 2) fail("create_clock: -waveform needs two edges");
        c.rise = to_double(e[0], "-waveform");
        c.fall = to_double(e[1], "-waveform");
      }
      if (a.pos.size() > 1) fail("create_clock: more than one source list");
      if (!a.pos.empty()) c.ports = as_ports(a.pos[0]).items;
      if (a.has("-name")) c.name = a.opt["-name"].s;
      else if (!c.ports.empty()) c.name = nl_.ports[static_cast<size_t>(c.ports[0])].base;
      else fail("create_clock: a virtual clock needs -name");
      if (sdc_.clock_index(c.name) >= 0) fail("create_clock: clock " + c.name + " defined twice");
      sdc_.clocks.push_back(c);
      Value v;
      v.kind = Value::Clocks;
      v.items.push_back(static_cast<int>(sdc_.clocks.size()) - 1);
      return v;
    }
    if (cmd == "set_clock_transition") {
      auto a = parse_args(w, {}, {"-rise", "-fall", "-min", "-max"});
      if (a.has("-rise") || a.has("-fall")) fail("set_clock_transition: -rise/-fall are not supported");
      if (a.pos.size() != 2) fail("set_clock_transition: expected <value> <clocks>");
      double t = num(a.pos[0], "transition");
      for (int c : as_clocks(a.pos[1]).items) sdc_.clocks[static_cast<size_t>(c)].transition = t;
      return {};
    }
    if (cmd == "set_clock_uncertainty") {
      auto a = parse_args(w, {}, {"-setup", "-hold"});
      if (a.pos.size() != 2) fail("set_clock_uncertainty: expected <value> <clocks> (-from/-to not supported)");
      double u = num(a.pos[0], "uncertainty");
      bool setup = a.has("-setup") || !a.has("-hold");
      bool hold = a.has("-hold") || !a.has("-setup");
      for (int c : as_clocks(a.pos[1]).items) {
        if (setup) sdc_.clocks[static_cast<size_t>(c)].unc_setup = u;
        if (hold) sdc_.clocks[static_cast<size_t>(c)].unc_hold = u;
      }
      return {};
    }
    if (cmd == "set_max_transition") {
      auto a = parse_args(w, {}, {});
      if (a.pos.size() != 2 || a.pos[1].kind != Value::Design)
        fail("set_max_transition: only <value> [current_design] is supported");
      sdc_.max_transition = num(a.pos[0], "max transition");
      return {};
    }
    if (cmd == "set_input_transition") {
      auto a = parse_args(w, {}, {"-max", "-min"});
      if (a.pos.size() != 2) fail("set_input_transition: expected <value> <ports>");
      double t = num(a.pos[0], "transition");
      for (int p : as_ports(a.pos[1]).items) {
        sdc_.ports[static_cast<size_t>(p)].has_in_slew = true;
        sdc_.ports[static_cast<size_t>(p)].in_slew = t;
      }
      return {};
    }
    if (cmd == "set_input_delay" || cmd == "set_output_delay") {
      auto a = parse_args(w, {"-clock"}, {"-max", "-min", "-clock_fall", "-add_delay"});
      if (a.pos.size() != 2) fail(cmd + ": expected <value> <ports>");
      if (!a.has("-clock")) fail(cmd + ": -clock is required");
      int clk = sdc_.clock_index(to_string(a.opt["-clock"]));
      if (clk < 0) clk = as_clocks(a.opt["-clock"]).items.at(0);
      double d = num(a.pos[0], "delay");
      bool mx = a.has("-max") || !a.has("-min");
      bool mn = a.has("-min") || !a.has("-max");
      bool in = cmd == "set_input_delay";
      for (int p : as_ports(a.pos[1]).items) {
        auto& pc = sdc_.ports[static_cast<size_t>(p)];
        for (int m = 0; m < 2; ++m) {
          if ((m == 0 && !mx) || (m == 1 && !mn)) continue;
          if (in) {
            pc.has_in[m] = true;
            pc.in_delay[m] = d;
            pc.in_clock = clk;
            pc.in_clock_fall = a.has("-clock_fall");
          } else {
            pc.has_out[m] = true;
            pc.out_delay[m] = d;
            pc.out_clock = clk;
          }
        }
        if (!in && a.has("-clock_fall")) fail("set_output_delay -clock_fall is not supported");
      }
      return {};
    }
    if (cmd == "set_load") {
      auto a = parse_args(w, {}, {"-pin_load", "-max", "-min"});
      if (a.pos.size() != 2) fail("set_load: expected <value> <ports>");
      double c = num(a.pos[0], "load");
      for (int p : as_ports(a.pos[1]).items) sdc_.ports[static_cast<size_t>(p)].load = c;
      return {};
    }
    if (cmd == "set_false_path") {
      auto a = parse_args(w, {"-from", "-to"}, {"-setup", "-hold"});
      if (!a.pos.empty() || a.has("-setup") || a.has("-hold") || (a.has("-from") && a.has("-to")))
        fail("set_false_path: only -from <ports> or -to <ports> is supported");
      if (a.has("-from"))
        for (int p : as_ports(a.opt["-from"]).items) sdc_.ports[static_cast<size_t>(p)].false_from = true;
      if (a.has("-to"))
        for (int p : as_ports(a.opt["-to"]).items) sdc_.ports[static_cast<size_t>(p)].false_to = true;
      return {};
    }
    if (cmd == "set_ideal_network") {
      auto a = parse_args(w, {}, {"-no_propagate"});
      if (!a.has("-no_propagate")) fail("set_ideal_network: only -no_propagate is supported");
      for (const auto& v : a.pos) {
        Value n = v.kind == Value::Str ? nets_matching(list_items(v.s)) : v;
        if (n.kind != Value::Nets) fail("set_ideal_network: expected nets");
        sdc_.ideal_nets.insert(sdc_.ideal_nets.end(), n.items.begin(), n.items.end());
      }
      return {};
    }
    fail("unsupported command: " + cmd);
  }
};

}  // namespace

Sdc read_sdc(const std::string& text, const Netlist& nl, const std::string& file) {
  Sdc sdc;
  Interp in(nl, sdc, file);
  in.run(text);
  return sdc;
}

}  // namespace sta
