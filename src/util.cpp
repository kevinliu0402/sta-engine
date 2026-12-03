#include "util.h"

#include <zlib.h>

#include <cerrno>
#include <cstdlib>

namespace sta {

std::string read_file(const std::string& path) {
  gzFile f = gzopen(path.c_str(), "rb");
  if (!f) throw Error("cannot open " + path);
  std::string out;
  char buf[1 << 16];
  int n;
  while ((n = gzread(f, buf, sizeof buf)) > 0) out.append(buf, static_cast<size_t>(n));
  int err = 0;
  gzerror(f, &err);
  gzclose(f);
  if (n < 0 || (err != Z_OK && err != Z_STREAM_END)) throw Error("read error in " + path);
  return out;
}

std::vector<double> parse_number_list(const std::string& s) {
  std::vector<double> v;
  const char* p = s.c_str();
  while (*p) {
    while (*p == ',' || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (!*p) break;
    char* end = nullptr;
    double x = std::strtod(p, &end);
    if (end == p) throw Error("bad number list: \"" + s + "\"");
    v.push_back(x);
    p = end;
  }
  return v;
}

double to_double(const std::string& s, const char* what) {
  char* end = nullptr;
  errno = 0;
  double x = std::strtod(s.c_str(), &end);
  if (s.empty() || *end != '\0' || errno) throw Error(std::string("expected a number for ") + what + ", got \"" + s + "\"");
  return x;
}

bool glob_match(const char* pat, const char* str) {
  const char* star = nullptr;
  const char* resume = nullptr;
  while (*str) {
    if (*pat == '?' || *pat == *str) {
      ++pat;
      ++str;
    } else if (*pat == '*') {
      star = pat++;
      resume = str;
    } else if (star) {
      pat = star + 1;
      str = ++resume;
    } else {
      return false;
    }
  }
  while (*pat == '*') ++pat;
  return *pat == '\0';
}

}  // namespace sta
