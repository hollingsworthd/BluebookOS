#include "util/path.hpp"

#include <algorithm>

std::vector<std::string> split_path(const std::string& path) {
  std::vector<std::string> segs;
  std::string cur;
  for (char c : path) {
    if (c == '/') {
      if (!cur.empty()) { segs.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) segs.push_back(cur);
  return segs;
}

std::string join_path(const std::vector<std::string>& segs, bool absolute) {
  std::string out;
  if (absolute) out.push_back('/');
  for (size_t i = 0; i < segs.size(); ++i) {
    if (i) out.push_back('/');
    out += segs[i];
  }
  if (out.empty()) out = "/";
  return out;
}

std::string normalize_path(const std::string& path) {
  if (path.empty()) return "/";
  if (path.find('\0') != std::string::npos) return "";  // InvalidPath signal
  std::vector<std::string> segs = split_path(path);
  std::vector<std::string> out;
  for (const auto& s : segs) {
    if (s == ".") continue;
    if (s == "..") {
      if (!out.empty()) out.pop_back();
      continue;
    }
    out.push_back(s);
  }
  return join_path(out);
}

std::string parent_path(const std::string& path) {
  std::string n = normalize_path(path);
  if (n == "/") return "/";
  size_t pos = n.find_last_of('/');
  if (pos == 0) return "/";
  return n.substr(0, pos);
}

std::string last_segment(const std::string& path) {
  std::string n = normalize_path(path);
  if (n == "/") return "";
  size_t pos = n.find_last_of('/');
  return n.substr(pos + 1);
}

bool is_absolute(const std::string& path) {
  return !path.empty() && path[0] == '/';
}
