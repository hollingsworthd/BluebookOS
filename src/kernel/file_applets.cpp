#include "kernel/applets.hpp"
#include "core/time.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <fnmatch.h>
#include <functional>
#include <iomanip>
#include <map>
#include <random>
#include <sstream>
#include <string_view>

namespace {
using std::string;
using std::string_view;
using std::to_string;
using Args = std::vector<string>;

// dd and truncate can allocate many zero bytes from a few characters of input.
// A VFS file and the temporary copies needed to write it must fit in WASM memory.
constexpr uint64_t max_expanded = 64ULL * 1024 * 1024;

bool number(string_view text, uint64_t& value, int base = 10) {
  if (text.empty()) return false;
  auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), value, base);
  return err == std::errc{} && end == text.data() + text.size();
}

bool size_value(string_view text, uint64_t& n) {
  auto pos = text.find_first_not_of("0123456789");
  if (!number(text.substr(0, pos), n)) return false;
  if (pos == text.npos) return true;
  auto suffix = text.substr(pos);
  uint64_t factor = 1;
  if (suffix == "b") factor = 512;
  else if (suffix == "w") factor = 2;
  else if (suffix != "c" && suffix != "B") {
    auto unit = string_view("KMGT").find(std::toupper((unsigned char)suffix[0]));
    if (unit == string_view::npos) return false;
    suffix.remove_prefix(1);
    if (!suffix.empty() && suffix != "B" && suffix != "iB") return false;
    for (size_t i = 0; i <= unit; ++i) factor *= suffix == "B" ? 1000 : 1024;
  }
  if (n > UINT64_MAX / factor) return false;
  n *= factor;
  return true;
}

uint64_t blocks(uint64_t n, uint64_t unit) {
  return n / unit + (n % unit != 0);
}

string human_size(uint64_t n) {
  if (n < 1024) return to_string(n);
  double size = n;
  size_t i = 0;
  while (size >= 1024) { size /= 1024; ++i; }
  std::ostringstream out;
  out << std::fixed << std::setprecision(size < 10 ? 1 : 0) << size << " KMGTPE"[i];
  return out.str();
}

string permissions(uint32_t mode, bool directory) {
  string text = directory ? "d" : "-";
  for (int i = 8; i >= 0; --i)
    text += (mode & (1u << i)) ? "xwr"[i % 3] : '-';
  for (int i = 0; i < 3; ++i) {
    if (mode & (01000u << i)) {
      char& bit = text[9 - 3 * i];
      bit = i == 0 ? (bit == 'x' ? 't' : 'T') : (bit == 'x' ? 's' : 'S');
    }
  }
  return text;
}

// Octal or a comma-separated sequence such as u+rw,go=u,a-X.
bool parse_mode(string_view text, uint32_t& mode, bool directory) {
  uint64_t octal;
  if (number(text, octal, 8)) {
    if (octal > 07777) return false;
    mode = uint32_t(octal);
    return true;
  }
  while (!text.empty()) {
    uint32_t who = 0;
    while (!text.empty() && string_view("ugoa").find(text[0]) != text.npos) {
      who |= text[0] == 'u' ? 04700 : text[0] == 'g' ? 02070 : text[0] == 'o' ? 01007 : 07777;
      text.remove_prefix(1);
    }
    if (!who) who = 07777;
    do {
      if (text.empty() || string_view("=+-").find(text[0]) == text.npos) return false;
      const char op = text[0];
      text.remove_prefix(1);
      uint32_t bits = 0;
      while (!text.empty() && string_view(",=+-").find(text[0]) == text.npos) {
        switch (text[0]) {
          case 'r': bits |= 0444; break;
          case 'w': bits |= 0222; break;
          case 'x': bits |= 0111; break;
          case 'X': if (directory || (mode & 0111)) bits |= 0111; break;
          case 't': bits |= 01000; break;
          case 's': bits |= 06000; break;
          case 'u': bits |= ((mode >> 6) & 7) * 0111; break;
          case 'g': bits |= ((mode >> 3) & 7) * 0111; break;
          case 'o': bits |= (mode & 7) * 0111; break;
          default: return false;
        }
        text.remove_prefix(1);
      }
      if (op == '=') mode &= ~who;
      if (op == '-') mode &= ~(bits & who);
      else mode |= bits & who;
    } while (!text.empty() && text[0] != ',');
    if (text.empty()) return true;
    text.remove_prefix(1);
  }
  return false;
}

string child(const string& dir, const string& name) {
  return dir + (dir.ends_with('/') ? "" : "/") + name;
}

bool under(const string& path, const string& root) {
  return path == root || root == "/" || path.starts_with(root + "/");
}

string trim_slashes(string s) {
  while (s.size() > 1 && s.back() == '/') s.pop_back();
  return s;
}

string base_name(const string& path) {
  auto name = trim_slashes(path);
  return name == "/" ? name : name.substr(name.find_last_of('/') + 1);
}

struct FileCommand {
  VFS& fs;
  const string& cwd;
  const string& cmd;
  const string& input;
  Args operands;
  std::map<char, string> flags;
  string out;
  bool failed = false;

  bool has(char c) const { return flags.contains(c); }
  string path(const string& name) const {
    return normalize_path(is_absolute(name) ? name : child(cwd, name));
  }
  bool error(const string& msg) {
    failed = true;
    out += cmd + ": " + msg + "\n";
    return false;
  }
  template<class T> bool check(const Result<T>& r, const string& name) {
    return is_ok(r.err) || error(name + ": " + r.msg);
  }

  bool parse(const Args& args, string_view options) {
    bool options_done = cmd == "dd" || cmd == "find";
    for (auto& arg : args) {
      if (arg.find('\0') != string::npos || !is_valid_utf8(arg)) return error("invalid argument");
    }
    for (size_t i = 1; i < args.size(); ++i) {
      const auto& arg = args[i];
      if (!options_done && arg == "--") { options_done = true; continue; }
      if (!options_done && cmd == "patch" && arg == "--dry-run") { flags['C'] = ""; continue; }
      if (cmd == "chmod" && arg.size() > 1 && arg[0] == '-' &&
          string_view("rwxXstugo").find(arg[1]) != string_view::npos) options_done = true;
      if (options_done || arg.size() < 2 || arg[0] != '-') {
        if (cmd == "getopt") options_done = true;
        operands.push_back(arg);
        continue;
      }
      for (size_t j = 1; j < arg.size(); ++j) {
        char c = arg[j];
        auto pos = options.find(c);
        if (pos == options.npos || c == ':') return error("invalid option " + arg);
        if (pos + 1 < options.size() && options[pos + 1] == ':') {
          if (j + 1 < arg.size()) flags[c] = arg.substr(j + 1);
          else if (++i < args.size()) flags[c] = args[i];
          else return error(string("missing argument for -") + c);
          break;
        }
        flags[c] = "";
      }
    }
    if (cmd != "basename" && cmd != "dirname" && cmd != "getopt" &&
        std::find(operands.begin(), operands.end(), "") != operands.end())
      return error("empty path");
    // Recursive parent creation in VFS::mkdir consumes one stack frame
    // per missing directory. Keep it within the WebAssembly stack budget.
    if ((cmd == "mkdir" && has('p')) || (cmd == "install" && (has('d') || has('D')))) {
      for (const auto& name : operands)
        if (split_path(path(name)).size() > 256) return error("too many directory levels");
    }
    return true;
  }

