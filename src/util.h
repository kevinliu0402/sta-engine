// Small helpers shared by the readers.
#pragma once
#include <stdexcept>
#include <string>
#include <vector>

namespace sta {

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Whole file into memory; .gz files are decompressed (plain files pass through).
std::string read_file(const std::string& path);

// Numbers separated by commas and/or whitespace, e.g. Liberty "1, 2.5, 3".
std::vector<double> parse_number_list(const std::string& s);

double to_double(const std::string& s, const char* what);

// Tcl-style glob with * and ?.
bool glob_match(const char* pat, const char* str);

}  // namespace sta
