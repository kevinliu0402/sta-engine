#include "verilog.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#include "util.h"

namespace sta {

namespace {

// ---------------------------------------------------------------- lexer

enum class Tk : std::uint8_t { Id, Num, Punct, End };
struct Tok {
  Tk k = Tk::End;
  std::string s;
  int line = 0;
};

std::vector<Tok> lex(const std::string& src, const std::string& file) {
  std::vector<Tok> out;
  const char* p = src.data();
  const char* end = p + src.size();
  int line = 1;
  auto fail = [&](const std::string& m) { throw Error(file + ":" + std::to_string(line) + ": " + m); };
  while (p < end) {
    char c = *p;
    if (c == '\n') {
      ++line;
      ++p;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      ++p;
    } else if (c == '/' && p + 1 < end && p[1] == '/') {
      while (p < end && *p != '\n') ++p;
    } else if (c == '/' && p + 1 < end && p[1] == '*') {
      p += 2;
      while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) {
        if (*p == '\n') ++line;
        ++p;
      }
      p += 2;
    } else if (c == '(' && p + 1 < end && p[1] == '*') {  // (* attribute *)
      p += 2;
      while (p + 1 < end && !(p[0] == '*' && p[1] == ')')) ++p;
      p += 2;
    } else if (c == '\\') {  // escaped identifier: up to whitespace
      const char* s = ++p;
      while (p < end && !std::isspace(static_cast<unsigned char>(*p))) ++p;
      out.push_back({Tk::Id, std::string(s, p), line});
    } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      const char* s = p;
      while (p < end && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_' || *p == '$')) ++p;
      out.push_back({Tk::Id, std::string(s, p), line});
    } else if (std::isdigit(static_cast<unsigned char>(c)) || c == '\'') {
      const char* s = p;
      while (p < end && (std::isalnum(static_cast<unsigned char>(*p)) || *p == '\'' || *p == '_' || *p == '?'))
        ++p;
      out.push_back({Tk::Num, std::string(s, p), line});
    } else if (std::strchr("()[]{},;.:=#", c)) {
      out.push_back({Tk::Punct, std::string(1, c), line});
      ++p;
    } else {
      fail(std::string("unexpected character '") + c + "'");
    }
  }
  out.push_back({Tk::End, "", line});
  return out;
}

// ---------------------------------------------------------------- parse tree

struct Range {
  bool vec = false;
  int msb = 0, lsb = 0;
};

struct Decl {
  Range r;
  bool is_port = false;
  PinDir dir = PinDir::Input;
};

// One element of an expression: a net reference (optionally bit- or
// part-selected) or a constant. Expressions are lists of these, MSB first.
struct Item {
  bool is_const = false;
  std::string name;
  int sel = 0;  // 0 none, 1 bit, 2 part
  int msb = 0, lsb = 0;
  std::vector<int> bits;  // constant bits, MSB first (0/1; x/z -> 0)
};
using Expr = std::vector<Item>;

struct InstDef {
  std::string type, name;
  std::vector<std::pair<std::string, Expr>> named;
  std::vector<Expr> positional;
  int line = 0;
};

struct Module {
  std::string name;
  std::vector<std::string> port_order;
  std::unordered_map<std::string, Decl> decls;
  std::vector<std::pair<Expr, Expr>> assigns;
  std::vector<InstDef> insts;
};

std::vector<int> parse_const(const std::string& s, const std::string& where) {
  size_t q = s.find('\'');
  if (q == std::string::npos) {  // plain decimal
    long v = std::stol(s);
    std::vector<int> bits;
    for (int i = 31; i >= 0; --i) bits.push_back(static_cast<int>((v >> i) & 1));
    return bits;
  }
  int width = q ? std::stoi(s.substr(0, q)) : 32;
  size_t k = q + 1;
  if (k < s.size() && (s[k] == 's' || s[k] == 'S')) ++k;
  if (k >= s.size()) throw Error(where + ": bad constant " + s);
  char base = static_cast<char>(std::tolower(s[k++]));
  std::string digits;
  for (; k < s.size(); ++k)
    if (s[k] != '_') digits += static_cast<char>(std::tolower(s[k]));
  std::vector<int> lsb_first;
  auto push_bits = [&](unsigned v, int n) {
    for (int i = 0; i < n; ++i) lsb_first.push_back(static_cast<int>((v >> i) & 1));
  };
  if (base == 'b' || base == 'h' || base == 'o') {
    int per = base == 'b' ? 1 : base == 'h' ? 4 : 3;
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
      char d = *it;
      unsigned v = 0;
      if (d == 'x' || d == 'z' || d == '?') v = 0;
      else if (std::isdigit(static_cast<unsigned char>(d))) v = static_cast<unsigned>(d - '0');
      else if (d >= 'a' && d <= 'f') v = static_cast<unsigned>(d - 'a' + 10);
      else throw Error(where + ": bad constant " + s);
      push_bits(v, per);
    }
  } else if (base == 'd') {
    unsigned long long v = std::stoull(digits);
    for (int i = 0; i < 64; ++i) lsb_first.push_back(static_cast<int>((v >> i) & 1));
  } else {
    throw Error(where + ": bad constant " + s);
  }
  lsb_first.resize(static_cast<size_t>(width), 0);
  return std::vector<int>(lsb_first.rbegin(), lsb_first.rend());
}