  // Snapshot names before calling mutating visitors. Skip a subtree when
  // visit returns false without setting failed (find -prune, cp -n).
  template<class Visitor>
  bool walk(const string& root, Visitor visit, bool postorder = false, uint64_t limit = UINT64_MAX) {
    struct Step { string name; size_t depth; bool leaving; };
    std::vector<Step> stack{{root, 0, false}};
    while (!stack.empty()) {
      auto [name, depth, leaving] = std::move(stack.back());
      stack.pop_back();
      auto p = path(name);
      auto id = fs.resolve(p);
      Node synthetic;
      if (fs.is_synthetic(p)) synthetic = fs.stat(p).value;
      else if (!check(id, name)) return false;
      const Node& node = fs.is_synthetic(p) ? synthetic : fs.get_node(id.value);
      if (node.kind == NodeKind::File || leaving || depth == limit) {
        visit(name, node, depth);
      } else {
        if (postorder) stack.push_back({name, depth, true});
        else if (!visit(name, node, depth)) {
          if (failed) return false;
          continue;
        }
        auto list = fs.list(p);
        if (!check(list, name)) return false;
        for (auto it = list.value.rbegin(); it != list.value.rend(); ++it)
          stack.push_back({child(name, it->name), depth + 1, false});
      }
      if (failed) return false;
    }
    return true;
  }

  void paths();
  void list();
  void stat();
  void usage();
  void modify();
  void copy();
  void temp();
  void dd();
  void find();
  void patch();
  void ed();
  void getopt();
  void fsync();
};

void FileCommand::paths() {
  if (cmd == "pwd") {
    if (!operands.empty()) { error("unexpected operand"); return; }
    out = cwd + "\n";
    return;
  }
  if (operands.empty()) { error("missing operand"); return; }
  string suffix;
  if (has('s')) suffix = flags['s'];
  else if (cmd == "basename" && !has('a') && operands.size() > 1) {
    if (operands.size() > 2) { error("too many arguments"); return; }
    suffix = operands.back();
    operands.pop_back();
  }
  for (auto& name : operands) {
    if (cmd == "basename") {
      auto base = base_name(name);
      if (base.size() > suffix.size() && base.ends_with(suffix)) base.resize(base.size() - suffix.size());
      out += base;
    } else if (cmd == "dirname") {
      auto s = trim_slashes(name);
      auto pos = s.find_last_of('/');
      out += pos == s.npos ? "." : pos == 0 ? "/" : trim_slashes(s.substr(0, pos));
    } else {
      auto p = path(name);
      bool exists = fs.exists(p) || fs.is_synthetic(p);
      if (cmd == "readlink" && !(has('f') || has('e') || has('m'))) {
        failed = true;  // No symlinks in this VFS.
        if (has('v')) error(name + ": not a symbolic link");
        return;
      }
      if (!has('m') && !exists && (has('e') || !is_ok(fs.resolve_dir(parent_path(p)).err))) {
        error(name + ": path not found");
        return;
      }
      out += p;
    }
    if (!has('n')) out += has('z') ? '\0' : '\n';
  }
}

void FileCommand::list() {
  if (operands.empty()) operands.push_back(".");
  auto print = [&](const string& name, const DirEnt& entry, NodeId id) {
    const bool dir = entry.kind == NodeKind::Dir;
    if (has('i')) out += to_string(id) + " ";
    if (has('s')) out += to_string(blocks(entry.size, 1024)) + " ";
    if (has('l') || has('n')) {
      out += permissions(entry.mode, dir);
      out += has('n') ? " 1 1000 1000 " : " 1 user user ";
      out += has('h') ? human_size(entry.size) : to_string(entry.size);
      out += " " + iso8601_from_unix(entry.mtime) + " ";
    }
    out += name;
    if (dir && (has('F') || has('p')) && !name.ends_with('/')) out += '/';
    else if (!dir && has('F') && (entry.mode & 0111)) out += '*';
    out += '\n';
  };
  Args pending(operands.rbegin(), operands.rend());
  while (!pending.empty()) {
    auto name = std::move(pending.back());
    pending.pop_back();
    auto p = path(name);
    auto root = fs.stat(p);
    if (!check(root, name)) return;
    auto& n = root.value;
    if (n.kind != NodeKind::Dir || has('d')) {
      print(name, {name, n.kind, n.size, n.mtime, n.mode}, n.id);
      continue;
    }
    if (operands.size() > 1 || has('R')) {
      if (!out.empty()) out += '\n';
      out += name + ":\n";
    }
    auto dirs = fs.list(p);
    if (!check(dirs, name)) return;
    auto& entries = dirs.value;
    if (has('a')) {
      for (string dot : {".", ".."}) {
        const auto& d = fs.get_node(dot == "." ? n.id : (n.parent ? n.parent : n.id));
        entries.push_back({dot, d.kind, d.size, d.mtime, d.mode});
      }
    } else if (!has('A')) {
      std::erase_if(entries, [](const DirEnt& d) { return d.name.starts_with('.'); });
    }
    std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
      if (has('S') && a.size != b.size) return a.size > b.size;
      if (has('t') && a.mtime != b.mtime) return a.mtime > b.mtime;
      return a.name < b.name;
    });
    if (has('r')) std::reverse(entries.begin(), entries.end());
    for (auto& e : entries)
      print(e.name, e, has('i') ? fs.resolve(child(p, e.name)).value : 0);
    if (has('R')) for (auto i = entries.rbegin(); i != entries.rend(); ++i)
      if (i->kind == NodeKind::Dir && i->name != "." && i->name != "..")
        pending.push_back(child(name, i->name));
  }
}

void FileCommand::stat() {
  if (operands.empty()) { error("missing path"); return; }
  string fmt = has('c') ? flags['c'] : has('t') ? "%n %s %b %f %i %Y" :
      "  File: %n\n  Size: %s\tBlocks: %b\t%F\n Inode: %i\nAccess: (%a/%A)\nModify: %y";
  for (auto& name : operands) {
    auto result = fs.stat(path(name));
    if (!check(result, name)) return;
    auto& n = result.value;
    const bool dir = n.kind == NodeKind::Dir;
    std::ostringstream line;
    for (size_t i = 0; i < fmt.size(); ++i) {
      if (fmt[i] != '%' || i + 1 == fmt.size()) { line << fmt[i]; continue; }
      switch (fmt[++i]) {
        case '%': line << '%'; break;
        case 'n': line << name; break;
        case 'N': line << "'" << name << "'"; break;
        case 'a': line << std::oct << n.mode << std::dec; break;
        case 'A': line << permissions(n.mode, dir); break;
        case 'b': line << blocks(n.size, 512); break;
        case 'B': line << "512"; break;
        case 'f': line << std::hex << (n.mode | (dir ? 0040000 : 0100000)) << std::dec; break;
        case 'F': line << (dir ? "directory" : "regular file"); break;
        case 'u': case 'g': line << "1000"; break;
        case 'U': case 'G': line << "user"; break;
        case 'i': line << n.id; break;
        case 's': line << n.size; break;
        case 'y': line << iso8601_from_unix(n.mtime); break;
        case 'Y': line << n.mtime; break;
        default: error(string("unsupported format %") + fmt[i]); return;
      }
    }
    out += line.str() + "\n";
  }
}

