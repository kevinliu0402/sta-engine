// sta: command-line driver.
//
//   sta -lib a.lib[.gz] [-lib b.lib ...] -verilog net.v -top top -sdc c.sdc
//       [-paths N] [-dump_pins pins.tsv] [-dump_endpoints ends.tsv] [-dump_nets nets.tsv] [-dump_edges edges.tsv]
//       [-dump_clock_pins clock_pins.txt] [-preset_clear]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include "liberty.h"
#include "sdc.h"
#include "sta.h"
#include "util.h"
#include "verilog.h"

using namespace sta;

namespace {

double secs_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

void usage() {
  std::cerr << "usage: sta -lib <lib>... -verilog <netlist.v> -top <module> -sdc <file.sdc>\n"
               "           [-paths N] [-dump_pins out.tsv] [-dump_endpoints out.tsv] [-dump_nets out.tsv] [-dump_edges out.tsv]\n"
               "           [-dump_clock_pins out.txt] [-preset_clear]\n";
}

void print_summary(const Timer& t) {
  struct Agg {
    size_t n = 0, viol = 0;
    double wns = 0, tns = 0;
    bool any = false;
  };
  std::map<std::string, Agg> agg;
  // worst slack per endpoint pin and check kind (rise/fall merged)
  std::map<std::pair<int, int>, double> worst;
  for (const auto& ep : t.endpoints()) {
    auto key = std::make_pair(ep.vertex, static_cast<int>(ep.kind));
    auto it = worst.find(key);
    if (it == worst.end() || ep.slack < it->second) worst[key] = ep.slack;
  }
  for (auto& [key, s] : worst) {
    Agg& a = agg[check_name(static_cast<CheckKind>(key.second))];
    ++a.n;
    if (!a.any || s < a.wns) a.wns = s;
    a.any = true;
    if (s < 0) {
      ++a.viol;
      a.tns += s;
    }
  }
  std::printf("%-14s %10s %14s %16s %10s\n", "check", "endpoints", "WNS (ps)", "TNS (ps)", "violating");
  for (auto& [name, a] : agg)
    std::printf("%-14s %10zu %14.3f %16.3f %10zu\n", name.c_str(), a.n, a.wns, a.tns, a.viol);
}

void print_path(const Timer& t, const Endpoint& ep) {
  std::printf("\n%s check at %s (%s), slack %.3f ps\n", check_name(ep.kind), t.vertex_name(ep.vertex).c_str(),
              ep.edge == kRise ? "rise" : "fall", ep.slack);
  std::printf("  %-60s %-4s %10s %10s %10s %10s\n", "point", "edge", "load(fF)", "slew", "delay", "arrival");
  for (const auto& p : t.trace(ep))
    std::printf("  %-60s %-4s %10.3f %10.3f %10.3f %10.3f\n", t.vertex_name(p.vertex).c_str(),
                p.edge == kRise ? "R" : "F", p.load, p.slew, p.delay, p.arrival);
  std::printf("  data arrival %.3f, required %.3f (library/port value %.3f)\n", ep.arrival, ep.required, ep.margin);
}

void print_worst(const Timer& t, int n) {
  for (bool late : {true, false}) {
    std::vector<const Endpoint*> v;
    for (const auto& ep : t.endpoints())
      if (is_late(ep.kind) == late) v.push_back(&ep);
    std::sort(v.begin(), v.end(), [](const Endpoint* a, const Endpoint* b) { return a->slack < b->slack; });
    std::printf("\n==== worst %s paths ====\n", late ? "late (setup/recovery/output)" : "early (hold/removal/output)");
    for (int i = 0; i < n && i < static_cast<int>(v.size()); ++i) print_path(t, *v[static_cast<size_t>(i)]);
  }
}

std::string fmt(double x) {
  if (std::isnan(x)) return "NC";
  char b[32];
  std::snprintf(b, sizeof b, "%.3f", x);
  return b;
}

void dump_pins(const Timer& t, const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "w");
  if (!f) throw Error("cannot write " + path);
  std::fprintf(f,
               "pin\tarrival_max_rise\tarrival_max_fall\tarrival_min_rise\tarrival_min_fall\tslew_max_rise\t"
               "slew_max_fall\tslew_min_rise\tslew_min_fall\tslack_max\tslack_min\n");
  for (size_t v = 0; v < t.vertices().size(); ++v) {
    int i = static_cast<int>(v);
    std::fprintf(f, "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", t.vertex_name(i).c_str(),
                 fmt(t.arrival(i, kLate, kRise)).c_str(), fmt(t.arrival(i, kLate, kFall)).c_str(),
                 fmt(t.arrival(i, kEarly, kRise)).c_str(), fmt(t.arrival(i, kEarly, kFall)).c_str(),
                 fmt(t.slew(i, kLate, kRise)).c_str(), fmt(t.slew(i, kLate, kFall)).c_str(),
                 fmt(t.slew(i, kEarly, kRise)).c_str(), fmt(t.slew(i, kEarly, kFall)).c_str(),
                 fmt(t.slack(i, kLate)).c_str(), fmt(t.slack(i, kEarly)).c_str());
  }
  std::fclose(f);
}