class Parser {
 public:
  Parser(std::vector<Tok> toks, std::string file) : t_(std::move(toks)), file_(std::move(file)) {}

  std::vector<Module> parse() {
    std::vector<Module> mods;
    while (peek().k != Tk::End) {
      if (is("module") || is("macromodule")) {
        mods.push_back(parse_module());
      } else {
        fail("expected 'module'");
      }
    }
    return mods;
  }

 private:
  std::vector<Tok> t_;
  size_t i_ = 0;
  std::string file_;

  const Tok& peek(size_t k = 0) const { return t_[std::min(i_ + k, t_.size() - 1)]; }
  bool is(const char* s, size_t k = 0) const { return peek(k).s == s && peek(k).k != Tk::End; }
  Tok take() { return t_[std::min(i_++, t_.size() - 1)]; }
  std::string where() const { return file_ + ":" + std::to_string(peek().line); }
  [[noreturn]] void fail(const std::string& m) const { throw Error(where() + ": " + m); }
  void expect(const char* s) {
    if (!is(s)) fail(std::string("expected '") + s + "', got '" + peek().s + "'");
    ++i_;
  }
  std::string ident() {
    if (peek().k != Tk::Id) fail("expected identifier, got '" + peek().s + "'");
    return take().s;
  }
  int number() {
    if (peek().k != Tk::Num) fail("expected number, got '" + peek().s + "'");
    return std::stoi(take().s);
  }

  Range range() {
    Range r;
    if (!is("[")) return r;
    ++i_;
    r.vec = true;
    r.msb = number();
    expect(":");
    r.lsb = number();
    expect("]");
    return r;
  }

  void decl(Module& m, PinDir dir, bool is_port) {
    while (is("wire") || is("reg") || is("logic") || is("signed")) ++i_;
    Range r = range();
    for (;;) {
      std::string n = ident();
      Decl& d = m.decls[n];
      if (is_port) {
        d.is_port = true;
        d.dir = dir;
      }
      if (r.vec || !d.r.vec) d.r = r;
      if (is("=")) fail("net declaration assignments are not supported");
      if (is(",")) {
        ++i_;
        // ANSI headers: ", input x" ends this declaration
        if (is("input") || is("output") || is("inout")) return;
        continue;
      }
      return;
    }
  }

  Item primary() {
    Item it;
    if (peek().k == Tk::Num) {
      it.is_const = true;
      it.bits = parse_const(take().s, where());
      return it;
    }
    it.name = ident();
    if (is("[")) {
      ++i_;
      it.msb = number();
      it.sel = 1;
      if (is(":")) {
        ++i_;
        it.lsb = number();
        it.sel = 2;
      } else {
        it.lsb = it.msb;
      }
      expect("]");
    }
    return it;
  }

  Expr expr() {
    Expr e;
    if (is("{")) {
      ++i_;
      if (peek().k == Tk::Num && is("{", 1)) {  // replication {N{...}}
        int n = std::stoi(take().s);
        ++i_;
        Expr inner = expr_list_until("}");
        expect("}");
        for (int k = 0; k < n; ++k) e.insert(e.end(), inner.begin(), inner.end());
        return e;
      }
      e = expr_list_until("}");
      expect("}");
      return e;
    }
    e.push_back(primary());
    return e;
  }