void FileCommand::usage() {
  const uint64_t unit = has('b') ? 1 : has('m') ? 1024 * 1024 : 1024;
  auto format = [&](uint64_t n) { return has('h') ? human_size(n) : to_string(blocks(n, unit)); };
  uint64_t total = 0;
  if (cmd == "df") {
    for (auto& name : operands) if (!check(fs.stat(path(name)), name)) return;
    for (auto& [id, node] : fs.nodes()) total += node.size;
    // The backing store has no fixed capacity or inode allocation.
    out = string("Filesystem\t") + (has('h') ? "Size" : has('m') ? "1M-blocks" : "1K-blocks") +
          "\tUsed\tAvailable\tUse%\tMounted on\nvfs\t-\t" + format(total) + "\t-\t-\t/\n";
    return;
  }
  uint64_t limit = has('s') ? 0 : UINT64_MAX;
  if (has('d') && !number(flags['d'], limit)) { error("invalid depth"); return; }
  if (operands.empty()) operands.push_back(".");
  for (auto& root : operands) {
    std::vector<uint64_t> sums;
    if (!walk(root, [&](const string& name, const Node& node, size_t depth) {
      sums.resize(depth + 1);
      auto size = sums[depth] + node.size;
      sums[depth] = 0;
      if (depth) sums[depth - 1] += size;
      else total += size;
      if (depth <= limit && (!depth || node.kind == NodeKind::Dir || has('a')))
        out += format(size) + "\t" + name + "\n";
      return true;
    }, true)) return;
  }
  if (has('c')) out += format(total) + "\ttotal\n";
}

bool parse_time(string text, bool compact, int64_t& timestamp) {
  uint64_t n;
  if (!compact && text.starts_with('@')) {
    if (!number(string_view(text).substr(1), n) || n > 253402300799ULL) return false;
    timestamp = int64_t(n);
    return true;
  }
  if (compact) {
    auto dot = text.find('.');
    if (dot == text.npos) text += "00";
    else if (dot + 3 == text.size()) text.erase(dot, 1);
    else return false;
    if (text.size() == 10) text = now_iso8601().substr(0, 4) + text;
    if (text.size() == 12) text = (text.substr(0, 2) < "69" ? "20" : "19") + text;
  } else {
    if (text.ends_with('Z')) text.pop_back();
    if (text.size() == 10) text += "T00:00:00";
    if (text.size() == 16) text += ":00";
    if (text.size() != 19 || text[4] != '-' || text[7] != '-' ||
        (text[10] != 'T' && text[10] != ' ') || text[13] != ':' || text[16] != ':') return false;
    std::erase_if(text, [](char c) { return c == '-' || c == ':' || c == 'T' || c == ' '; });
  }
  if (text.size() != 14 || !number(text, n)) return false;
  using namespace std::chrono;
  year_month_day date{year(int(n / 10000000000)), month(unsigned(n / 100000000 % 100)),
                      day(unsigned(n / 1000000 % 100))};
  auto h = n / 10000 % 100, m = n / 100 % 100, s = n % 100;
  if (!date.ok() || h > 23 || m > 59 || s > 59) return false;
  timestamp = duration_cast<seconds>(sys_days(date).time_since_epoch()).count() +
              int64_t(h * 3600 + m * 60 + s);
  return true;
}

void FileCommand::modify() {
  string mode;
  uint32_t dir_mode = 0755;
  uint64_t bytes = 0;
  char adjust = '=';
  int64_t timestamp = now_unix_seconds();
  if (cmd == "chmod") {
    if (operands.size() < 2) { error("expected MODE FILE..."); return; }
    mode = operands.front();
    operands.erase(operands.begin());
    if (!parse_mode(mode, dir_mode, true)) { error("invalid mode"); return; }
  } else if (cmd == "mkdir" && has('m') && !parse_mode(flags['m'], dir_mode, true)) {
    error("invalid mode"); return;
  } else if (cmd == "truncate") {
    string_view size = flags['s'];
    if (size.starts_with('+') || size.starts_with('-')) {
      adjust = size[0];
      size.remove_prefix(1);
    }
    if (!size_value(size, bytes)) { error("expected -s SIZE"); return; }
  } else if (cmd == "touch") {
    if (has('r')) {
      if (flags['r'].empty()) { error("empty reference path"); return; }
      auto ref = fs.stat(path(flags['r']));
      if (!check(ref, flags['r'])) return;
      timestamp = ref.value.mtime;
    }
    if ((has('t') && !parse_time(flags['t'], true, timestamp)) ||
        (has('d') && !parse_time(flags['d'], false, timestamp))) {
      error("invalid timestamp"); return;
    }
  }
  if (operands.empty() && !(cmd == "rm" && has('f'))) { error("missing path"); return; }
  if (cmd == "unlink" && operands.size() != 1) { error("expected one file"); return; }
  for (auto name : operands) {
    auto p = path(name);
    if (fs.is_synthetic(p)) { error(name + ": read-only"); return; }
    if (cmd == "chmod") {
      if (!walk(name, [&](const string& file, const Node& n, size_t) {
        auto bits = n.mode;
        parse_mode(mode, bits, n.kind == NodeKind::Dir);
        if (!check(fs.chmod(path(file), bits), file)) return false;
        if (has('v')) out += file + " " + permissions(bits, n.kind == NodeKind::Dir) + "\n";
        return true;
      }, false, has('R') ? UINT64_MAX : 0)) return;
    } else if (cmd == "mkdir") {
      if (has('p') && is_ok(fs.resolve_dir(p).err)) continue;
      if (!check(fs.mkdir(p, has('p')), name)) return;
      if (has('m') && !check(fs.chmod(p, dir_mode), name)) return;
      if (has('v')) out += "created directory " + name + "\n";
    } else if (cmd == "touch" || cmd == "truncate") {
      const bool exists = fs.exists(p);
      if (!exists && has('c')) continue;
      if (cmd == "touch") {
        if (!exists && !check(fs.write(p, {}, Create::Never, false), name)) return;
        if (!check(fs.touch(p, timestamp), name)) return;
      } else {
        auto data = exists ? fs.read(p) : Result<ByteVec>{};
        if (!check(data, name)) return;
        uint64_t old = data.value.size();
        if (adjust != '-' && bytes > max_expanded) { error("size exceeds 64 MiB"); return; }
        auto size = adjust == '+' ? old + bytes : adjust == '-' ? old - std::min(old, bytes) : bytes;
        if (size > max_expanded) { error("size exceeds 64 MiB"); return; }
        data.value.resize(size);
        if (!check(fs.write(p, data.value, Create::May, false), name)) return;
      }
    } else {
      const bool recursive = cmd == "rm" && (has('r') || has('R'));
      if (cmd == "rm" && has('f') && !fs.exists(p)) continue;
      do {
        auto id = fs.resolve(p);
        if (!check(id, name)) return;
        const bool dir = fs.get_node(id.value).kind == NodeKind::Dir;
        if (dir && (under(cwd, p) || base_name(name) == "." || base_name(name) == "..")) {
          error(name + ": refusing to remove the root, current directory or a parent"); return;
        }
        if (dir && !recursive && cmd != "rmdir" && !has('d')) { error(name + ": is a directory"); return; }
        if (!dir && cmd == "rmdir") { error(name + ": not a directory"); return; }
        if (!check(fs.remove(p, recursive), name)) return;
        if (has('v')) out += "removed " + name + "\n";
        auto raw = trim_slashes(name);
        auto slash = raw.find_last_of('/');
        if (!has('p') || slash == raw.npos || slash == 0) break;
        name = trim_slashes(raw.substr(0, slash));
        p = path(name);
      } while (p != "/" && name != ".");
    }
  }
}