void dump_endpoints(const Timer& t, const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "w");
  if (!f) throw Error("cannot write " + path);
  std::fprintf(f, "endpoint\tcheck\tedge\tarrival\trequired\tslack\n");
  for (const auto& ep : t.endpoints())
    std::fprintf(f, "%s\t%s\t%s\t%.3f\t%.3f\t%.3f\n", t.vertex_name(ep.vertex).c_str(), check_name(ep.kind),
                 ep.edge == kRise ? "rise" : "fall", ep.arrival, ep.required, ep.slack);
  std::fclose(f);
}

void dump_nets(const Netlist& nl, const Timer& t, const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "w");
  if (!f) throw Error("cannot write " + path);
  std::vector<int> fanout(nl.num_nets(), 0);
  for (const auto& v : t.vertices()) {
    if (v.net < 0) continue;
    PinDir d = v.inst < 0 ? (nl.ports[static_cast<size_t>(v.pin)].dir == PinDir::Output ? PinDir::Input : PinDir::Output)
                          : nl.insts[static_cast<size_t>(v.inst)].cell->pins[static_cast<size_t>(v.pin)].dir;
    if (d == PinDir::Input) ++fanout[static_cast<size_t>(v.net)];
  }
  std::fprintf(f, "net\tfanout\tload_ff\n");
  for (size_t n = 2; n < nl.num_nets(); ++n)
    std::fprintf(f, "%s\t%d\t%.4f\n", nl.net_names[n].c_str(), fanout[n], t.net_load(static_cast<int>(n)));
  std::fclose(f);
}

// Timing graph edges: a cell arc (from an input pin to an output pin of one
// instance, with its library cell) or a net connection (driver to load).
void dump_edges(const Netlist& nl, const Timer& t, const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "w");
  if (!f) throw Error("cannot write " + path);
  std::fprintf(f, "from\tto\tkind\tcell\n");
  for (const auto& e : t.edges()) {
    const Vertex& to = t.vertices()[static_cast<size_t>(e.to)];
    const char* cell = e.arc && to.inst >= 0 ? nl.insts[static_cast<size_t>(to.inst)].cell->name.c_str() : "-";
    std::fprintf(f, "%s\t%s\t%s\t%s\n", t.vertex_name(e.from).c_str(), t.vertex_name(e.to).c_str(),
                 e.arc ? "cell" : "net", cell);
  }
  std::fclose(f);
}

void dump_clock_pins(const Timer& t, const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "w");
  if (!f) throw Error("cannot write " + path);
  for (size_t v = 0; v < t.vertices().size(); ++v)
    if (t.is_clock_pin(static_cast<int>(v))) std::fprintf(f, "%s\n", t.vertex_name(static_cast<int>(v)).c_str());
  std::fclose(f);
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> libs;
  std::string verilog, top, sdc_file, pins_out, ends_out, nets_out, clk_out, edges_out;
  int paths = 1;
  Options opt;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) {
        usage();
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-lib") libs.push_back(val());
    else if (a == "-verilog") verilog = val();
    else if (a == "-top") top = val();
    else if (a == "-sdc") sdc_file = val();
    else if (a == "-paths") paths = std::stoi(val());
    else if (a == "-dump_pins") pins_out = val();
    else if (a == "-dump_endpoints") ends_out = val();
    else if (a == "-dump_nets") nets_out = val();
    else if (a == "-dump_edges") edges_out = val();
    else if (a == "-dump_clock_pins") clk_out = val();
    else if (a == "-preset_clear") opt.preset_clear_arcs = true;
    else {
      usage();
      return 2;
    }
  }
  if (libs.empty() || verilog.empty() || top.empty() || sdc_file.empty()) {
    usage();
    return 2;
  }
  try {
    auto t0 = std::chrono::steady_clock::now();
    std::string vtext = read_file(verilog);
    auto types = cell_types_in_verilog(vtext);
    std::unordered_set<std::string> used(types.begin(), types.end());
    Library lib;
    for (const auto& l : libs) lib.read(l, &used);
    double t_lib = secs_since(t0);

    auto t1 = std::chrono::steady_clock::now();
    Netlist nl = read_verilog(vtext, top, lib, verilog);
    Sdc sdc = read_sdc(read_file(sdc_file), nl, sdc_file);
    double t_read = secs_since(t1);

    auto t2 = std::chrono::steady_clock::now();
    Timer timer(nl, sdc, opt);
    timer.run();
    double t_sta = secs_since(t2);

    std::printf("design %s: %zu instances, %zu nets, %zu ports, %zu library cells used\n", top.c_str(),
                nl.insts.size(), nl.num_nets(), nl.ports.size(), lib.size());
    std::printf("timing graph: %zu pins, %zu edges, %zu clock pins, %zu loops broken\n", timer.vertices().size(),
                timer.num_edges(), timer.num_clock_pins(), timer.num_loops_broken());
    std::printf("runtime: libraries %.2f s, netlist+sdc %.2f s, timing %.2f s\n\n", t_lib, t_read, t_sta);
    print_summary(timer);
    if (paths > 0) print_worst(timer, paths);
    if (!pins_out.empty()) dump_pins(timer, pins_out);
    if (!ends_out.empty()) dump_endpoints(timer, ends_out);
    if (!nets_out.empty()) dump_nets(nl, timer, nets_out);
    if (!clk_out.empty()) dump_clock_pins(timer, clk_out);
    if (!edges_out.empty()) dump_edges(nl, timer, edges_out);
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