  Expr expr_list_until(const char* close) {
    Expr e;
    while (!is(close)) {
      Expr x = expr();
      e.insert(e.end(), x.begin(), x.end());
      if (is(",")) ++i_;
      else break;
    }
    return e;
  }

  Module parse_module() {
    ++i_;  // module
    Module m;
    m.name = ident();
    if (is("#")) fail("module parameters are not supported");
    if (is("(")) {
      ++i_;
      while (!is(")")) {
        if (is("input") || is("output") || is("inout")) {  // ANSI style
          std::string d = take().s;
          PinDir dir = d == "input" ? PinDir::Input : d == "output" ? PinDir::Output : PinDir::Inout;
          size_t before = m.decls.size();
          (void)before;
          size_t first = i_;
          decl(m, dir, true);
          // record port order for names declared in this group
          for (size_t k = first; k < i_; ++k)
            if (t_[k].k == Tk::Id && m.decls.count(t_[k].s) && m.decls[t_[k].s].is_port &&
                std::find(m.port_order.begin(), m.port_order.end(), t_[k].s) == m.port_order.end())
              m.port_order.push_back(t_[k].s);
        } else {
          m.port_order.push_back(ident());
          if (is(",")) ++i_;
        }
      }
      expect(")");
    }
    expect(";");
    while (!is("endmodule")) {
      if (peek().k == Tk::End) fail("missing endmodule");
      const std::string& kw = peek().s;
      if (kw == "input" || kw == "output" || kw == "inout") {
        ++i_;
        PinDir dir = kw == "input" ? PinDir::Input : kw == "output" ? PinDir::Output : PinDir::Inout;
        decl(m, dir, true);
        expect(";");
      } else if (kw == "wire" || kw == "reg" || kw == "tri" || kw == "logic") {
        ++i_;
        decl(m, PinDir::Input, false);
        expect(";");
      } else if (kw == "supply0" || kw == "supply1") {
        bool one = kw == "supply1";
        ++i_;
        Range r = range();
        for (;;) {
          std::string n = ident();
          m.decls[n].r = r;
          Item lhs;
          lhs.name = n;
          Item rhs;
          rhs.is_const = true;
          rhs.bits.assign(static_cast<size_t>(r.vec ? std::abs(r.msb - r.lsb) + 1 : 1), one ? 1 : 0);
          m.assigns.push_back({{lhs}, {rhs}});
          if (is(",")) {
            ++i_;
            continue;
          }
          break;
        }
        expect(";");
      } else if (kw == "assign") {
        ++i_;
        for (;;) {
          Expr lhs = expr();
          expect("=");
          Expr rhs = expr();
          m.assigns.push_back({lhs, rhs});
          if (is(",")) {
            ++i_;
            continue;
          }
          break;
        }
        expect(";");
      } else if (peek().k == Tk::Id) {
        InstDef d;
        d.line = peek().line;
        d.type = ident();
        if (is("#")) fail("instance parameters are not supported (" + d.type + ")");
        for (;;) {
          InstDef inst = d;
          inst.name = ident();
          if (is("[")) fail("instance arrays are not supported");
          expect("(");
          if (is(".")) {
            while (is(".")) {
              ++i_;
              std::string pin = ident();
              expect("(");
              Expr e = is(")") ? Expr{} : expr();
              expect(")");
              inst.named.push_back({pin, e});
              if (is(",")) ++i_;
            }
          } else {
            while (!is(")")) {
              inst.positional.push_back(expr());
              if (is(",")) ++i_;
            }
          }
          expect(")");
          m.insts.push_back(std::move(inst));
          if (is(",")) {
            ++i_;
            continue;
          }
          break;
        }
        expect(";");
      } else {
        fail("unexpected '" + kw + "'");
      }
    }
    ++i_;  // endmodule
    return m;
  }
};

// ---------------------------------------------------------------- flattening

class Flattener {
 public:
  Flattener(const std::unordered_map<std::string, const Module*>& mods, const Library& lib, Netlist& out)
      : mods_(mods), lib_(lib), out_(out) {
    new_net("1'b0");
    new_net("1'b1");
  }