void FileCommand::copy() {
  const bool install = cmd == "install";
  const bool preserve = has('a') || has('p');
  uint32_t mode = 0755;
  if (has('m') && !parse_mode(flags['m'], mode, has('d'))) { error("invalid mode"); return; }
  if (install && has('d')) {
    if (operands.empty()) { error("missing directory"); return; }
    for (auto& name : operands) {
      auto p = path(name);
      if (!is_ok(fs.resolve_dir(p).err) && !check(fs.mkdir(p, true), name)) return;
      if (!check(fs.chmod(p, mode), name)) return;
      if (has('v')) out += name + "\n";
    }
    return;
  }
  if (has('t')) operands.push_back(flags['t']);
  if (operands.size() < 2 || operands.back().empty()) { error("expected SOURCE... DEST"); return; }
  auto target = path(operands.back());
  const bool into = !has('T') && is_ok(fs.resolve_dir(target).err);
  if (!into && (has('t') || operands.size() > 2 || operands.back().ends_with('/'))) {
    error(operands.back() + ": expected a directory"); return;
  }
  operands.pop_back();
  for (auto& name : operands) {
    auto src = path(name);
    auto dest = into ? child(target, last_segment(src)) : target;
    if (under(dest, src)) { error(name + ": cannot copy or move into itself"); return; }
    if (cmd == "mv" && under(cwd, src)) { error(name + ": directory in use"); return; }
    auto transfer = [&](const string& file, const Node& node, size_t depth) {
      const bool dir = node.kind == NodeKind::Dir;
      auto source = path(file);
      auto dst = depth ? dest + source.substr(src.size()) : dest;
      auto id = fs.resolve(dst);
      const bool exists = is_ok(id.err);
      if (fs.is_synthetic(dst)) return error(dst + ": read-only");
      if (exists && fs.get_node(id.value).kind != node.kind)
        return error(dst + ": file and directory types differ");
      if (exists && (!dir || cmd == "mv") &&
          (has('n') || (has('u') && fs.get_node(id.value).mtime >= node.mtime))) return false;
      if (cmd == "mv") {
        if (!check(fs.rename(source, dst), file)) return false;
      } else {
        if (dir) {
          if (!(has('r') || has('R') || has('a'))) return error(file + ": is a directory");
          if (!exists && !check(fs.mkdir(dst, false), dst)) return false;
        } else {
          if (!node.id) {
            auto bytes = fs.read(source);
            if (!check(bytes, file) || !check(fs.write(dst, bytes.value, Create::May, has('D')), dst))
              return false;
          } else if (!check(fs.write(dst, node.content, Create::May, has('D')), dst)) return false;
        }
        if ((install || preserve || !exists) && !check(fs.chmod(dst, install ? mode : node.mode), dst))
          return false;
        if (preserve && !check(fs.touch(dst, node.mtime), dst)) return false;
      }
      if (has('v')) out += file + " -> " + dst + "\n";
      return true;
    };
    if (!walk(name, transfer, false, cmd == "mv" ? 0 : UINT64_MAX)) return;
  }
}

void FileCommand::temp() {
  if (operands.size() > 1) { error("expected one template"); return; }
  string pattern = operands.empty() ? "tmp.XXXXXX" : operands.front();
  if (!pattern.ends_with("XXXXXX")) { error("template must end in XXXXXX"); return; }
  if (has('p') || has('t') || operands.empty()) {
    string dir = has('p') ? flags['p'] : "/tmp";
    if (dir.empty() || is_absolute(pattern)) { error("invalid template"); return; }
    if (dir == "/tmp" && !fs.exists(dir) && !has('u') && !check(fs.mkdir(dir, false), dir)) return;
    pattern = child(dir, pattern);
  }
  static thread_local std::minstd_rand random(static_cast<unsigned>(fs.epoch() + now_unix_seconds()));
  for (int attempt = 0; attempt < 100; ++attempt) {
    string name = pattern;
    for (size_t i = name.size() - 6; i < name.size(); ++i)
      name[i] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"[random() % 62];
    auto p = path(name);
    if (fs.exists(p)) continue;
    if (!has('u')) {
      auto result = has('d') ? fs.mkdir(p, false) : fs.write(p, {}, Create::Never, false);
      if (!check(result, name) || !check(fs.chmod(p, has('d') ? 0700 : 0600), name)) return;
    }
    out = name + "\n";
    return;
  }
  error("no unused name available");
}

