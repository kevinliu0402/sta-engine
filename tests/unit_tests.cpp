// Unit tests: table lookup, Liberty / Verilog / SDC readers, and a small
// design whose timing is worked out by hand (see tests/data/tiny.lib).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_set>

#include "liberty.h"
#include "sdc.h"
#include "sta.h"
#include "util.h"
#include "verilog.h"

using namespace sta;

namespace {

int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_fail;                                                         \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
    }                                                                   \
  } while (0)

#define CHECK_NEAR(a, b)                                                                  \
  do {                                                                                    \
    ++g_checks;                                                                           \
    double a_ = (a), b_ = (b);                                                            \
    if (!(std::fabs(a_ - b_) < 1e-9)) {                                                   \
      ++g_fail;                                                                           \
      std::printf("  FAIL %s:%d: %s = %.9g, expected %.9g\n", __FILE__, __LINE__, #a, a_, b_); \
    }                                                                                     \
  } while (0)

#define CHECK_THROWS(stmt)          \
  do {                              \
    ++g_checks;                     \
    bool threw_ = false;            \
    try {                           \
      stmt;                         \
    } catch (const std::exception&) { \
      threw_ = true;                \
    }                               \
    if (!threw_) {                  \
      ++g_fail;                     \
      std::printf("  FAIL %s:%d: %s did not throw\n", __FILE__, __LINE__, #stmt); \
    }                               \
  } while (0)

void run(const char* name, const std::function<void()>& f) {
  int before = g_fail;
  try {
    f();
  } catch (const std::exception& e) {
    ++g_fail;
    std::printf("  FAIL %s: exception: %s\n", name, e.what());
  }
  std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", name);
}

const std::string kData = "tests/data/";

Table make_table(std::vector<double> i1, std::vector<double> i2, std::vector<double> v) {
  Table t;
  t.var1 = TableVar::InputSlew;
  t.var2 = TableVar::OutputLoad;
  t.idx1 = std::move(i1);
  t.idx2 = std::move(i2);
  t.vals = std::move(v);
  return t;
}

struct Design {
  Library lib;
  Netlist nl;
  Sdc sdc;
};

// Loads the tiny design; `edit` may change the library text first.
Design load_tiny(const std::function<void(std::string&)>& edit = nullptr) {
  Design d;
  std::string lib = read_file(kData + "tiny.lib");
  if (edit) edit(lib);
  d.lib.read_text(lib, "tiny.lib");
  d.nl = read_verilog(read_file(kData + "tiny.v"), "tiny", d.lib, "tiny.v");
  d.sdc = read_sdc(read_file(kData + "tiny.sdc"), d.nl, "tiny.sdc");
  return d;
}

double worst(const Timer& t, const std::string& pin, CheckKind k) {
  int v = t.find_vertex(pin);
  double s = NAN;
  for (const auto& ep : t.endpoints())
    if (ep.vertex == v && ep.kind == k && (std::isnan(s) || ep.slack < s)) s = ep.slack;
  return s;
}

}  // namespace

int main() {
  run("table: grid points, bilinear interior, linear extrapolation", [] {
    Table t = make_table({10, 50}, {1, 5}, {0, 10, 20, 40});
    CHECK_NEAR(t.lookup(10, 1), 0);
    CHECK_NEAR(t.lookup(50, 5), 40);
    CHECK_NEAR(t.lookup(30, 3), (0 + 10 + 20 + 40) / 4.0);  // bilinear centre
    CHECK_NEAR(t.lookup(30, 1), 10);
    // A linear table (10 + 0.5 s + 4 c) extrapolates exactly on every side.
    Table lin = make_table({10, 50}, {1, 5}, {19, 35, 39, 55});
    CHECK_NEAR(lin.lookup(90, 1), 10 + 45 + 4);
    CHECK_NEAR(lin.lookup(2, 0.5), 10 + 1 + 2);
    CHECK_NEAR(lin.lookup(100, 9), 10 + 50 + 36);
    // eval picks (slew, load) by the table's variable order.
    Table swapped = lin;
    swapped.var1 = TableVar::OutputLoad;
    swapped.var2 = TableVar::InputSlew;
    swapped.idx1 = {1, 5};
    swapped.idx2 = {10, 50};
    swapped.vals = {19, 39, 35, 55};
    CHECK_NEAR(swapped.eval(30, 3), lin.eval(30, 3));
  });

  run("table: 1-D and scalar", [] {
    Table t;
    t.var1 = TableVar::InputSlew;
    t.idx1 = {0, 10};
    t.vals = {1, 3};
    CHECK_NEAR(t.lookup(5, 0), 2);
    CHECK_NEAR(t.lookup(20, 0), 5);
    Table s;
    s.vals = {7};
    CHECK_NEAR(s.lookup(123, 456), 7);
  });

  run("liberty: units, missing ';', pins, arcs", [] {
    Library lib;
    lib.read_text(read_file(kData + "tiny.lib"), "tiny.lib");
    CHECK(lib.size() == 3);  // BUF has "area : 1.0" without ';'
    const LibCell* dff = lib.find("DFF");
    CHECK(dff != nullptr);
    if (!dff) return;
    const LibPin& clk = dff->pins[static_cast<size_t>(dff->pin_index("CLK"))];
    CHECK(clk.is_clock);
    CHECK_NEAR(dff->pins[static_cast<size_t>(dff->pin_index("D"))].rise_cap, 1.5);
    int setup = 0, hold = 0, edge = 0;
    for (const auto& a : dff->arcs) {
      setup += a.type == ArcType::SetupRising;
      hold += a.type == ArcType::HoldRising;
      edge += a.type == ArcType::RisingEdge;
    }
    CHECK(setup == 1 && hold == 1 && edge == 1);

    // ns / pF units are converted to ps / fF.
    std::string text = read_file(kData + "tiny.lib");
    auto rep = [&](const std::string& a, const std::string& b) { text.replace(text.find(a), a.size(), b); };
    rep("\"1ps\"", "\"1ns\"");
    rep("(1, ff)", "(1, pf)");
    Library ns;
    ns.read_text(text, "tiny_ns.lib");
    const LibCell* buf = ns.find("BUF");
    CHECK_NEAR(buf->pins[0].rise_cap, 2000);
    CHECK_NEAR(buf->arcs[0].cell_rise.eval(10000, 1000), 19000);
  });

  run("liberty: only_cells filter and errors", [] {
    std::unordered_set<std::string> only{"INV"};
    Library lib;
    lib.read_text(read_file(kData + "tiny.lib"), "tiny.lib", &only);
    CHECK(lib.size() == 1 && lib.find("INV") && !lib.find("BUF"));
    Library bad;
    CHECK_THROWS(bad.read_text("library (x) { cell (A) { pin (Y) { direction : output; timing () { "
                               "related_pin : \"Z\"; } } } }",
                               "bad.lib"));
  });

  run("verilog: hierarchy, escaped names, concat, assign, constants", [] {
    Library lib;
    lib.read_text(read_file(kData + "tiny.lib"), "tiny.lib");
    const std::string v = R"(
      module leaf (a, y); input a; output y; INV i0 (.A(a), .Y(y)); endmodule
      module top (d, q, k);
        input [1:0] d; output [2:0] q; output k;
        wire \w$x ;
        leaf \u_s[0]  (.a(d[0]), .y(\w$x ));
        leaf u_pos (d[1], q[2]);
        assign q[1:0] = {\w$x , d[1]};
        assign k = 1'b1;
      endmodule)";
    auto types = cell_types_in_verilog(v);
    // a superset is fine (module names too): it only filters which cells are read
    CHECK(std::find(types.begin(), types.end(), "INV") != types.end());
    Netlist nl = read_verilog(v, "top", lib, "t.v");
    CHECK(nl.insts.size() == 2);
    CHECK(nl.insts[0].name == "u_s[0]/i0");
    CHECK(nl.insts[1].name == "u_pos/i0");
    auto port = [&](const std::string& n) {
      for (const auto& p : nl.ports)
        if (p.name == n) return p.net;
      return -99;
    };
    int y0 = nl.insts[0].pin_net[static_cast<size_t>(nl.insts[0].cell->pin_index("Y"))];
    int y1 = nl.insts[1].pin_net[static_cast<size_t>(nl.insts[1].cell->pin_index("Y"))];
    CHECK(port("q[1]") == y0);
    CHECK(port("q[0]") == port("d[1]"));
    CHECK(port("q[2]") == y1);
    CHECK(port("k") == Netlist::kConst1);
    CHECK_THROWS(read_verilog(v, "nosuchtop", lib, "t.v"));
    CHECK_THROWS(read_verilog("module m (a); input a; FOO u (.A(a)); endmodule", "m", lib, "t.v"));
  });

  run("sdc: variables, collections, unknown command", [] {
    Design d = load_tiny();
    CHECK(d.sdc.clocks.size() == 1);
    const Clock& c = d.sdc.clocks[0];
    CHECK_NEAR(c.period, 1000);
    CHECK_NEAR(c.fall, 500);
    CHECK_NEAR(c.transition, 20);
    CHECK_NEAR(c.unc_setup, 50);
    CHECK_NEAR(c.unc_hold, 10);
    CHECK_THROWS(read_sdc("set_multicycle_path 2 -from [get_ports in]", d.nl, "x.sdc"));
  });

  run("timing: hand-computed arrivals, slews and slacks", [] {
    Design d = load_tiny();
    Timer t(d.nl, d.sdc);
    t.run();
    int buf_y = t.find_vertex("u1/Y"), q = t.find_vertex("r1[0]/Q"), out = t.find_vertex("out");
    CHECK(buf_y >= 0 && q >= 0 && out >= 0);
    // u1: input slew 30, load 1.5 (D pin)
    CHECK_NEAR(t.arrival(buf_y, kLate, kRise), 100 + 10 + 15 + 6);
    CHECK_NEAR(t.slew(buf_y, kLate, kFall), 5 + 7.5 + 12);
    // clk->Q: clock slew 20, load 2 (INV A)
    CHECK_NEAR(t.arrival(q, kLate, kRise), 10 + 10 + 8);
    CHECK_NEAR(t.slew(q, kEarly, kRise), 5 + 5 + 16);
    // INV: slew 26, load 3 (set_load)
    CHECK_NEAR(t.arrival(out, kLate, kFall), 28 + 10 + 13 + 12);
    CHECK_NEAR(t.slew(out, kLate, kRise), 5 + 6.5 + 24);
    // setup: 0 + 1000 - (20 + 2.45 + 2) - 50 ; hold: 0 + (5 + 2.45) + 10
    CHECK_NEAR(worst(t, "r1[0]/D", CheckKind::Setup), 1000 - 24.45 - 50 - 131);
    CHECK_NEAR(worst(t, "r1[0]/D", CheckKind::Hold), 131 - 17.45);
    CHECK_NEAR(worst(t, "out", CheckKind::OutputSetup), 1000 - 200 - 50 - 63);
    CHECK_NEAR(worst(t, "out", CheckKind::OutputHold), 63 - (-200 + 10));
    CHECK_NEAR(t.slack(t.find_vertex("u1/A"), kLate), 794.55);
    CHECK(t.num_clock_pins() == 1);
    CHECK(t.is_clock_pin(t.find_vertex("r1[0]/CLK")) && !t.is_clock_pin(q));
  });

  run("timing: early load from capacitance range; check margin uses worse slew", [] {
    // D gets a capacitance range 0.5..1.5: the early load on u1/Y drops to 0.5.
    Design d = load_tiny([](std::string& s) {
      const std::string a = "capacitance : 1.5;";
      s.replace(s.find(a), a.size(),
                "capacitance : 1.5; rise_capacitance_range (0.5, 1.5); fall_capacitance_range (0.5, 1.5);");
    });
    Timer t(d.nl, d.sdc);
    t.run();
    int dv = t.find_vertex("r1[0]/D");
    CHECK_NEAR(t.arrival(dv, kEarly, kRise), 100 + 10 + 15 + 2);
    CHECK_NEAR(t.slew(dv, kEarly, kRise), 5 + 7.5 + 4);
    CHECK_NEAR(t.slew(dv, kLate, kRise), 24.5);
    // hold margin = max(hold(24.5), hold(16.5)) = 7.45, as PrimeTime does
    CHECK_NEAR(worst(t, "r1[0]/D", CheckKind::Hold), 127 - 17.45);
  });

  run("timing: false path and missing input delay leave inputs unchecked", [] {
    Design d = load_tiny();
    Sdc s = read_sdc(read_file(kData + "tiny.sdc") + "set_false_path -from [get_ports in]\n", d.nl, "x.sdc");
    Timer t(d.nl, s);
    t.run();
    CHECK(std::isnan(worst(t, "r1[0]/D", CheckKind::Setup)));
    CHECK_NEAR(t.arrival(t.find_vertex("r1[0]/D"), kLate, kRise), 131);  // still reported
    CHECK(!std::isnan(worst(t, "out", CheckKind::OutputSetup)));
  });

  run("timing: wire capacitance adds to the net load and can be reset", [] {
    Design d = load_tiny();
    Timer t(d.nl, d.sdc);
    int buf_y = t.find_vertex("u1/Y");
    std::vector<double> wire(d.nl.num_nets(), 0.0);
    wire[static_cast<size_t>(t.vertices()[static_cast<size_t>(buf_y)].net)] = 2.0;
    t.set_wire_cap(wire);
    t.run();
    CHECK_NEAR(t.arrival(buf_y, kLate, kRise), 100 + 10 + 15 + 4 * 3.5);  // load 1.5 + 2
    std::fill(wire.begin(), wire.end(), 0.0);
    t.set_wire_cap(wire);
    t.run();
    CHECK_NEAR(t.arrival(buf_y, kLate, kRise), 100 + 10 + 15 + 6);
    CHECK_THROWS(t.set_wire_cap(std::vector<double>(1, 0.0)));
  });

  run("timing: wire delay and slew degradation on net edges", [] {
    Design d = load_tiny();
    Timer t(d.nl, d.sdc);
    int buf_y = t.find_vertex("u1/Y"), dpin = t.find_vertex("r1[0]/D");
    std::vector<double> wd(t.num_edges(), 0.0), ws(t.num_edges(), 0.0);
    int net_edge = -1;
    for (size_t e = 0; e < t.edges().size(); ++e)
      if (!t.edges()[e].arc && t.edges()[e].from == buf_y && t.edges()[e].to == dpin) net_edge = static_cast<int>(e);
    CHECK(net_edge >= 0);
    if (net_edge < 0) return;
    wd[static_cast<size_t>(net_edge)] = 7;
    ws[static_cast<size_t>(net_edge)] = 9;
    t.set_wire_delay(wd, ws);
    t.run();
    CHECK_NEAR(t.arrival(dpin, kLate, kRise), 131 + 7);
    double s0 = 5 + 7.5 + 12;  // u1/Y late fall slew from the earlier test
    CHECK_NEAR(t.slew(dpin, kLate, kFall), std::sqrt(s0 * s0 + 81));
    CHECK_NEAR(t.slack(buf_y, kLate), t.slack(dpin, kLate));  // required time moved back by the wire delay too
    t.set_wire_delay({}, {});
    t.run();
    CHECK_NEAR(t.arrival(dpin, kLate, kRise), 131);
    CHECK_THROWS(t.set_wire_delay(std::vector<double>(1, 0.0), std::vector<double>(1, 0.0)));
  });

  run("timing: effective capacitance of a resistive (pi) load", [] {
    Design d = load_tiny();
    Timer t(d.nl, d.sdc);
    int buf_y = t.find_vertex("u1/Y");
    size_t net = static_cast<size_t>(t.vertices()[static_cast<size_t>(buf_y)].net);
    std::vector<double> wire(d.nl.num_nets(), 0.0);
    wire[net] = 2.0;  // total load 3.5 fF
    t.set_wire_cap(wire);
    t.run();
    double lumped = t.arrival(buf_y, kLate, kRise);
    CHECK_NEAR(lumped, 100 + 10 + 15 + 4 * 3.5);
    std::vector<Timer::PiLoad> pi(d.nl.num_nets());
    pi[net] = {0.5, 0.0};  // r = 0: no shielding
    t.set_net_pi(pi);
    t.run();
    CHECK_NEAR(t.arrival(buf_y, kLate, kRise), lumped);
    pi[net] = {0.5, 2000.0};
    t.set_net_pi(pi);
    t.run();
    double mid = t.arrival(buf_y, kLate, kRise);
    pi[net] = {0.5, 1e9};  // far end fully shielded: the driver sees c_near
    t.set_net_pi(pi);
    t.run();
    double shielded = t.arrival(buf_y, kLate, kRise);
    CHECK(mid < lumped - 0.1);
    CHECK(shielded < mid);
    CHECK(shielded > 100 + 10 + 15 + 4 * 0.5 - 1e-6);
    CHECK(shielded < 100 + 10 + 15 + 4 * 0.5 + 0.1);
    t.set_net_pi({});
    t.run();
    CHECK_NEAR(t.arrival(buf_y, kLate, kRise), lumped);
    CHECK_THROWS(t.set_net_pi(std::vector<Timer::PiLoad>(1)));
  });

  std::printf("\n%d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