  void run(const Module& top) {
    Scope s;
    // top ports become the first named nets
    for (auto& pn : top.port_order) {
      auto it = top.decls.find(pn);
      if (it == top.decls.end() || !it->second.is_port) throw Error("port " + pn + " of " + top.name + " not declared");
      for (const auto& b : bits_of(pn, it->second.r)) {
        Port p;
        p.name = b;
        p.base = pn;
        p.dir = it->second.dir;
        p.net = net_of(s, "", b);
        out_.ports.push_back(p);
      }
    }
    elaborate(top, "", s, 0);
    finish();
  }

 private:
  using Scope = std::unordered_map<std::string, int>;  // local bit name -> net
  const std::unordered_map<std::string, const Module*>& mods_;
  const Library& lib_;
  Netlist& out_;
  std::vector<int> parent_;

  int new_net(const std::string& name) {
    out_.net_names.push_back(name);
    parent_.push_back(static_cast<int>(parent_.size()));
    return static_cast<int>(parent_.size()) - 1;
  }
  int find(int x) {
    while (parent_[static_cast<size_t>(x)] != x) {
      parent_[static_cast<size_t>(x)] = parent_[static_cast<size_t>(parent_[static_cast<size_t>(x)])];
      x = parent_[static_cast<size_t>(x)];
    }
    return x;
  }
  void unite(int a, int b) {
    a = find(a);
    b = find(b);
    if (a == b) return;
    if (a > b) std::swap(a, b);  // keep constants and earlier (outer) names as roots
    parent_[static_cast<size_t>(b)] = a;
  }

  static std::vector<std::string> bits_of(const std::string& n, const Range& r) {
    std::vector<std::string> b;
    if (!r.vec) {
      b.push_back(n);
      return b;
    }
    int step = r.msb >= r.lsb ? -1 : 1;
    for (int i = r.msb;; i += step) {
      b.push_back(n + "[" + std::to_string(i) + "]");
      if (i == r.lsb) break;
    }
    return b;
  }

  int net_of(Scope& s, const std::string& prefix, const std::string& bit) {
    auto it = s.find(bit);
    if (it != s.end()) return it->second;
    int n = new_net(prefix + bit);
    s[bit] = n;
    return n;
  }

  // Bits of an expression, MSB first: net ids (constants are nets 0/1), -1 for none.
  std::vector<int> expand(const Module& m, const Expr& e, const std::string& prefix, Scope& s) {
    std::vector<int> out;
    for (auto& it : e) {
      if (it.is_const) {
        for (int b : it.bits) out.push_back(b ? Netlist::kConst1 : Netlist::kConst0);
        continue;
      }
      auto d = m.decls.find(it.name);
      Range r = d == m.decls.end() ? Range{} : d->second.r;
      if (it.sel == 0) {
        for (const auto& b : bits_of(it.name, r)) out.push_back(net_of(s, prefix, b));
      } else {
        if (!r.vec) throw Error(m.name + ": bit select on scalar " + it.name);
        int step = it.msb >= it.lsb ? -1 : 1;
        for (int i = it.msb;; i += step) {
          out.push_back(net_of(s, prefix, it.name + "[" + std::to_string(i) + "]"));
          if (i == it.lsb) break;
        }
      }
    }
    return out;
  }

  // Connects b (source bits) into a (destination bits), right-aligned as in Verilog.
  static std::vector<std::pair<int, int>> align(const std::vector<int>& a, const std::vector<int>& b) {
    std::vector<std::pair<int, int>> pairs;
    pairs.reserve(a.size());
    size_t n = std::min(a.size(), b.size());
    for (size_t k = 0; k < n; ++k) pairs.push_back({a[a.size() - 1 - k], b[b.size() - 1 - k]});
    for (size_t k = n; k < a.size(); ++k) pairs.push_back({a[a.size() - 1 - k], Netlist::kConst0});
    return pairs;
  }