void FileCommand::dd() {
  string from, to;
  uint64_t ibs = 512, obs = 512, skip = 0, seek = 0, count = UINT64_MAX;
  bool preserve = false, pad = false, exclusive = false, nocreate = false, append = false;
  bool byte_skip = false, byte_count = false, byte_seek = false;
  for (auto& arg : operands) {
    auto eq = arg.find('=');
    if (eq == arg.npos || eq + 1 == arg.size()) { error("invalid operand " + arg); return; }
    auto key = arg.substr(0, eq), value = arg.substr(eq + 1);
    if (key == "if") from = value;
    else if (key == "of") to = value;
    else if (key == "status" && (value == "none" || value == "noxfer")) continue;
    else if (key == "conv" || key == "iflag" || key == "oflag") {
      std::istringstream words(value);
      for (string item; std::getline(words, item, ','); ) {
        if (key == "conv" && item == "notrunc") preserve = true;
        else if (key == "conv" && item == "sync") pad = true;
        else if (key == "conv" && item == "excl") exclusive = true;
        else if (key == "conv" && item == "nocreat") nocreate = true;
        else if (key == "iflag" && item == "skip_bytes") byte_skip = true;
        else if (key == "iflag" && item == "count_bytes") byte_count = true;
        else if (key == "oflag" && item == "seek_bytes") byte_seek = true;
        else if (key == "oflag" && item == "append") append = true;
        else { error("unsupported " + key + "=" + item); return; }
      }
    } else {
      uint64_t n;
      if (!size_value(value, n)) { error("invalid operand " + arg); return; }
      if (key == "bs" && n) ibs = obs = n;
      else if (key == "ibs" && n) ibs = n;
      else if (key == "obs" && n) obs = n;
      else if (key == "skip") skip = n;
      else if (key == "seek") seek = n;
      else if (key == "count") count = n;
      else { error("invalid operand " + arg); return; }
    }
  }
  if (exclusive && nocreate) { error("conflicting creation flags"); return; }
  ByteVec source;
  if (from.empty()) source.assign(input.begin(), input.end());
  else {
    auto result = fs.read(path(from));
    if (!check(result, from)) return;
    source = std::move(result.value);
  }
  auto clipped = [](uint64_t n, uint64_t unit, uint64_t max) {
    return n > max / unit ? max : n * unit;
  };
  uint64_t begin = clipped(skip, byte_skip ? 1 : ibs, source.size());
  uint64_t length = clipped(count, byte_count ? 1 : ibs, source.size() - begin);
  uint64_t padding = pad && length % ibs ? ibs - length % ibs : 0;
  auto dst = path(to);
  if (!to.empty() && fs.is_synthetic(dst)) { error(to + ": read-only"); return; }
  ByteVec bytes;
  if ((preserve || seek || append) && !to.empty() && fs.exists(dst)) {
    auto old = fs.read(dst);
    if (!check(old, to)) return;
    bytes = std::move(old.value);
  }
  uint64_t offset = append ? bytes.size() : clipped(seek, byte_seek ? 1 : obs, max_expanded + 1);
  if (offset > max_expanded || length > max_expanded - offset || padding > max_expanded - offset - length) {
    error("size exceeds 64 MiB"); return;
  }
  auto end = offset + length + padding;
  bytes.resize(preserve ? std::max<uint64_t>(bytes.size(), end) : end);
  std::copy_n(source.begin() + begin, length, bytes.begin() + offset);
  std::fill_n(bytes.begin() + offset + length, padding, 0);
  if (to.empty()) out.assign(bytes.begin(), bytes.end());
  else check(fs.write(dst, bytes, exclusive ? Create::Never : nocreate ? Create::Must : Create::May, false), to);
}

void FileCommand::find() {
  Args roots;
  size_t i = 0;
  if (!operands.empty() && (operands[0] == "-L" || operands[0] == "-H" || operands[0] == "-P")) ++i;
  if (i < operands.size() && operands[i] == "--") ++i;
  while (i < operands.size() && !operands[i].starts_with('-') &&
         operands[i] != "!" && operands[i] != "(" && operands[i] != ")")
    roots.push_back(operands[i++]);
  if (roots.empty()) roots.push_back(".");
  uint64_t min_depth = 0, max_depth = UINT64_MAX;
  int64_t now = now_unix_seconds();
  bool postorder = false, implicit_print = true, prune = false, remove = false;
  using Test = std::function<bool(const string&, const Node&)>;
  Test always = [](const string&, const Node&) { return true; };
  auto predicate = [&]() -> Test {
    auto op = operands[i++];
    if (op == "-depth") { postorder = true; return always; }
    if (op == "-prune") return [&](const string&, const Node&) { prune = true; return true; };
    if (op == "-empty") return [&](const string&, const Node& node) {
      if (node.kind == NodeKind::File) return node.size == 0;
      auto it = fs.children().find(node.id);
      return it == fs.children().end() || it->second.empty();
    };
    if (op == "-print" || op == "-print0") {
      implicit_print = false;
      return [&, op](const string& name, const Node&) {
        out += name + (op == "-print" ? '\n' : '\0');
        return true;
      };
    }
    if (op == "-delete") {
      postorder = true;
      implicit_print = false;
      // The remaining tests may still read this node. Defer erasing it
      // until the whole expression has been evaluated.
      return [&](const string&, const Node&) { remove = true; return true; };
    }
    if (i == operands.size()) return {};
    string arg = operands[i++];
    if (op == "-maxdepth" || op == "-mindepth") {
      if (!number(arg, op == "-maxdepth" ? max_depth : min_depth)) return {};
      return always;
    }
    if (op == "-name" || op == "-path" || op == "-iname" || op == "-ipath") {
      return [op, arg](const string& name, const Node&) {
        auto text = op.ends_with("name") ? base_name(name) : name;
        return fnmatch(arg.c_str(), text.c_str(), op[1] == 'i' ? FNM_CASEFOLD : 0) == 0;
      };
    }
    if (op == "-type" && (arg == "d" || arg == "f"))
      return [arg](const string&, const Node& n) { return (n.kind == NodeKind::Dir) == (arg == "d"); };
    if (op == "-newer") {
      auto ref = fs.stat(path(arg));
      if (!check(ref, arg)) return {};
      return [mtime = ref.value.mtime](const string&, const Node& n) { return n.mtime > mtime; };
    }
    char sign = '=';
    if (arg.starts_with('+') || arg.starts_with('-') || arg.starts_with('/')) {
      sign = arg[0];
      arg.erase(0, 1);
    }
    uint64_t value;
    if (op == "-perm" && number(arg, value, 8) && value <= 07777)
      return [value, sign](const string&, const Node& n) {
        return sign == '=' ? n.mode == value : sign == '-' ? (n.mode & value) == value : (n.mode & value) != 0;
      };
    if (sign == '/') return {};
    uint64_t unit = 1;
    if (op == "-size") {
      unit = 512;
      if (!arg.empty() && !std::isdigit((unsigned char)arg.back())) {
        if (!size_value("1" + arg.substr(arg.size() - 1), unit)) return {};
        arg.pop_back();
      }
    } else if (op == "-mtime") unit = 86400;
    else if (op == "-mmin") unit = 60;
    else if (op != "-inum") return {};
    if (!number(arg, value)) return {};
    return [=](const string&, const Node& n) {
      uint64_t actual = op == "-size" ? blocks(n.size, unit) : op == "-inum" ? n.id :
                        uint64_t(std::max<int64_t>(0, now - n.mtime)) / unit;
      return sign == '=' ? actual == value : sign == '-' ? actual < value : actual > value;
    };
  };

  // Parse the complete expression before walking. In particular, a typo after
  // -delete must cause a syntax error before the first file is touched.
  std::function<Test(int)> expression = [&](int depth) -> Test {
    if (depth > 32) return {};
    std::vector<std::vector<Test>> groups(1);
    while (i < operands.size() && operands[i] != ")") {
      if (operands[i] == "-o" || operands[i] == "-or") {
        if (groups.back().empty()) return {};
        groups.emplace_back();
        ++i;
      } else if (operands[i] == "-a" || operands[i] == "-and") {
        if (groups.back().empty()) return {};
        ++i;
      }
      bool negate = false;
      while (i < operands.size() && (operands[i] == "!" || operands[i] == "-not")) {
        ++i;
        negate = !negate;
      }
      if (i == operands.size()) return {};
      Test test;
      if (operands[i] == "(") {
        ++i;
        test = expression(depth + 1);
        if (i == operands.size() || operands[i++] != ")") return {};
      } else test = predicate();
      if (!test) return {};
      if (negate) test = std::not_fn(std::move(test));
      groups.back().push_back(std::move(test));
    }
    if (groups.back().empty()) return {};
    return [groups = std::move(groups)](const string& name, const Node& node) {
      for (auto& group : groups) {
        if (std::all_of(group.begin(), group.end(), [&](auto& test) { return test(name, node); }))
          return true;
      }
      return false;
    };
  };
  auto match = i == operands.size() ? always : expression(0);
  if (!match || i != operands.size()) {
    if (!failed) error("invalid or unsupported expression");
    return;
  }
  for (auto& root : roots) {
    if (!walk(root, [&](const string& name, const Node& node, size_t depth) {
      prune = remove = false;
      if (depth >= min_depth && match(name, node) && implicit_print) out += name + "\n";
      if (remove && name != ".") {
        auto p = path(name);
        if (under(cwd, p)) return error(name + ": directory in use");
        if (!check(fs.remove(p, false), name)) return false;
      }
      return !prune;
    }, postorder, max_depth)) return;
  }
}

