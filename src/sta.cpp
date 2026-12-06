#include "sta.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <unordered_map>

#include "util.h"

namespace sta {

static const double kNaN = std::numeric_limits<double>::quiet_NaN();

const char* check_name(CheckKind k) {
  switch (k) {
    case CheckKind::Setup: return "setup";
    case CheckKind::Hold: return "hold";
    case CheckKind::Recovery: return "recovery";
    case CheckKind::Removal: return "removal";
    case CheckKind::OutputSetup: return "output_setup";
    case CheckKind::OutputHold: return "output_hold";
  }
  return "?";
}

bool is_late(CheckKind k) {
  return k == CheckKind::Setup || k == CheckKind::Recovery || k == CheckKind::OutputSetup;
}

Timer::Timer(const Netlist& nl, const Sdc& sdc, Options opt) : nl_(nl), sdc_(sdc), opt_(opt) { build(); }

// ------------------------------------------------------------------ graph

void Timer::build() {
  inst_base_.resize(nl_.insts.size());
  for (size_t i = 0; i < nl_.insts.size(); ++i) {
    inst_base_[i] = static_cast<int>(vtx_.size());
    const Instance& inst = nl_.insts[i];
    for (size_t p = 0; p < inst.cell->pins.size(); ++p)
      vtx_.push_back({static_cast<int>(i), static_cast<int>(p), inst.pin_net[p]});
  }
  size_t port_base = vtx_.size();
  for (size_t p = 0; p < nl_.ports.size(); ++p) vtx_.push_back({-1, static_cast<int>(p), nl_.ports[p].net});

  // drivers and loads of every net
  std::vector<std::vector<int>> drv(nl_.num_nets()), ld(nl_.num_nets());
  net_cap_.assign(nl_.num_nets() * 4, 0.0);
  for (size_t v = 0; v < port_base; ++v) {
    const Vertex& x = vtx_[v];
    if (x.net < 0) continue;
    const LibPin& lp = nl_.insts[static_cast<size_t>(x.inst)].cell->pins[static_cast<size_t>(x.pin)];
    if (lp.dir == PinDir::Output || lp.dir == PinDir::Inout) drv[static_cast<size_t>(x.net)].push_back(static_cast<int>(v));
    if (lp.dir == PinDir::Input || lp.dir == PinDir::Inout) {
      ld[static_cast<size_t>(x.net)].push_back(static_cast<int>(v));
      size_t n = static_cast<size_t>(x.net) * 4;
      net_cap_[n + static_cast<size_t>(kLate * 2 + kRise)] += lp.rise_cap;
      net_cap_[n + static_cast<size_t>(kLate * 2 + kFall)] += lp.fall_cap;
      net_cap_[n + static_cast<size_t>(kEarly * 2 + kRise)] += lp.rise_cap_min;
      net_cap_[n + static_cast<size_t>(kEarly * 2 + kFall)] += lp.fall_cap_min;
    }
  }
  for (size_t p = 0; p < nl_.ports.size(); ++p) {
    int v = static_cast<int>(port_base + p);
    const Port& port = nl_.ports[p];
    if (port.net < 0) continue;
    if (port.dir == PinDir::Input || port.dir == PinDir::Inout) drv[static_cast<size_t>(port.net)].push_back(v);
    if (port.dir == PinDir::Output || port.dir == PinDir::Inout) {
      ld[static_cast<size_t>(port.net)].push_back(v);
      for (int k = 0; k < 4; ++k) net_cap_[static_cast<size_t>(port.net) * 4 + static_cast<size_t>(k)] += sdc_.ports[p].load;
    }
  }

  pin_cap_ = net_cap_;

  out_.assign(vtx_.size(), {});
  in_.assign(vtx_.size(), {});
  auto add = [&](int a, int b, const LibArc* arc) {
    int id = static_cast<int>(edges_.size());
    edges_.push_back({a, b, arc});
    out_[static_cast<size_t>(a)].push_back(id);
    in_[static_cast<size_t>(b)].push_back(id);
  };
  for (size_t n = 2; n < nl_.num_nets(); ++n)  // constants (nets 0/1) carry no timing
    for (int d : drv[n])
      for (int l : ld[n])
        if (d != l) add(d, l, nullptr);
  for (size_t i = 0; i < nl_.insts.size(); ++i) {
    const LibCell& c = *nl_.insts[i].cell;
    for (const LibArc& a : c.arcs) {
      if (!is_delay_arc(a.type)) continue;
      if ((a.type == ArcType::Preset || a.type == ArcType::Clear) && !opt_.preset_clear_arcs) continue;
      add(inst_base_[i] + a.from, inst_base_[i] + a.to, &a);
    }
  }

  ideal_.assign(vtx_.size(), 0);
  for (int n : sdc_.ideal_nets) {
    for (int d : drv[static_cast<size_t>(n)]) ideal_[static_cast<size_t>(d)] = 1;
    for (int l : ld[static_cast<size_t>(n)]) ideal_[static_cast<size_t>(l)] = 1;
  }
}

void Timer::set_wire_cap(const std::vector<double>& cap_per_net) {
  if (cap_per_net.size() != nl_.num_nets()) throw std::runtime_error("set_wire_cap: one value per net expected");
  for (size_t n = 0; n < nl_.num_nets(); ++n)
    for (size_t k = 0; k < 4; ++k) net_cap_[n * 4 + k] = pin_cap_[n * 4 + k] + cap_per_net[n];
}

void Timer::set_wire_delay(std::vector<double> delay_per_edge, std::vector<double> slew_per_edge) {
  if ((!delay_per_edge.empty() && delay_per_edge.size() != edges_.size()) ||
      slew_per_edge.size() != delay_per_edge.size())
    throw std::runtime_error("set_wire_delay: one value per edge expected");
  wire_d_ = std::move(delay_per_edge);
  wire_s_ = std::move(slew_per_edge);
}

std::string Timer::vertex_name(int v) const {
  const Vertex& x = vtx_[static_cast<size_t>(v)];
  if (x.inst < 0) return nl_.ports[static_cast<size_t>(x.pin)].name;
  const Instance& i = nl_.insts[static_cast<size_t>(x.inst)];
  return i.name + "/" + i.cell->pins[static_cast<size_t>(x.pin)].name;
}

int Timer::find_vertex(const std::string& name) const {
  for (size_t v = 0; v < vtx_.size(); ++v)
    if (vertex_name(static_cast<int>(v)) == name) return static_cast<int>(v);
  return -1;
}

double Timer::load(int v, int m, int e) const {
  int n = vtx_[static_cast<size_t>(v)].net;
  if (n < 0) return 0;
  if (ideal_[static_cast<size_t>(v)]) return 0;
  return net_cap_[static_cast<size_t>(n) * 4 + static_cast<size_t>(m) * 2 + static_cast<size_t>(e)];
}

int Timer::out_edges(const LibArc& a, int in_e) {
  int r;
  switch (a.type) {
    case ArcType::RisingEdge: return in_e == kRise ? 3 : 0;
    case ArcType::FallingEdge: return in_e == kFall ? 3 : 0;
    default: break;
  }
  switch (a.sense) {
    case Sense::Positive: r = 1 << in_e; break;
    case Sense::Negative: r = 1 << (1 - in_e); break;
    default: r = 3; break;
  }
  if (a.type == ArcType::CombinationalRise) r &= 1;
  if (a.type == ArcType::CombinationalFall) r &= 2;
  return r;
}

void Timer::set_net_pi(std::vector<PiLoad> pi_per_net) {
  if (!pi_per_net.empty() && pi_per_net.size() != nl_.num_nets()) throw Error("set_net_pi: one entry per net");
  pi_ = std::move(pi_per_net);
}

double Timer::effective_cap(const Table& st, double in_slew, double c, int net) const {
  const PiLoad& p = pi_[static_cast<size_t>(net)];
  double c1 = std::min(p.c_near, c), c2 = c - c1;
  double tau = p.r * c2 * 1e-3;  // ohm * fF = 1e-3 ps
  if (tau <= 0 || !st.valid()) return c;
  double ceff = c;
  for (int i = 0; i < 4; ++i) {
    double t = std::max(st.eval(in_slew, ceff), 1e-3) / 0.8;  // 10-90% slew -> full ramp
    double x = t / tau;
    ceff = c1 + c2 * (1.0 - (1.0 - std::exp(-x)) / x);
  }
  return ceff;
}

bool Timer::arc_delay(const LibArc& a, int from_v, int to_v, int m, int in_e, int out_e, double& d,
                      double& s) const {
  const Table& dt = out_e == kRise ? a.cell_rise : a.cell_fall;
  const Table& st = out_e == kRise ? a.rise_tran : a.fall_tran;
  if (!dt.valid()) return false;
  double in_slew = slew_[idx(from_v, m, in_e)];
  double c = load(to_v, m, out_e);
  int net = vtx_[static_cast<size_t>(to_v)].net;
  if (!pi_.empty() && net >= 0 && !ideal_[static_cast<size_t>(to_v)]) c = effective_cap(st, in_slew, c, net);
  d = dt.eval(in_slew, c);
  s = st.valid() ? st.eval(in_slew, c) : 0;
  if (ideal_[static_cast<size_t>(to_v)]) s = 0;  // ideal net: no transition degradation
  return true;
}

// ------------------------------------------------------------------ clocks

void Timer::mark_clocks() {
  clock_of_.assign(vtx_.size(), -1);
  clock_inv_.assign(vtx_.size(), 0);
  size_t port_base = vtx_.size() - nl_.ports.size();
  for (size_t c = 0; c < sdc_.clocks.size(); ++c) {
    std::deque<int> q;
    for (int p : sdc_.clocks[c].ports) {
      int v = static_cast<int>(port_base) + p;
      clock_of_[static_cast<size_t>(v)] = static_cast<int>(c);
      q.push_back(v);
    }
    while (!q.empty()) {
      int v = q.front();
      q.pop_front();
      for (int eid : out_[static_cast<size_t>(v)]) {
        const EdgeT& e = edges_[static_cast<size_t>(eid)];
        bool inv = clock_inv_[static_cast<size_t>(v)];
        if (e.arc) {
          // through buffers and inverters only; flops end the clock network
          if (e.arc->type != ArcType::Combinational) continue;
          if (e.arc->sense == Sense::NonUnate) continue;
          if (e.arc->sense == Sense::Negative) inv = !inv;
        }
        size_t t = static_cast<size_t>(e.to);
        if (clock_of_[t] >= 0) {
          if (clock_of_[t] != static_cast<int>(c)) throw Error("clock networks overlap at " + vertex_name(e.to));
          continue;
        }
        clock_of_[t] = static_cast<int>(c);
        clock_inv_[t] = static_cast<char>(inv);
        q.push_back(e.to);
      }
    }
  }
  clock_pins_ = 0;
  for (size_t v = 0; v < port_base; ++v)
    if (clock_of_[v] >= 0) {
      const LibPin& lp = nl_.insts[static_cast<size_t>(vtx_[v].inst)].cell->pins[static_cast<size_t>(vtx_[v].pin)];
      if (lp.dir == PinDir::Input) ++clock_pins_;
    }
}

// ------------------------------------------------------------------ order

void Timer::levelize() {
  // Kahn's algorithm over edges, ignoring edges into clock-network vertices
  // (their times come from the ideal clock). Loops are broken by releasing a
  // remaining vertex with the fewest unresolved inputs.
  std::vector<int> indeg(vtx_.size(), 0);
  for (const EdgeT& e : edges_)
    if (clock_of_[static_cast<size_t>(e.to)] < 0) ++indeg[static_cast<size_t>(e.to)];
  std::vector<int> q;
  for (size_t v = 0; v < vtx_.size(); ++v)
    if (indeg[v] == 0) q.push_back(static_cast<int>(v));
  topo_.clear();
  std::vector<char> done(vtx_.size(), 0);
  size_t head = 0;
  loops_ = 0;
  for (;;) {
    while (head < q.size()) {
      int v = q[head++];
      if (done[static_cast<size_t>(v)]) continue;
      done[static_cast<size_t>(v)] = 1;
      topo_.push_back(v);
      for (int eid : out_[static_cast<size_t>(v)]) {
        int t = edges_[static_cast<size_t>(eid)].to;
        if (clock_of_[static_cast<size_t>(t)] >= 0) continue;
        if (--indeg[static_cast<size_t>(t)] == 0) q.push_back(t);
      }
    }
    if (topo_.size() == vtx_.size()) break;
    int best = -1;
    for (size_t v = 0; v < vtx_.size(); ++v)
      if (!done[v] && (best < 0 || indeg[v] < indeg[static_cast<size_t>(best)])) best = static_cast<int>(v);
    ++loops_;
    indeg[static_cast<size_t>(best)] = 0;
    q.push_back(best);
  }
}

// ------------------------------------------------------------------ forward

void Timer::seed() {
  arr_.assign(vtx_.size() * 4, kNaN);
  slew_.assign(vtx_.size() * 4, kNaN);
  pred_.assign(vtx_.size() * 4, Pred{});
  unclocked_.assign(vtx_.size() * 4, 0);
  for (size_t v = 0; v < vtx_.size(); ++v) {
    int c = clock_of_[v];
    if (c < 0) continue;
    const Clock& ck = sdc_.clocks[static_cast<size_t>(c)];
    bool inv = clock_inv_[v];
    for (int m = 0; m < 2; ++m) {
      arr_[idx(static_cast<int>(v), m, kRise)] = inv ? ck.fall : ck.rise;
      arr_[idx(static_cast<int>(v), m, kFall)] = inv ? ck.rise : ck.fall;
      slew_[idx(static_cast<int>(v), m, kRise)] = ck.transition;
      slew_[idx(static_cast<int>(v), m, kFall)] = ck.transition;
    }
  }
  size_t port_base = vtx_.size() - nl_.ports.size();
  for (size_t p = 0; p < nl_.ports.size(); ++p) {
    int v = static_cast<int>(port_base + p);
    const PortConstraint& pc = sdc_.ports[p];
    if (clock_of_[static_cast<size_t>(v)] >= 0) continue;
    if (nl_.ports[p].dir == PinDir::Output) continue;
    for (int m = 0; m < 2; ++m) {
      if (!pc.has_in[m] || pc.false_from) {
        // unclocked input (no input delay, or false path -from): reported with
        // its input delay (0 if none) and slew, but never checked
        for (int e = 0; e < 2; ++e) {
          arr_[idx(v, m, e)] = pc.has_in[m] ? pc.in_delay[m] : 0;
          slew_[idx(v, m, e)] = pc.has_in_slew ? pc.in_slew : 0;
          unclocked_[idx(v, m, e)] = 1;
        }
        continue;
      }
      const Clock& ck = sdc_.clocks[static_cast<size_t>(pc.in_clock)];
      double edge = pc.in_clock_fall ? ck.fall : ck.rise;
      for (int e = 0; e < 2; ++e) {
        arr_[idx(v, m, e)] = edge + pc.in_delay[m];
        slew_[idx(v, m, e)] = pc.has_in_slew ? pc.in_slew : 0;
      }
    }
  }
}

void Timer::propagate() {
  for (int u : topo_) {
    for (int eid : out_[static_cast<size_t>(u)]) {
      const EdgeT& e = edges_[static_cast<size_t>(eid)];
      if (clock_of_[static_cast<size_t>(e.to)] >= 0) continue;
      for (int m = 0; m < 2; ++m) {
        for (int ie = 0; ie < 2; ++ie) {
          double a = arr_[idx(u, m, ie)];
          if (std::isnan(a)) continue;
          int outs = e.arc ? out_edges(*e.arc, ie) : (1 << ie);
          for (int oe = 0; oe < 2; ++oe) {
            if (!(outs & (1 << oe))) continue;
            double d = 0, s = slew_[idx(u, m, ie)];
            if (e.arc && !arc_delay(*e.arc, u, e.to, m, ie, oe, d, s)) continue;
            if (!e.arc && ideal_[static_cast<size_t>(e.to)]) {
              s = 0;
            } else if (!e.arc && !wire_d_.empty()) {
              d = wire_d_[static_cast<size_t>(eid)];
              double w = wire_s_[static_cast<size_t>(eid)];
              s = std::sqrt(s * s + w * w);
            }
            size_t k = idx(e.to, m, oe);
            double na = a + d;
            bool from_unclocked = unclocked_[idx(u, m, ie)];
            bool better;
            if (std::isnan(arr_[k])) better = true;
            else if (from_unclocked != static_cast<bool>(unclocked_[k])) better = !from_unclocked;
            else better = m == kLate ? na > arr_[k] : na < arr_[k];
            if (better) {
              arr_[k] = na;
              pred_[k] = {eid, ie};
              unclocked_[k] = static_cast<char>(from_unclocked);
            }
            // worst slew is merged independently of the arrival (graph-based analysis)
            if (std::isnan(slew_[k]) || (m == kLate ? s > slew_[k] : s < slew_[k])) slew_[k] = s;
          }
        }
      }
    }
  }
}

// ------------------------------------------------------------------ checks

void Timer::checks() {
  ends_.clear();
  req_.assign(vtx_.size() * 4, kNaN);
  auto set_req = [&](int v, int m, int e, double r) {
    size_t k = idx(v, m, e);
    if (std::isnan(req_[k]) || (m == kLate ? r < req_[k] : r > req_[k])) req_[k] = r;
  };

  // Library checks. Several conditional (when) arcs can constrain the same
  // pin pair; the most pessimistic one is kept per data edge.
  std::unordered_map<long long, size_t> seen;
  for (size_t i = 0; i < nl_.insts.size(); ++i) {
    const LibCell& c = *nl_.insts[i].cell;
    for (const LibArc& a : c.arcs) {
      if (!is_check_arc(a.type)) continue;
      int dv = inst_base_[i] + a.to, cv = inst_base_[i] + a.from;
      int ck = clock_of_[static_cast<size_t>(cv)];
      if (ck < 0) continue;  // unclocked check
      const Clock& clk = sdc_.clocks[static_cast<size_t>(ck)];
      int clk_e = check_on_rising_clock(a.type) ? kRise : kFall;
      bool late = is_late_check(a.type);
      int m = late ? kLate : kEarly;
      CheckKind kind = (a.type == ArcType::SetupRising || a.type == ArcType::SetupFalling) ? CheckKind::Setup
                       : (a.type == ArcType::HoldRising || a.type == ArcType::HoldFalling) ? CheckKind::Hold
                       : late ? CheckKind::Recovery : CheckKind::Removal;
      for (int de = 0; de < 2; ++de) {
        const Table& t = de == kRise ? a.rise_con : a.fall_con;
        if (!t.valid()) continue;
        double da = arr_[idx(dv, m, de)];
        if (std::isnan(da) || unclocked_[idx(dv, m, de)]) continue;
        double clk_arr = arr_[idx(cv, m, clk_e)];
        double clk_slew = slew_[idx(cv, m, clk_e)];
        // The data pin has an early and a late slew; like PrimeTime, look the
        // check up at both and keep the larger (more pessimistic) margin.
        double margin = std::max(t.eval(slew_[idx(dv, kLate, de)], clk_slew), t.eval(slew_[idx(dv, kEarly, de)], clk_slew));
        double req = late ? clk_arr + clk.period - margin - clk.unc_setup : clk_arr + margin + clk.unc_hold;
        // merge with an existing endpoint of the same kind/edge (conditional arcs)
        long long key = (static_cast<long long>(dv) * 8 + static_cast<int>(kind)) * 2 + de;
        auto found = seen.find(key);
        if (found != seen.end()) {
          Endpoint& ex = ends_[found->second];
          if (late ? req < ex.required : req > ex.required) {
            ex.required = req;
            ex.margin = margin;
          }
        } else {
          seen[key] = ends_.size();
          ends_.push_back({dv, kind, de, da, req, 0, margin});
        }
      }
    }
  }

  // Output ports.
  size_t port_base = vtx_.size() - nl_.ports.size();
  for (size_t p = 0; p < nl_.ports.size(); ++p) {
    const PortConstraint& pc = sdc_.ports[p];
    if (pc.false_to || pc.out_clock < 0) continue;
    int v = static_cast<int>(port_base + p);
    const Clock& clk = sdc_.clocks[static_cast<size_t>(pc.out_clock)];
    for (int m = 0; m < 2; ++m) {
      if (!pc.has_out[m]) continue;
      for (int e = 0; e < 2; ++e) {
        double a = arr_[idx(v, m, e)];
        if (std::isnan(a) || unclocked_[idx(v, m, e)]) continue;
        double req = m == kLate ? clk.rise + clk.period - pc.out_delay[m] - clk.unc_setup
                                : clk.rise - pc.out_delay[m] + clk.unc_hold;
        ends_.push_back({v, m == kLate ? CheckKind::OutputSetup : CheckKind::OutputHold, e, a, req, 0, pc.out_delay[m]});
      }
    }
  }

  for (auto& ep : ends_) {
    ep.slack = is_late(ep.kind) ? ep.required - ep.arrival : ep.arrival - ep.required;
    set_req(ep.vertex, is_late(ep.kind) ? kLate : kEarly, ep.edge, ep.required);
  }
}

void Timer::backward() {
  for (auto it = topo_.rbegin(); it != topo_.rend(); ++it) {
    int u = *it;
    for (int eid : out_[static_cast<size_t>(u)]) {
      const EdgeT& e = edges_[static_cast<size_t>(eid)];
      if (clock_of_[static_cast<size_t>(e.to)] >= 0) continue;
      for (int m = 0; m < 2; ++m) {
        for (int ie = 0; ie < 2; ++ie) {
          if (std::isnan(arr_[idx(u, m, ie)])) continue;
          int outs = e.arc ? out_edges(*e.arc, ie) : (1 << ie);
          for (int oe = 0; oe < 2; ++oe) {
            if (!(outs & (1 << oe))) continue;
            double r = req_[idx(e.to, m, oe)];
            if (std::isnan(r)) continue;
            double d = 0, s = 0;
            if (e.arc && !arc_delay(*e.arc, u, e.to, m, ie, oe, d, s)) continue;
            if (!e.arc && !wire_d_.empty() && !ideal_[static_cast<size_t>(e.to)]) d = wire_d_[static_cast<size_t>(eid)];
            double cand = r - d;
            size_t k = idx(u, m, ie);
            if (std::isnan(req_[k]) || (m == kLate ? cand < req_[k] : cand > req_[k])) req_[k] = cand;
          }
        }
      }
    }
  }
}

void Timer::run() {
  mark_clocks();
  levelize();
  seed();
  propagate();
  checks();
  backward();
}

double Timer::slack(int v, Mode m) const {
  double best = kNaN;
  for (int e = 0; e < 2; ++e) {
    double a = arr_[idx(v, m, e)], r = req_[idx(v, m, e)];
    if (std::isnan(a) || std::isnan(r)) continue;
    double s = m == kLate ? r - a : a - r;
    if (std::isnan(best) || s < best) best = s;
  }
  return best;
}

std::vector<PathPoint> Timer::trace(const Endpoint& ep) const {
  std::vector<PathPoint> pts;
  int m = is_late(ep.kind) ? kLate : kEarly;
  int v = ep.vertex, e = ep.edge;
  for (size_t guard = 0; guard <= vtx_.size(); ++guard) {
    size_t k = idx(v, m, e);
    const Pred& p = pred_[k];
    PathPoint pt{v, e, arr_[k], slew_[k], 0, 0, nullptr};
    if (p.edge_id >= 0) {
      const EdgeT& ed = edges_[static_cast<size_t>(p.edge_id)];
      pt.delay = arr_[k] - arr_[idx(ed.from, m, p.from_edge)];
      pt.arc = ed.arc;
      if (ed.arc) pt.load = load(v, m, e);
      pts.push_back(pt);
      v = ed.from;
      e = p.from_edge;
    } else {
      pts.push_back(pt);
      break;
    }
  }
  std::reverse(pts.begin(), pts.end());
  return pts;
}

}  // namespace sta