  void elaborate(const Module& m, const std::string& prefix, Scope& s, int depth) {
    if (depth > 64) throw Error("module hierarchy too deep (recursive instantiation?) at " + m.name);
    for (auto& [lhs, rhs] : m.assigns) {
      auto a = expand(m, lhs, prefix, s);
      auto b = expand(m, rhs, prefix, s);
      for (auto [x, y] : align(a, b)) unite(x, y);
    }
    for (auto& d : m.insts) {
      const std::string iname = prefix + d.name;
      const std::string ctx = m.name + " line " + std::to_string(d.line) + " (" + d.name + ")";
      if (const LibCell* cell = lib_.find(d.type)) {
        Instance inst;
        inst.name = iname;
        inst.cell = cell;
        inst.pin_net.assign(cell->pins.size(), -1);
        if (!d.positional.empty()) throw Error(ctx + ": positional connections to library cells are not supported");
        for (auto& [pin, e] : d.named) {
          int pi = cell->pin_index(pin);
          if (pi < 0) throw Error(ctx + ": cell " + d.type + " has no pin " + pin);
          auto bits = expand(m, e, prefix, s);
          if (bits.size() > 1) throw Error(ctx + ": pin " + pin + " connected to " + std::to_string(bits.size()) + " bits");
          if (!bits.empty()) inst.pin_net[static_cast<size_t>(pi)] = bits[0];
        }
        out_.insts.push_back(std::move(inst));
        continue;
      }
      auto mi = mods_.find(d.type);
      if (mi == mods_.end()) throw Error(ctx + ": " + d.type + " is neither a library cell nor a module");
      const Module& child = *mi->second;
      Scope cs;
      auto bind = [&](const std::string& port, const Expr& e) {
        auto pd = child.decls.find(port);
        if (pd == child.decls.end() || !pd->second.is_port)
          throw Error(ctx + ": module " + child.name + " has no port " + port);
        auto pbits = bits_of(port, pd->second.r);
        auto ebits = expand(m, e, prefix, s);
        // right-align; child port bits without a connection stay local
        size_t n = std::min(pbits.size(), ebits.size());
        for (size_t k = 0; k < n; ++k) {
          const std::string& pb = pbits[pbits.size() - 1 - k];
          int net = ebits[ebits.size() - 1 - k];
          auto ex = cs.find(pb);
          if (ex == cs.end()) cs[pb] = net;
          else unite(ex->second, net);
        }
      };
      if (!d.positional.empty()) {
        if (d.positional.size() > child.port_order.size()) throw Error(ctx + ": too many connections");
        for (size_t k = 0; k < d.positional.size(); ++k) bind(child.port_order[k], d.positional[k]);
      }
      for (auto& [port, e] : d.named) bind(port, e);
      elaborate(child, iname + "/", cs, depth + 1);
    }
  }

  void finish() {
    // renumber nets to their union-find roots, densely
    std::vector<int> id(parent_.size(), -1);
    std::vector<std::string> names;
    auto map = [&](int n) {
      if (n < 0) return n;
      int r = find(n);
      if (id[static_cast<size_t>(r)] < 0) {
        id[static_cast<size_t>(r)] = static_cast<int>(names.size());
        names.push_back(out_.net_names[static_cast<size_t>(r)]);
      }
      return id[static_cast<size_t>(r)];
    };
    map(Netlist::kConst0);
    map(Netlist::kConst1);
    for (auto& p : out_.ports) p.net = map(p.net);
    for (auto& inst : out_.insts)
      for (auto& n : inst.pin_net) n = map(n);
    out_.net_names = std::move(names);
  }
};

}  // namespace

std::vector<std::string> cell_types_in_verilog(const std::string& text) {
  // instance statements are "<type> <name> (" outside of declarations
  auto toks = lex(text, "<verilog>");
  std::unordered_set<std::string> seen;
  static const std::unordered_set<std::string> kw = {"module", "endmodule", "input", "output", "inout", "wire",
                                                     "reg", "assign", "supply0", "supply1", "tri", "logic"};
  for (size_t i = 0; i + 2 < toks.size(); ++i)
    if (toks[i].k == Tk::Id && toks[i + 1].k == Tk::Id && toks[i + 2].s == "(" && !kw.count(toks[i].s) &&
        (i == 0 || toks[i - 1].s == ";"))
      seen.insert(toks[i].s);
  return std::vector<std::string>(seen.begin(), seen.end());
}

Netlist read_verilog(const std::string& text, const std::string& top, const Library& lib, const std::string& file) {
  Parser p(lex(text, file), file);
  auto mods = p.parse();
  std::unordered_map<std::string, const Module*> by_name;
  for (auto& m : mods) by_name[m.name] = &m;
  auto it = by_name.find(top);
  if (it == by_name.end()) throw Error("top module " + top + " not found in " + file);
  Netlist out;
  Flattener f(by_name, lib, out);
  f.run(*it->second);
  return out;
}

}  // namespace sta