// The kernel flushes the store when fsync is dispatched, even if the VFS
// epoch has not changed. Validate every requested file before that flush.
void FileCommand::fsync() {
  if (operands.empty()) { error("missing file"); return; }
  for (auto& name : operands) if (!check(fs.resolve(path(name)), name)) return;
}

void FileCommand::getopt() {
  if (has('T')) return;
  if (!has('o') && operands.empty()) { error("missing option specification"); return; }
  size_t i = 0;
  const auto& spec = has('o') ? flags['o'] : operands[i++];
  std::map<string, int> definitions;
  std::istringstream longopts(flags['l']);
  for (string name; std::getline(longopts, name, ','); ) {
    int count = name.ends_with("::") ? 2 : name.ends_with(':') ? 1 : 0;
    name.resize(name.size() - count);
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != name.npos) {
      error("invalid long option"); return;
    }
    definitions[name] = count;
  }
  auto quote = [&](const string& s) {
    if (has('u') || (!has('o') && !has('n') && flags['l'].empty())) return s;
    string quoted = "'";
    for (char c : s) {
      if (c == '\'') quoted += "'\\''";
      else quoted += c;
    }
    return quoted + "'";
  };
  auto reject = [&](const string& message) {
    failed = true;
    if (!has('q')) out += (has('n') ? flags['n'] : cmd) + ": " + message + "\n";
  };
  Args remaining;
  bool done = false;
  for (; i < operands.size(); ++i) {
    const auto& arg = operands[i];
    if (!done && arg == "--") { done = true; continue; }
    if (done || arg.size() < 2 || !arg.starts_with('-')) {
      remaining.push_back(arg);
      done |= spec.starts_with('+');
      continue;
    }
    const bool is_long = arg.starts_with("--") || (has('a') && arg.size() > 2);
    for (size_t j = 1; j < arg.size(); ++j) {
      bool attached;
      int count;
      string option;
      if (is_long) {
        auto eq = arg.find('=');
        size_t start = arg.starts_with("--") ? 2 : 1;
        auto key = arg.substr(start, eq - start);
        auto it = definitions.find(key);
        if (it == definitions.end()) { reject("unknown option " + arg); return; }
        option = "--" + key;
        count = it->second;
        attached = eq != arg.npos;
        if (attached && !count) { reject("unexpected argument for " + option); return; }
        j = attached ? eq : arg.size();
      } else {
        auto pos = spec.find(arg[j]);
        option = string("-") + arg[j];
        if (pos == spec.npos || arg[j] == ':') { reject("invalid option " + option); return; }
        count = spec.compare(pos + 1, 2, "::") == 0 ? 2 : spec[pos + 1] == ':' ? 1 : 0;
        attached = j + 1 < arg.size();
      }
      out += " " + option;
      if (count) {
        string value;
        if (attached) value = arg.substr(j + 1);
        else if (count == 1) {
          if (++i == operands.size()) { reject("missing argument for " + option); return; }
          value = operands[i];
        }
        out += " " + quote(value);
        break;
      }
    }
  }
  out += " --";
  for (auto& arg : remaining) out += " " + quote(arg);
  out += '\n';
  if (has('Q')) out.clear();
}

using Lines = std::vector<string_view>;

bool split_lines(string_view s, Lines& result) {
  while (!s.empty()) {
    if (result.size() >= 1'000'000) return false;
    auto pos = s.find('\n');
    auto line = pos == s.npos ? s : s.substr(0, pos + 1);
    result.push_back(line);
    s.remove_prefix(line.size());
  }
  return true;
}

struct Range {
  uint64_t start, count = 1;

  bool parse(string_view text, char sign) {
    if (!text.starts_with(sign)) return false;
    text.remove_prefix(1);
    auto comma = text.find(',');
    if (!number(text.substr(0, comma), start)) return false;
    if (comma != text.npos && !number(text.substr(comma + 1), count)) return false;
    if (count > 0) {
      if (start == 0) return false;
      --start;
    }
    return true;
  }
};

// Apply exact unified hunks. Validate both sides' offsets, line counts and
// context before issuing any VFS writes, including for multi-file patches.
bool apply_hunks(const Lines& diff, size_t& i, const string& source, bool reverse, string& result) {
  Lines lines;
  if (!split_lines(source, lines) || i >= diff.size() || !diff[i].starts_with("@@ ")) return false;
  size_t cursor = 0, written = 0;
  while (i < diff.size() && diff[i].starts_with("@@ ")) {
    auto header = diff[i++].substr(3);
    auto space = header.find(' ');
    if (space == header.npos) return false;
    Range from{}, to{};
    if (!from.parse(header.substr(0, space), '-')) return false;
    header.remove_prefix(space + 1);
    auto end = header.find(" @@");
    if (end == header.npos || !to.parse(header.substr(0, end), '+')) return false;
    if (reverse) std::swap(from, to);
    if (from.start < cursor || from.start > lines.size()) return false;
    written += from.start - cursor;
    while (cursor < from.start) result += lines[cursor++];
    if (to.start != written) return false;
    while (from.count || to.count) {
      if (i == diff.size()) return false;
      auto line = diff[i++];
      char marker = line.front();
      if (marker != '+' && marker != '-' && marker != ' ') return false;
      line.remove_prefix(1);
      if (i < diff.size() && diff[i].starts_with("\\ No newline at end of file")) {
        if (line.ends_with('\n')) line.remove_suffix(1);
        ++i;
      }
      if (marker != (reverse ? '-' : '+')) {
        if (from.count == 0 || cursor >= lines.size() || lines[cursor++] != line) return false;
        --from.count;
      }
      if (marker != (reverse ? '+' : '-')) {
        if (to.count == 0) return false;
        result += line;
        --to.count;
        ++written;
      }
    }
  }
  while (cursor < lines.size()) result += lines[cursor++];
  return true;
}

void FileCommand::patch() {
  if (operands.size() > (has('i') ? 1u : 2u)) { error("unexpected operand"); return; }
  const string dir = has('d') ? path(flags['d']) : cwd;
  if (!check(fs.resolve_dir(dir), dir)) return;
  uint64_t strip = 0;
  if (has('p') && !number(flags['p'], strip)) { error("invalid strip count"); return; }
  auto patchfile = has('i') ? flags['i'] : operands.size() == 2 ? operands[1] : "-";
  string text;
  if (patchfile != "-") {
    auto data = fs.read_text(path(patchfile));
    if (!check(data, patchfile)) return;
    text = std::move(data.value);
  }
  Lines lines;
  const string& diff = patchfile == "-" ? input : text;
  if (diff.find('\0') != string::npos || !is_valid_utf8(diff) || !split_lines(diff, lines)) {
    error("expected a UTF-8 unified diff"); return;
  }
  struct Change { string name, target, data; bool remove; };
  std::vector<Change> changes;
  uint64_t bytes = 0;
  size_t i = 0;
  while (i < lines.size()) {
    if (!lines[i].starts_with("--- ")) {
      if (lines[i].starts_with("@@ ") || lines[i].starts_with('+') || lines[i].starts_with('-')) {
        error("invalid diff"); return;
      }
      ++i;
      continue;
    }
    if (i + 1 == lines.size() || !lines[i + 1].starts_with("+++ ")) { error("missing new file header"); return; }
    auto header_name = [](string_view header) {
      auto s = header.substr(4);
      return string(s.substr(0, s.find_first_of("\t\r\n")));
    };
    auto old_name = header_name(lines[i++]);
    auto new_name = header_name(lines[i++]);
    if (has('R')) std::swap(old_name, new_name);
    bool create = old_name == "/dev/null";
    bool remove = new_name == "/dev/null";
    string name = create ? new_name : old_name;
    if (!operands.empty()) name = operands.front();
    else {
      if (!has('p')) name = base_name(name);
      else {
        for (uint64_t n = 0; n < strip; ++n) {
          auto slash = name.find('/');
          if (slash == name.npos) { error("cannot strip path " + name); return; }
          name.erase(0, slash + 1);
        }
      }
      if (name.empty() || is_absolute(name) || !under(normalize_path(child(dir, name)), dir)) {
        error("invalid target " + name); return;
      }
    }
    auto target = normalize_path(is_absolute(name) ? name : child(dir, name));
    if (fs.is_synthetic(target) || (create && (remove || fs.exists(target))) ||
        std::any_of(changes.begin(), changes.end(), [&](auto& change) { return target == change.target; })) {
      error("conflicting target " + name); return;
    }
    auto source = create ? Result<string>{} : fs.read_text(target);
    if (!check(source, name) || !check(fs.resolve_dir(parent_path(target)), name)) return;
    string data;
    if (!apply_hunks(lines, i, source.value, has('R'), data) || (remove && !data.empty())) {
      error(name + ": patch does not apply"); return;
    }
    bytes += data.size();
    if (bytes > max_expanded) { error("patched files exceed 64 MiB"); return; }
    remove |= has('E') && data.empty();
    changes.push_back({name, target, std::move(data), remove});
  }
  if (changes.empty()) { error("no unified diff found"); return; }
  for (auto& change : changes) {
    auto& [name, target, data, remove] = change;
    if (!has('s')) out += (has('C') ? "checking file " : "patching file ") + name + "\n";
    if (has('C')) continue;
    if (remove) {
      if (!check(fs.remove(target, false), name)) return;
    } else if (!check(fs.write(target, ByteVec(data.begin(), data.end()), Create::May, false), name)) return;
  }
}

// Scripted line editor. Read commands and inserted text only from stdin.
// File operations are explicit and stay inside the VFS, with no shell escapes.
void FileCommand::ed() {
  if (operands.size() > 1) { error("expected at most one file"); return; }
  if (!is_valid_utf8(input) || input.find('\0') != string::npos) { error("expected text input"); return; }
  string file = operands.empty() ? "" : operands.front();
  Args buffer;
  size_t current = 0;
  uint64_t read_bytes = 0;
  bool dirty = false;
  auto read_file = [&](const string& name, size_t pos, bool replace) {
    if (name.empty() || name.starts_with('!')) return error("expected a file name");
    auto data = fs.read_text(path(name));
    if (!check(data, name)) return false;
    if (replace) read_bytes = 0;
    read_bytes += data.value.size();
    if (read_bytes > max_expanded) return error("buffer too large");
    Lines lines;
    if (!split_lines(data.value, lines)) return error("file too large");
    if (replace) { buffer.clear(); file = name; }
    buffer.insert(buffer.begin() + pos, lines.begin(), lines.end());
    if (!lines.empty() && !buffer[pos + lines.size() - 1].ends_with('\n'))
      buffer[pos + lines.size() - 1] += '\n';
    current = pos + lines.size();
    dirty = !replace;
    if (!has('s')) out += to_string(data.value.size()) + "\n";
    return true;
  };
  if (!file.empty() && fs.exists(path(file)) && !read_file(file, 0, true)) return;
  auto collect = [&](size_t first, size_t last) {
    string text;
    for (size_t n = first; n <= last; ++n) text += buffer[n - 1];
    return text;
  };
  std::istringstream stream(input);
  for (string line; std::getline(stream, line); ) {
    string_view rest(line);
    auto address = [&](size_t fallback) -> size_t {
      if (rest.empty()) return fallback;
      if (rest.front() == '.' || rest.front() == '$') {
        size_t value = rest.front() == '.' ? current : buffer.size();
        rest.remove_prefix(1);
        return value;
      }
      auto len = rest.find_first_not_of("0123456789");
      if (len == 0) return fallback;
      auto digits = rest.substr(0, len);
      uint64_t value;
      rest.remove_prefix(digits.size());
      return number(digits, value) && value <= buffer.size() ? size_t(value) : buffer.size() + 1;
    };
    auto first = address(rest.starts_with(',') ? 1 : current);
    auto last = first;
    if (rest.starts_with(',')) {
      rest.remove_prefix(1);
      last = address(buffer.size());
    }
    bool addressed = rest.size() != line.size();
    if (line.empty()) first = last = current + 1;
    char op = rest.empty() ? 'p' : rest.front();
    if (!rest.empty()) rest.remove_prefix(1);
    if (op == 'q' || op == 'Q') {
      if (op == 'q' && dirty) error("unsaved changes");
      return;
    }
    if (op == '=' && !addressed) last = buffer.size();
    if ((op == 'w' || op == 'W') && !addressed) { first = 1; last = buffer.size(); }
    if (last > buffer.size() || (last < first && !buffer.empty()) ||
        (!first && string_view("pndcswiW").find(op) != rest.npos)) {
      error("invalid address"); return;
    }
    if (op == 'a' || op == 'i' || op == 'c') {
      Args added;
      while (std::getline(stream, line) && line != ".") added.push_back(line + "\n");
      size_t pos = op == 'a' ? last : first - 1;
      if (op == 'c') buffer.erase(buffer.begin() + pos, buffer.begin() + last);
      buffer.insert(buffer.begin() + pos, added.begin(), added.end());
      current = pos + added.size();
      dirty = true;
    } else if (op == 'd') {
      buffer.erase(buffer.begin() + first - 1, buffer.begin() + last);
      current = std::min(first, buffer.size());
      dirty = true;
    } else if (op == 'p' || op == 'n') {
      for (size_t n = first; n <= last; ++n) {
        if (op == 'n') out += to_string(n) + "\t";
        out += buffer[n - 1];
      }
      current = last;
    } else if (op == '=') out += to_string(last) + "\n";
    else if (op == 's') {
      // Share the BRE and replacement implementation with sed.
      if (rest.empty()) { error("missing substitution"); return; }
      const char delimiter = rest.front();
      size_t end = 1;
      for (int count = 0; count < 2; ++count) {
        while (end < rest.size() && rest[end] != delimiter) {
          if (rest[end] == '\\') ++end;
          ++end;
        }
        if (end >= rest.size()) { error("incomplete substitution"); return; }
        ++end;
      }
      auto suffix = rest.substr(end);
      if (suffix.find_first_not_of("gp") != suffix.npos) { error("invalid substitution flag"); return; }
      auto script = "s" + string(rest.substr(0, end)) + (suffix.find('g') == suffix.npos ? "" : "g");
      auto reply = text_applets({"sed", "-e", script}, fs, cwd, collect(first, last));
      if (!reply || reply->code || reply->output.empty()) { error("invalid substitution"); return; }
      Lines changed;
      if (!split_lines(reply->output.front(), changed)) { error("buffer too large"); return; }
      buffer.erase(buffer.begin() + first - 1, buffer.begin() + last);
      buffer.insert(buffer.begin() + first - 1, changed.begin(), changed.end());
      current = first - 1 + changed.size();
      if (suffix.find('p') != suffix.npos && current) out += buffer[current - 1];
      dirty = true;
    } else if (op == 'f' || op == 'e' || op == 'r' || op == 'w' || op == 'W') {
      bool quit = op == 'w' && rest.starts_with('q');
      if (quit) rest.remove_prefix(1);
      while (rest.starts_with(' ') || rest.starts_with('\t')) rest.remove_prefix(1);
      string name = rest.empty() ? file : string(rest);
      if (name.empty() || name.starts_with('!')) { error("expected a file name"); return; }
      if (op == 'f') {
        file = name;
        out += name + "\n";
      } else if (op == 'e' || op == 'r') {
        if (op == 'e' && dirty) { error("unsaved changes"); return; }
        if (!read_file(name, op == 'e' ? 0 : addressed ? last : buffer.size(), op == 'e')) return;
      } else {
        auto p = path(name);
        if (fs.is_synthetic(p)) { error(name + ": read-only"); return; }
        auto data = op == 'W' && fs.exists(p) ? fs.read(p) : Result<ByteVec>{};
        if (!check(data, name)) return;
        auto text = collect(first, last);
        if (text.size() + data.value.size() > max_expanded) { error("file too large"); return; }
        data.value.insert(data.value.end(), text.begin(), text.end());
        if (!check(fs.write(p, data.value, Create::May, false), name)) return;
        if (file.empty()) file = name;
        if (!has('s')) out += to_string(text.size()) + "\n";
        if (first == 1 && last == buffer.size()) dirty = false;
        if (quit) return;
      }
    } else { error("unsupported command"); return; }
    if (out.size() > max_expanded || buffer.size() > 1'000'000) { error("buffer too large"); return; }
  }
}
}  // namespace

std::optional<TerminalReply> file_applets(const Args& args, VFS& fs,
                                          const string& cwd, const string& input) {
  if (args.empty()) return {};
  static constexpr struct {
    string_view name, options, usage;
    void (FileCommand::*run)();
  } commands[] = {
    {"basename", "as:z", "[-az] [-s SUFFIX] FILE... | FILE [SUFFIX]", &FileCommand::paths},
    {"chmod", "Rv", "[-Rv] MODE FILE...", &FileCommand::modify},
    {"cp", "afnpRrt:Tuv", "[-afnpRrTuv] SOURCE... DEST | -t DIR SOURCE...", &FileCommand::copy},
    {"dd", "", "[if=FILE] [of=FILE] [bs=N] [count=N] [skip=N] [seek=N] [conv=FLAGS]", &FileCommand::dd},
    {"df", "hkmP", "[-hkmP] [FILE...]", &FileCommand::usage},
    {"dirname", "z", "[-z] FILE...", &FileCommand::paths},
    {"du", "abcd:hkms", "[-abchkms] [-d DEPTH] [FILE...]", &FileCommand::usage},
    {"ed", "s", "[-s] [FILE]\nRead editing commands from stdin.", &FileCommand::ed},
    {"find", "", "[PATH...] [EXPRESSION]\nTests include -name, -path, -type, -size, -mtime, -empty and -perm.\nActions include -print, -print0, -prune and -delete.", &FileCommand::find},
    {"fsync", "d", "[-d] FILE...", &FileCommand::fsync},
    {"getopt", "al:n:o:qQTu", "[-aqQu] [-n NAME] [-l LONGOPTS] -o OPTS -- ARGS...", &FileCommand::getopt},
    {"install", "cdDm:pt:Tv", "[-cDpTv] [-m MODE] SOURCE... DEST | -d [-m MODE] DIR...", &FileCommand::copy},
    {"ls", "1aAdFhilnpRrsSt", "[-1aAdFhilnpRrsSt] [FILE...]", &FileCommand::list},
    {"mkdir", "m:pv", "[-pv] [-m MODE] DIR...", &FileCommand::modify},
    {"mktemp", "dp:qtu", "[-dqtu] [-p DIR] [TEMPLATE]", &FileCommand::temp},
    {"mv", "fnt:Tuv", "[-fnTuv] SOURCE... DEST | -t DIR SOURCE...", &FileCommand::copy},
    {"patch", "Cd:Ei:p:Rs", "[-CERs] [-d DIR] [-p N] [-i PATCHFILE] [FILE [PATCHFILE]]", &FileCommand::patch},
    {"pwd", "LP", "[-LP]", &FileCommand::paths},
    {"readlink", "efmnqsvz", "[-efmnqsvz] FILE...", &FileCommand::paths},
    {"realpath", "emz", "[-emz] FILE...", &FileCommand::paths},
    {"rm", "dfRrv", "[-dfRrv] FILE...", &FileCommand::modify},
    {"rmdir", "pv", "[-pv] DIR...", &FileCommand::modify},
    {"stat", "c:t", "[-t] [-c FORMAT] FILE...", &FileCommand::stat},
    {"touch", "cd:mr:t:", "[-cm] [-r FILE | -t TIME | -d DATE] FILE...", &FileCommand::modify},
    {"truncate", "cs:", "[-c] -s [+|-]SIZE FILE...", &FileCommand::modify},
    {"unlink", "", "FILE", &FileCommand::modify},
  };
  for (const auto& entry : commands) {
    if (args[0] != entry.name) continue;
    if (args.size() > 1 && args[1] == "--help")
      return TerminalReply{{"Usage: " + args[0] + " " + string(entry.usage) + "\n"}, {}};
    FileCommand command{fs, cwd, args[0], input, {}, {}, {}};
    if (command.parse(args, entry.options)) (command.*entry.run)();
    TerminalReply reply;
    reply.code = command.failed ? 1 : 0;
    if (args[0] == "getopt" && command.has('T')) reply.code = 4;
    if (!command.out.empty() && !(command.failed && command.has('q')))
      reply.output.push_back(std::move(command.out));
    return reply;
  }
  return {};
}
