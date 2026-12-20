#include "kernel/applets.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <locale>
#include <map>
#include <memory>
#include <random>
#include <regex.h>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {
using std::string;
using std::string_view;
using std::to_string;
using Strings = std::vector<string>;
constexpr auto npos = string::npos;

// Commands are synchronous on the WASM UI thread. Bound expansion, record
// tables, and writes even when a compact program generates a lot of output.
constexpr size_t byte_limit = 32 * 1024 * 1024;
constexpr size_t record_limit = 1'000'000;

[[noreturn]] void fail(const string& message) { throw std::runtime_error(message); }

void append(string& out, string_view data) {
  if (data.size() > byte_limit || out.size() > byte_limit - data.size())
    fail("output too large");
  out += data;
}

size_t number(string_view s, size_t max = byte_limit, int base = 10) {
  size_t n = 0;
  auto result = std::from_chars(s.data(), s.data() + s.size(), n, base);
  if (result.ec != std::errc{} || result.ptr != s.data() + s.size() || n > max)
    fail("invalid number: " + string(s));
  return n;
}

size_t positive(string_view s, size_t max = byte_limit) {
  auto n = number(s, max);
  if (!n) fail("expected a positive number");
  return n;
}

size_t bytes(string_view s) {
  if (s.starts_with("0x")) return number(s.substr(2), byte_limit, 16);
  size_t scale = 1;
  if (s.ends_with('b')) scale = 512;
  if (s.ends_with('k') || s.ends_with('K')) scale = 1024;
  if (s.ends_with('m') || s.ends_with('M')) scale = 1024 * 1024;
  if (scale != 1) s.remove_suffix(1);
  return number(s, byte_limit / scale) * scale;
}

// A final delimiter terminates the preceding record, without manufacturing
// an extra line at EOF. Field lists, in contrast, keep trailing empty fields.
Strings split(const string& data, char delim = '\n', bool fields = false) {
  Strings items;
  for (size_t i = 0; i < data.size() || fields;) {
    if (items.size() >= record_limit) fail("too many records");
    const auto end = data.find(delim, i);
    items.push_back(data.substr(i, end - i));
    if (end == npos) break;
    i = end + 1;
  }
  return items;
}

Strings words(const string& data) {
  std::istringstream stream(data);
  Strings fields;
  for (string field; stream >> field;) {
    if (fields.size() >= record_limit) fail("too many fields");
    fields.push_back(field);
  }
  return fields;
}

string join(const Strings& fields, const string& delim = "\n") {
  string out;
  for (size_t i = 0; i < fields.size(); ++i) {
    if (i) append(out, delim);
    append(out, fields[i]);
  }
  return out;
}

string lower(string value) {
  for (char& c : value) c = char(std::tolower((unsigned char)c));
  return value;
}

bool continuation(unsigned char c) { return (c & 0xc0) == 0x80; }

size_t next_char(const string& data, size_t i) {
  ++i;
  while (i < data.size() && continuation(data[i])) ++i;
  return i;
}

char escape(const string& s, size_t& i) {
  if (i == s.size()) return '\\';
  char c = s[i++];
  switch (c) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case 'v': return '\v';
    case 'f': return '\f';
    case 'a': return '\a';
    case 'b': return '\b';
    case 'x':
      if (i + 2 <= s.size()) {
        i += 2;
        return char(number(s.substr(i - 2, 2), 255, 16));
      }
      break;
    default:
      if (c >= '0' && c <= '7') {
        size_t begin = i - 1;
        while (i < s.size() && i - begin < 3 && s[i] >= '0' && s[i] <= '7') ++i;
        return char(number(s.substr(begin, i - begin), 255, 8));
      }
  }
  return c;
}

string unescape(const string& s) {
  string out;
  for (size_t i = 0; i < s.size();) {
    char c = s[i++];
    out += c == '\\' ? escape(s, i) : c;
  }
  return out;
}

struct Options {
  std::map<char, Strings> flags;
  Strings args;
  bool has(char option) const { return flags.contains(option); }
  string get(char option, string fallback = {}) const {
    return has(option) ? flags.at(option).back() : fallback;
  }
  void operands(size_t min, size_t max) const {
    if (args.size() < min) fail("missing operand");
    if (args.size() > max) fail("too many operands");
  }
};

Options parse(const Strings& argv, string_view flags, string_view params) {
  Options o;
  bool options = true;
  for (size_t i = 1; i < argv.size(); ++i) {
    const auto& s = argv[i];
    if (options && s == "--") {
      options = false;
    } else if (options && s.size() > 1 && s[0] == '-') {
      if ((argv[0] == "head" || argv[0] == "tail" || argv[0] == "strings") &&
          std::isdigit((unsigned char)s[1])) {
        o.flags['n'].push_back(s.substr(1));
        continue;
      }
      for (size_t j = 1; j < s.size(); ++j) {
        char c = s[j];
        if (params.find(c) != npos) {
          if (j + 1 < s.size()) o.flags[c].push_back(s.substr(j + 1));
          else if (++i < argv.size()) o.flags[c].push_back(argv[i]);
          else fail(string("option requires an argument: -") + c);
          break;
        }
        if (flags.find(c) == npos) fail(string("invalid option: -") + c);
        o.flags[c].emplace_back();
      }
    } else {
      o.args.push_back(s);
    }
  }
  return o;
}

struct Command {
  const string& name;
  VFS& fs;
  const string& cwd;
  const string& input;
  Options opt;
  string out;
  int code = 0;
  bool consumed = false;

  string path(const string& name) const {
    if (name.empty() || name.find('\0') != npos) fail("invalid path");
    return normalize_path(is_absolute(name) ? name : cwd + "/" + name);
  }

  string read(const string& file) {
    if (file == "-") {
      if (consumed) return {};
      consumed = true;
      return input;
    }
    auto data = fs.read(path(file));
    if (!is_ok(data.err)) fail(file + ": " + data.msg);
    if (data.value.size() > byte_limit) fail(file + ": input too large");
    return {data.value.begin(), data.value.end()};
  }

  void write(const string& file, string_view data) {
    auto result = fs.write(path(file), ByteVec(data.begin(), data.end()), Create::May, false);
    if (!is_ok(result.err)) fail(file + ": " + result.msg);
  }

  const Strings& files() {
    if (opt.args.empty()) opt.args.push_back("-");
    return opt.args;
  }

  string all() {
    string data;
    for (const auto& file : files()) append(data, read(file));
    return data;
  }

  void print(string_view data) { append(out, data); }
  void line(string_view data) { print(data); print("\n"); }
};

void cat(Command& cmd) {
  auto& o = cmd.opt;
  auto data = cmd.all();
  bool visible = o.has('v') || o.has('A') || o.has('e') || o.has('t');
  if (cmd.name == "catv") visible = !o.has('v');
  bool nl = cmd.name == "nl";
  if (o.flags.empty() && !nl && !visible) return cmd.print(data);
  string style = o.get('b', "t");
  if (nl && style != "a" && style != "t" && style != "n")
    fail("expected -b a, t or n");
  size_t width = nl ? number(o.get('w', "6"), 1024) : 6;
  size_t count = nl ? number(o.get('v', "1")) : 1;
  size_t step = nl ? positive(o.get('i', "1")) : 1;
  string separator = nl ? o.get('s', "\t") : "\t";
  bool start = true, blank = false;
  for (unsigned char c : data) {
    if (start) {
      if (!nl && blank && o.has('s') && c == '\n') continue;
      blank = c == '\n';
      bool numbered = nl ? (style == "a" || (style == "t" && !blank))
                         : (o.has('b') ? !blank : o.has('n') || o.has('N'));
      if (numbered) {
        string n = to_string(count);
        if (n.size() < width) cmd.print(string(width - n.size(), ' '));
        cmd.print(n);
        cmd.print(separator);
        count += step;
      } else if (nl) {
        cmd.print(string(width + separator.size(), ' '));
      }
    }
    start = c == '\n';
    if (!nl && start && (o.has('A') || o.has('e') || o.has('E'))) cmd.print("$");
    if (c == '\t' && (o.has('A') || o.has('t') || o.has('T'))) {
      cmd.print("^I");
    } else if (!nl && visible && c != '\t' && !start) {
      if (c >= 128) { cmd.print("M-"); c -= 128; }
      if (c < 32 || c == 127) { cmd.print("^"); c ^= 64; }
      cmd.out += char(c);
    } else cmd.out += char(c);
  }
}

void head_tail(Command& cmd) {
  auto& o = cmd.opt;
  bool tail = cmd.name == "tail";
  bool binary = o.has('c');
  string count = o.get(binary ? 'c' : 'n', "10");
  bool plus = count.starts_with('+'), minus = count.starts_with('-');
  size_t n = bytes(plus || minus ? count.substr(1) : count);
  bool from_end = tail ? !plus : minus;
  if (tail && plus && n) --n;
  const auto& files = cmd.files();
  bool first = true;
  for (const auto& file : files) {
    auto data = cmd.read(file);
    if (o.has('v') || (files.size() > 1 && !o.has('q'))) {
      if (!first) cmd.print("\n");
      cmd.line("==> " + (file == "-" ? "standard input" : file) + " <==");
    }
    first = false;
    size_t pos = std::min(n, data.size());
    if (binary) {
      if (from_end) pos = data.size() - pos;
    } else if (from_end) {
      pos = data.size();
      for (size_t i = 0; i < n && pos; ++i) {
        if (data[pos - 1] == '\n') --pos;
        while (pos && data[pos - 1] != '\n') --pos;
      }
    } else {
      pos = 0;
      for (size_t i = 0; i < n && pos < data.size(); ++i) {
        auto end = data.find('\n', pos);
        pos = end == npos ? data.size() : end + 1;
      }
    }
    cmd.print(tail ? string_view(data).substr(pos) : string_view(data).substr(0, pos));
  }
}

void wc(Command& cmd) {
  auto& o = cmd.opt;
  using Counts = std::array<size_t, 5>;
  Counts total{};
  bool stdin_only = o.args.empty();
  auto show = [&](const Counts& n, const string& filename) {
    Strings fields;
    for (size_t i = 0; i < n.size(); ++i) {
      if (o.flags.empty() ? i == 0 || i == 1 || i == 3 : o.has("lwmcL"[i]))
        fields.push_back(to_string(n[i]));
    }
    if (!stdin_only) fields.push_back(filename);
    cmd.line(join(fields, " "));
  };
  for (const auto& file : cmd.files()) {
    auto data = cmd.read(file);
    Counts n{0, 0, 0, data.size(), 0};
    bool word = false;
    size_t column = 0;
    for (unsigned char c : data) {
      if (c == '\n') ++n[0];
      if (std::isspace(c)) word = false;
      else if (!word) { ++n[1]; word = true; }
      if (!continuation(c)) ++n[2];
      if (c == '\n' || c == '\r') column = 0;
      else if (c == '\t') column += 8 - column % 8;
      else if (c >= 32 && !continuation(c)) ++column;
      n[4] = std::max(n[4], column);
    }
    show(n, file);
    for (size_t i = 0; i < 4; ++i) total[i] += n[i];
    total[4] = std::max(total[4], n[4]);
  }
  if (o.args.size() > 1) show(total, "total");
}

void reverse(Command& cmd) {
  for (const auto& file : cmd.files()) {
    string data = cmd.read(file);
    if (cmd.name == "tac") {
      for (size_t end = data.size(); end;) {
        size_t begin = end - 1;
        while (begin && data[begin - 1] != '\n') --begin;
        cmd.print(string_view(data).substr(begin, end - begin));
        end = begin;
      }
    } else {
      for (size_t i = 0; i < data.size();) {
        const size_t end = data.find('\n', i);
        for (size_t j = std::min(end, data.size()); j > i;) {
          size_t start = j - 1;
          while (start > i && continuation(data[start])) --start;
          cmd.print(string_view(data).substr(start, j - start));
          j = start;
        }
        if (end == npos) break;
        cmd.print("\n");
        i = end + 1;
      }
    }
  }
}

void convert_eol(Command& cmd) {
  bool dos = cmd.opt.has('d') || (!cmd.opt.has('u') && cmd.name == "unix2dos");
  for (const auto& file : cmd.files()) {
    string data = cmd.read(file), result;
    for (size_t i = 0; i < data.size(); ++i) {
      if (data[i] == '\r' && i + 1 < data.size() && data[i + 1] == '\n') continue;
      if (data[i] == '\n' && dos) result += '\r';
      result += data[i];
    }
    if (file == "-") cmd.print(result);
    else cmd.write(file, result);
  }
}

void tee(Command& cmd) {
  for (const auto& file : cmd.opt.args) {
    if (cmd.opt.has('a') && cmd.fs.exists(cmd.path(file))) {
      auto old = cmd.read(file);
      append(old, cmd.input);
      cmd.write(file, old);
    } else cmd.write(file, cmd.input);
  }
  cmd.print(cmd.input);
}

void split_files(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(0, 2);
  size_t len = positive(o.get('a', "2"), 32);
  size_t count = o.has('b') ? bytes(o.get('b')) : positive(o.get('l', "1000"));
  if (!count) fail("invalid chunk size");
  string data = cmd.read(o.args.empty() ? "-" : o.args[0]);
  string prefix = o.args.size() > 1 ? o.args[1] : "x";
  size_t chunks = o.has('b') ? data.size() : std::count(data.begin(), data.end(), '\n') +
      (!data.empty() && data.back() != '\n');
  chunks = (chunks + count - 1) / count;
  size_t base = o.has('d') ? 10 : 26, limit = 1;
  for (size_t i = 0; i < len && limit < 10000; ++i) limit *= base;
  if (chunks > limit || chunks > 10000) fail("too many output files");
  for (size_t pos = 0, seq = 0; pos < data.size(); ++seq) {
    size_t end = std::min(data.size(), pos + count);
    if (!o.has('b')) {
      end = pos;
      for (size_t i = 0; i < count && end < data.size(); ++i) {
        auto newline = data.find('\n', end);
        end = newline == npos ? data.size() : newline + 1;
      }
    }
    string suffix(len, ' ');
    size_t n = seq;
    for (size_t j = len; j; --j, n /= base)
      suffix[j - 1] = char((o.has('d') ? '0' : 'a') + n % base);
    cmd.write(prefix + suffix, string_view(data).substr(pos, end - pos));
    pos = end;
  }
}

void layout(Command& cmd) {
  auto& o = cmd.opt;
  bool fold = cmd.name == "fold";
  size_t width = fold ? positive(o.get('w', "80")) : positive(o.get('t', "8"), 4096);
  auto data = cmd.all();
  size_t column = 0;
  bool initial = true;
  size_t start = 0, split_at = 0;
  for (size_t i = 0; i < data.size();) {
    char c = data[i];
    if (c == '\n') {
      if (fold) cmd.print(string_view(data).substr(start, i - start));
      cmd.print("\n");
      start = split_at = ++i;
      initial = true;
      column = 0;
      continue;
    }
    if (cmd.name == "unexpand" && (initial || o.has('a') || o.has('t')) &&
        (c == ' ' || c == '\t')) {
      size_t end = column;
      while (i < data.size() && (data[i] == ' ' || data[i] == '\t'))
        end += data[i++] == '\t' ? width - end % width : 1;
      while (column < end) {
        size_t tab = width - column % width;
        if (column + tab <= end && (tab > 1 || column + 1 < end)) {
          cmd.print("\t");
          column += tab;
        } else {
          cmd.print(" ");
          ++column;
        }
      }
      continue;
    }
    size_t next = fold && o.has('b') ? i + 1 : next_char(data, i);
    size_t advance = c == '\t' && !o.has('b') ? 8 - column % 8 : 1;
    if (fold) {
      if (i > start && column + advance > width) {
        size_t end = o.has('s') && split_at > start ? split_at : i;
        cmd.line(string_view(data).substr(start, end - start));
        i = start = split_at = end;
        column = 0;
        continue;
      }
      if (c == ' ' || c == '\t') split_at = next;
    } else {
      if (c == '\t') advance = width - column % width;
      if (cmd.name == "expand" && c == '\t' && (initial || !o.has('i')))
        cmd.print(string(advance, ' '));
      else cmd.print(string_view(data).substr(i, next - i));
    }
    if (c != ' ' && c != '\t') initial = false;
    column += advance;
    i = next;
  }
  if (fold) cmd.print(string_view(data).substr(start));
}

void cut(Command& cmd) {
  auto& o = cmd.opt;
  if (o.has('b') + o.has('c') + o.has('f') != 1) fail("specify one of -b, -c or -f");
  char mode = o.has('f') ? 'f' : o.has('b') ? 'b' : 'c';
  string delim = unescape(o.get('d', "\t"));
  if (delim.size() != 1 || (mode != 'f' && (o.has('d') || o.has('s'))))
    fail("expected a single field delimiter with -f");
  std::vector<std::pair<size_t, size_t>> ranges;
  for (const auto& part : split(o.get(mode), ',', true)) {
    auto dash = part.find('-');
    if (part == "-") fail("invalid range");
    size_t a = dash == 0 ? 1 : positive(part.substr(0, dash));
    size_t b = dash == npos ? a : dash + 1 == part.size() ? npos : positive(part.substr(dash + 1));
    if (a > b) fail("decreasing range");
    ranges.emplace_back(a, b);
  }
  std::sort(ranges.begin(), ranges.end());
  for (const auto& file : cmd.files()) {
    for (const auto& line : split(cmd.read(file))) {
      if (mode == 'f' && line.find(delim) == npos) {
        if (!o.has('s')) cmd.line(line);
        continue;
      }
      size_t range = 0;
      bool first = true;
      for (size_t pos = 0, index = 1; pos < line.size() || mode == 'f'; ++index) {
        while (range < ranges.size() && ranges[range].second < index) ++range;
        if (range == ranges.size()) break;
        auto end = mode == 'f' ? line.find(delim, pos)
                               : mode == 'b' ? pos + 1 : next_char(line, pos);
        if (ranges[range].first <= index) {
          if (!first && mode == 'f') cmd.print(delim);
          cmd.print(string_view(line).substr(pos, end - pos));
          first = false;
        }
        if (end == npos) break;
        pos = end + (mode == 'f');
      }
      cmd.print("\n");
    }
  }
}

void paste(Command& cmd) {
  string delims = unescape(cmd.opt.get('d', "\t"));
  if (delims.empty()) fail("missing delimiters");
  auto separator = [&](size_t index) {
    char c = delims[index % delims.size()];
    if (c) cmd.print(string_view(&c, 1));
  };
  std::vector<Strings> columns;
  size_t lines = 0;
  const auto& files = cmd.files();
  size_t pipes = std::count(files.begin(), files.end(), "-");
  size_t next_pipe = 0;
  Strings pipe_lines;
  if (pipes > 1 && !cmd.opt.has('s')) pipe_lines = split(cmd.read("-"));
  for (const auto& file : files) {
    Strings col;
    if (file == "-" && !pipe_lines.empty()) {
      // Every '-' consumes the next record from the same stream.
      for (size_t i = next_pipe++; i < pipe_lines.size(); i += pipes)
        col.push_back(std::move(pipe_lines[i]));
    } else col = split(cmd.read(file));
    if (cmd.opt.has('s')) {
      for (size_t i = 0; i < col.size(); ++i) {
        if (i) separator(i - 1);
        cmd.print(col[i]);
      }
      cmd.print("\n");
    } else {
      lines = std::max(lines, col.size());
      columns.push_back(std::move(col));
    }
  }
  for (size_t i = 0; i < lines; ++i) {
    for (size_t j = 0; j < columns.size(); ++j) {
      if (j) separator(j - 1);
      if (i < columns[j].size()) cmd.print(columns[j][i]);
    }
    cmd.print("\n");
  }
}

string charset(const string& set) {
  string result;
  auto take = [&](size_t& i) {
    char c = set[i++];
    return (unsigned char)(c == '\\' ? escape(set, i) : c);
  };
  for (size_t i = 0; i < set.size();) {
    if (set.compare(i, 2, "[:") == 0) {
      size_t end = set.find(":]", i + 2);
      auto type = set.substr(i + 2, end - i - 2);
      auto mask = std::ctype<char>::mask{};
      using Base = std::ctype_base;
      if (type == "alpha") mask = Base::alpha;
      else if (type == "alnum") mask = Base::alnum;
      else if (type == "blank") mask = Base::blank;
      else if (type == "cntrl") mask = Base::cntrl;
      else if (type == "digit") mask = Base::digit;
      else if (type == "graph") mask = Base::graph;
      else if (type == "lower") mask = Base::lower;
      else if (type == "upper") mask = Base::upper;
      else if (type == "space") mask = Base::space;
      else if (type == "print") mask = Base::print;
      else if (type == "punct") mask = Base::punct;
      else if (type == "xdigit") mask = Base::xdigit;
      else fail("invalid character class");
      if (end == npos) fail("unclosed character class");
      const auto& facet = std::use_facet<std::ctype<char>>(std::locale::classic());
      for (int j = 0; j < 128; ++j) if (facet.is(mask, char(j))) result += char(j);
      i = end + 2;
    } else {
      int a = take(i), b = a;
      if (i + 1 < set.size() && set[i] == '-') {
        ++i;
        b = take(i);
        if (b < a) fail("reversed range");
      }
      for (int j = a; j <= b; ++j) result += char(j);
    }
    if (result.size() > 65536) fail("set too large");
  }
  return result;
}

void tr(Command& cmd) {
  auto& o = cmd.opt;
  bool del = o.has('d'), squeeze = o.has('s');
  o.operands(squeeze != del ? 1 : 2, del && !squeeze ? 1 : 2);
  string src = charset(o.args[0]);
  string dst = o.args.size() == 2 ? charset(o.args[1]) : string{};
  if (o.has('c') || o.has('C')) {
    string complement;
    for (int i = 0; i < 256; ++i) if (src.find(char(i)) == npos) complement += char(i);
    src = std::move(complement);
  }
  if (!del && o.args.size() == 2 && dst.empty()) fail("empty translation set");
  std::array<int, 256> mapping{};
  std::array<bool, 256> collapse{};
  for (size_t i = 0; i < mapping.size(); ++i) mapping[i] = int(i);
  for (size_t i = 0; i < src.size(); ++i) {
    unsigned char c = src[i];
    if (del) mapping[c] = -1;
    else if (!dst.empty()) mapping[c] = (unsigned char)dst[std::min(i, dst.size() - 1)];
  }
  if (squeeze)
    for (unsigned char c : o.args.size() == 2 ? dst : src) collapse[c] = true;
  for (unsigned char c : cmd.input) {
    int ch = mapping[c];
    if (ch < 0 || (collapse[ch] && !cmd.out.empty() && cmd.out.back() == char(ch))) continue;
    cmd.out += char(ch);
  }
}

void sort_lines(Command& cmd) {
  auto& o = cmd.opt;
  char sep = o.has('z') ? '\0' : '\n';
  string delim = unescape(o.get('t'));
  if (o.has('t') && delim.size() != 1) fail("expected a single delimiter");
  size_t first = 0, last = npos;
  bool numeric = o.has('n') || o.has('g'), reverse = o.has('r');
  if (o.has('k')) {
    auto key = o.get('k');
    while (key.ends_with('n') || key.ends_with('r')) {
      if (key.back() == 'n') numeric = true;
      else reverse = true;
      key.pop_back();
    }
    size_t comma = key.find(',');
    first = positive(key.substr(0, comma)) - 1;
    if (comma != npos) last = positive(key.substr(comma + 1));
    if (last <= first) fail("invalid key");
  }
  struct Entry { string line, key; double num; };
  std::vector<Entry> entries;
  for (const auto& file : cmd.files()) {
    for (auto& line : split(cmd.read(file), sep)) {
      string key = line;
      if (o.has('k')) {
        auto fields = delim.empty() ? words(line) : split(line, delim[0], true);
        key.clear();
        for (size_t i = first; i < std::min(last, fields.size()); ++i) {
          if (i != first) key += delim.empty() ? " " : delim;
          key += fields[i];
        }
      }
      if (o.has('f')) key = lower(key);
      if (o.has('b')) key.erase(0, key.find_first_not_of(" \t"));
      double n = numeric ? std::strtod(key.c_str(), nullptr) : 0;
      if (std::isnan(n)) n = 0;
      if (entries.size() == record_limit) fail("too many records");
      entries.push_back({std::move(line), std::move(key), n});
    }
  }
  auto compare = [&](const Entry& a, const Entry& b) {
    return numeric ? int(a.num > b.num) - int(a.num < b.num) : a.key.compare(b.key);
  };
  auto less = [&](const Entry& a, const Entry& b) {
    int diff = compare(a, b);
    if (!diff && !o.has('s') && !o.has('u')) diff = a.line.compare(b.line);
    return reverse ? diff > 0 : diff < 0;
  };
  if (o.has('c')) {
    for (size_t i = 1; i < entries.size(); ++i) {
      if (less(entries[i], entries[i-1]) || (o.has('u') && !compare(entries[i], entries[i-1]))) {
        cmd.code = 1;
        cmd.line("sort: disorder at line " + to_string(i + 1));
        return;
      }
    }
    return;
  }
  std::stable_sort(entries.begin(), entries.end(), less);
  for (size_t i = 0; i < entries.size(); ++i) {
    if (i && o.has('u') && !compare(entries[i], entries[i-1])) continue;
    cmd.print(entries[i].line);
    cmd.out += sep;
  }
  if (o.has('o')) { cmd.write(o.get('o'), cmd.out); cmd.out.clear(); }
}

void uniq(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(0, 2);
  char sep = o.has('z') ? '\0' : '\n';
  size_t skip = number(o.get('s', "0")), fields = number(o.get('f', "0"));
  size_t limit = o.has('w') ? number(o.get('w')) : npos;
  auto key = [&](const string& line) {
    size_t i = 0;
    for (size_t n = 0; n < fields && i < line.size(); ++n) {
      i = line.find_first_not_of(" \t", i);
      if (i != npos) i = line.find_first_of(" \t", i);
    }
    string s = line.substr(std::min(line.size(), std::min(i, line.size()) + skip), limit);
    return o.has('i') ? lower(s) : s;
  };
  auto lines = split(cmd.read(o.args.empty() ? "-" : o.args[0]), sep);
  for (size_t i = 0; i < lines.size();) {
    size_t end = i + 1;
    auto current = key(lines[i]);
    while (end < lines.size() && key(lines[end]) == current) ++end;
    bool duplicate = end - i > 1;
    if (!(duplicate ? o.has('u') : o.has('d'))) {
      if (o.has('c')) {
        string count = to_string(end - i);
        if (count.size() < 7) cmd.print(string(7 - count.size(), ' '));
        cmd.print(count + " ");
      }
      cmd.print(lines[i]);
      cmd.out += sep;
    }
    i = end;
  }
  if (o.args.size() == 2) { cmd.write(o.args[1], cmd.out); cmd.out.clear(); }
}

void shuf(Command& cmd) {
  auto& o = cmd.opt;
  char sep = o.has('z') ? '\0' : '\n';
  Strings items;
  if (o.has('i')) {
    o.operands(0, 0);
    auto bounds = split(o.get('i'), '-', true);
    if (bounds.size() != 2) fail("expected LO-HI");
    auto first = number(bounds[0]), last = number(bounds[1]);
    if (last < first || last - first >= record_limit) fail("invalid range");
    for (size_t i = first; i <= last; ++i) items.push_back(to_string(i));
  } else if (o.has('e')) items = o.args;
  else { o.operands(0, 1); items = split(cmd.all(), sep); }
  std::mt19937 generator(std::random_device{}());
  std::shuffle(items.begin(), items.end(), generator);
  size_t count = o.has('n') ? std::min(number(o.get('n')), items.size()) : items.size();
  for (size_t i = 0; i < count; ++i) { cmd.print(items[i]); cmd.out += sep; }
  if (o.has('o')) { cmd.write(o.get('o'), cmd.out); cmd.out.clear(); }
}

// libc POSIX regular expressions are available in both the native and
// Emscripten builds. Keep the enclosing match and nine sed captures.
struct Regex {
  regex_t re{};
  std::array<regmatch_t, 10> match{};
  size_t start = 0;
  Regex(const Regex&) = delete;
  Regex& operator=(const Regex&) = delete;
  explicit Regex(const string& pattern, bool extended = true, bool insensitive = false) {
    if (pattern.size() > 4096 || pattern.find('\0') != npos) fail("invalid pattern");
    int error = regcomp(&re, pattern.c_str(), (extended ? REG_EXTENDED : 0) |
                                                (insensitive ? REG_ICASE : 0));
    if (error) {
      char reason[256]{};
      regerror(error, &re, reason, sizeof reason);
      fail(reason);
    }
  }
  ~Regex() { regfree(&re); }

  bool find(const string& line, size_t pos = 0) {
    if (pos > line.size()) return false;
    start = pos;
    int result = regexec(&re, line.c_str() + pos, match.size(), match.data(), pos ? REG_NOTBOL : 0);
    if (result && result != REG_NOMATCH) fail("regular expression matching failed");
    return result == 0;
  }
  size_t begin() const { return start + match[0].rm_so; }
  size_t end() const { return start + match[0].rm_eo; }
  string_view group(const string& line, int n) const {
    auto [begin, end] = match[n];
    return begin < 0 ? string_view{} : string_view(line).substr(start + begin, end - begin);
  }
};

void walk_files(Command& cmd, const string& name, Strings& files, int depth = 0) {
  if (depth > 128 || files.size() >= 100000) fail("too many paths");
  if (name == "-") { files.push_back(name); return; }
  auto id = cmd.fs.resolve(cmd.path(name));
  if (!is_ok(id.err) || cmd.fs.get_node(id.value).kind == NodeKind::File) {
    files.push_back(name);
    return;
  }
  auto dir = cmd.fs.list(cmd.path(name));
  if (!is_ok(dir.err)) fail(name + ": " + dir.msg);
  for (const auto& item : dir.value) {
    string child = name + (name.ends_with('/') ? "" : "/") + item.name;
    walk_files(cmd, child, files, depth + 1);
  }
}

void grep(Command& cmd) {
  auto& o = cmd.opt;
  bool literal = o.has('F') || cmd.name == "fgrep";
  bool recursive = o.has('r') || o.has('R');
  bool insensitive = o.has('i');
  size_t limit = o.has('m') ? number(o.get('m')) : npos;
  size_t before = number(o.get('B', o.get('C', "0")));
  size_t after = number(o.get('A', o.get('C', "0")));
  bool context = (before || after) && !o.has('o');
  Strings patterns;
  if (!o.has('e') && !o.has('f')) {
    if (o.args.empty()) fail("missing pattern");
    patterns = split(o.args.front(), '\n', true);
    o.args.erase(o.args.begin());
  }
  if (o.has('e')) {
    for (const auto& s : o.flags.at('e'))
      for (auto& p : split(s, '\n', true)) patterns.push_back(std::move(p));
  }
  if (o.has('f')) {
    for (const auto& file : o.flags.at('f'))
      for (auto& p : split(cmd.read(file))) patterns.push_back(std::move(p));
  }
  if (patterns.size() > 4096) fail("too many patterns");
  std::vector<std::unique_ptr<Regex>> compiled;
  for (auto& p : patterns) {
    if (!literal) compiled.push_back(std::make_unique<Regex>(p, o.has('E') || cmd.name == "egrep", insensitive));
    else if (insensitive) p = lower(p);
  }
  Strings files;
  if (recursive) {
    if (o.args.empty()) o.args.push_back(".");
    for (const auto& path : o.args) walk_files(cmd, path, files);
  } else files = cmd.files();

  auto word = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
  cmd.code = 1;
  for (const auto& file : files) {
    bool label = o.has('H') || (!o.has('h') && (recursive || files.size() > 1));
    string name = file == "-" ? "(standard input)" : file;
    string prefix = label ? name + ":" : "";
    size_t count = 0, lineno = 0;
    char sep = o.has('z') ? '\0' : '\n';
    string data;
    try { data = cmd.read(file); }
    catch (const std::runtime_error& error) {
      if (!o.has('s')) cmd.line(cmd.name + ": " + error.what());
      cmd.code = 2;
      continue;
    }
    if (o.has('I') && data.find('\0') != npos) data.clear();
    auto lines = split(data, sep);
    size_t emitted = 0;
    auto emit = [&](string_view text, size_t index, char delim) {
      if (label) { cmd.print(name); cmd.out += delim; }
      if (o.has('n')) { cmd.print(to_string(index)); cmd.out += delim; }
      cmd.print(text);
      cmd.out += sep;
    };
    auto emit_context = [&](size_t end) {
      while (emitted < end) {
        ++emitted;
        emit(lines[emitted - 1], emitted, '-');
      }
    };
    size_t pending = 0;
    for (const auto& line : lines) {
      if (count == limit) break;
      ++lineno;
      string folded;
      if (literal && insensitive) folded = lower(line);
      const string& haystack = literal && insensitive ? folded : line;
      bool print = !(o.has('c') || o.has('l') || o.has('L') || o.has('q'));
      bool found = false;
      for (size_t pos = 0; pos <= line.size();) {
        size_t start = npos, end = 0;
        for (size_t i = 0; i < patterns.size(); ++i) {
          size_t a, b;
          if (literal) {
            a = haystack.find(patterns[i], pos);
            if (a == npos) continue;
            b = a + patterns[i].size();
          } else {
            if (!compiled[i]->find(line, pos)) continue;
            a = compiled[i]->begin();
            b = compiled[i]->end();
          }
          if (a < start || (a == start && b > end)) { start = a; end = b; }
        }
        if (start == npos || (o.has('x') && (start || end != line.size()))) break;
        if (o.has('w') && ((start && word(line[start-1])) || (end < line.size() && word(line[end])))) {
          pos = start + 1;
          continue;
        }
        found = true;
        if (!print || !o.has('o') || o.has('v')) break;
        if (end != start) emit(string_view(line).substr(start, end - start), lineno, ':');
        pos = end + (end == start);
      }
      if (found == o.has('v')) continue;
      if (o.has('q')) { cmd.code = 0; return; }
      ++count;
      if (o.has('l') || o.has('L')) break;
      if (print && !o.has('o')) {
        if (context) {
          emit_context(std::min(lineno - 1, pending));
          size_t start = lineno - 1 - std::min(before, lineno - 1);
          if (emitted && emitted < start) cmd.line("--");
          emitted = std::max(emitted, start);
          emit_context(lineno - 1);
          emitted = lineno;
          pending = std::min(lines.size(), lineno + after);
        }
        emit(line, lineno, ':');
      }
    }
    emit_context(pending);
    bool selected = o.has('L') ? count == 0 : count > 0;
    if (selected && cmd.code != 2) cmd.code = 0;
    if (o.has('l') || o.has('L')) {
      if (selected) cmd.line(name);
    } else if (o.has('c')) cmd.line(prefix + to_string(count));
  }
}

// Read a /pattern/ or quoted literal, unescaping the delimiter itself.
string delimited(const string& script, size_t& i, char delim) {
  string value;
  while (i < script.size()) {
    char c = script[i++];
    if (c == delim) return value;
    if (c == '\\' && i < script.size()) {
      if (script[i] != delim) value += '\\';
      c = script[i++];
    }
    value += c;
  }
  fail("unterminated expression");
}

string program(Command& cmd) {
  auto& o = cmd.opt;
  Strings scripts;
  if (o.has('e')) scripts = o.flags.at('e');
  if (o.has('f')) {
    for (const auto& file : o.flags.at('f')) scripts.push_back(cmd.read(file));
  }
  if (scripts.empty()) {
    if (o.args.empty()) fail("missing program");
    scripts.push_back(o.args.front());
    o.args.erase(o.args.begin());
  }
  return join(scripts);
}

struct Address {
  size_t number = 0;
  std::unique_ptr<Regex> pattern;
  bool specified() const { return number || pattern; }
  bool matches(size_t n, size_t end, const string& line) const {
    if (pattern) return pattern->find(line);
    return !number || n == (number == npos ? end : number);
  }
};

struct Edit {
  Address from, to;
  bool active = false, negate = false, global = false, print = false;
  char op = 0;
  size_t occurrence = 1;
  std::unique_ptr<Regex> pattern;
  string replacement;

  bool selected(size_t n, size_t end, const string& line) {
    bool already = active;
    if (!active && !from.matches(n, end, line)) return negate;
    active = to.specified();
    if (to.number && (to.number <= n || n == end)) active = false;
    if (already && to.pattern && to.pattern->find(line)) active = false;
    return !negate;
  }

  bool substitute(string& line) {
    string output;
    size_t used = 0, count = 0, previous_end = npos;
    for (size_t pos = 0; pattern->find(line, pos);) {
      size_t a = pattern->begin(), b = pattern->end();
      pos = b + (a == b);
      if (a == b && a == previous_end) continue;
      previous_end = b;
      if (++count < occurrence) continue;
      append(output, string_view(line).substr(used, a - used));
      for (size_t i = 0; i < replacement.size();) {
        char c = replacement[i++];
        if (c == '&') append(output, pattern->group(line, 0));
        else if (c == '\\' && i < replacement.size()) {
          if (replacement[i] >= '1' && replacement[i] <= '9')
            append(output, pattern->group(line, replacement[i++] - '0'));
          else output += escape(replacement, i);
        } else output += c;
      }
      used = b;
      if (!global) break;
    }
    if (count < occurrence) return false;
    append(output, string_view(line).substr(used));
    line = std::move(output);
    return true;
  }
};

std::vector<Edit> parse_edits(const string& s, bool extended) {
  std::vector<Edit> edits;
  size_t i = 0;
  auto space = [&] { while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i; };
  auto integer = [&] {
    auto start = i;
    while (i < s.size() && std::isdigit((unsigned char)s[i])) ++i;
    return positive(s.substr(start, i - start));
  };
  auto address = [&] {
    Address a;
    space();
    if (s[i] == '$') { a.number = npos; ++i; }
    else if (s[i] == '/') {
      ++i;
      a.pattern = std::make_unique<Regex>(delimited(s, i, '/'), extended);
    } else if (std::isdigit((unsigned char)s[i])) a.number = integer();
    space();
    return a;
  };
  while (i < s.size()) {
    if (s[i] == ';' || std::isspace((unsigned char)s[i])) { ++i; continue; }
    if (edits.size() >= 1024) fail("too many edits");
    auto& e = edits.emplace_back();
    e.from = address();
    if (s[i] == ',') {
      ++i;
      e.to = address();
      if (!e.from.specified() || !e.to.specified()) fail("invalid range");
    }
    if (s[i] == '!') { e.negate = true; ++i; space(); }
    if (i == s.size()) fail("missing command");
    e.op = s[i++];
    if (e.op == 's') {
      if (i == s.size()) fail("missing delimiter");
      char delim = s[i++];
      auto pattern = delimited(s, i, delim);
      e.replacement = delimited(s, i, delim);
      bool insensitive = false;
      while (i < s.size() && s[i] != ';' && s[i] != '\n') {
        char flag = s[i++];
        if (flag == 'g') e.global = true;
        else if (flag == 'i' || flag == 'I') insensitive = true;
        else if (flag == 'p') e.print = true;
        else if (std::isdigit((unsigned char)flag)) { --i; e.occurrence = integer(); }
        else if (flag != ' ' && flag != '\t') fail("invalid substitution flag");
      }
      e.pattern = std::make_unique<Regex>(pattern, extended, insensitive);
    } else if (e.op == 'a' || e.op == 'i' || e.op == 'c') {
      space();
      if (s[i] == '\\') ++i;
      auto end = std::min(s.size(), s.find('\n', i));
      e.replacement = unescape(s.substr(i, end - i));
      i = end;
    } else if (string_view("pdq=").find(e.op) == npos) fail("unsupported command");
    space();
    if (i < s.size() && s[i] != ';' && s[i] != '\n') fail("expected command separator");
  }
  return edits;
}

void sed(Command& cmd) {
  auto& o = cmd.opt;
  auto edits = parse_edits(program(cmd), o.has('E') || o.has('r'));
  if (o.has('i') && (o.args.empty() || std::find(o.args.begin(), o.args.end(), "-") != o.args.end()))
    fail("-i requires an input file");
  auto process = [&](const string& data) {
    auto lines = split(data);
    for (auto& edit : edits) edit.active = false;
    for (size_t i = 0; i < lines.size(); ++i) {
      string& line = lines[i];
      bool deleted = false, quit = false;
      string pending;
      for (auto& edit : edits) {
        if (!edit.selected(i + 1, lines.size(), line)) continue;
        switch (edit.op) {
          case 's': if (edit.substitute(line) && edit.print) cmd.line(line); break;
          case 'p': cmd.line(line); break;
          case '=': cmd.line(to_string(i + 1)); break;
          case 'q': quit = true; break;
          case 'd': deleted = true; break;
          case 'i': cmd.line(edit.replacement); break;
          case 'a': append(pending, edit.replacement + "\n"); break;
          case 'c': if (!edit.active) cmd.line(edit.replacement); deleted = true; break;
        }
        if (deleted || quit) break;
      }
      if (!deleted && !o.has('n')) {
        cmd.print(line);
        if (i + 1 < lines.size() || data.ends_with('\n')) cmd.print("\n");
      }
      cmd.print(pending);
      if (quit) break;
    }
  };
  if (o.has('i')) {
    for (const auto& file : o.args) {
      process(cmd.read(file));
      cmd.write(file, cmd.out);
      cmd.out.clear();
    }
  } else process(cmd.all());
}

// A bounded awk interpreter. Expressions and statements only access the
// current record and local variables. No system(), getline or host streams.
struct Awk {
  Command& cmd;
  explicit Awk(Command& command) : cmd(command) {}
  std::map<string, string> vars{{"FS", " "}, {"OFS", " "}, {"ORS", "\n"}};
  std::map<string, std::unique_ptr<Regex>> patterns;
  Strings fields;
  string record;
  string source;
  size_t pos = 0;

  Regex& regex(const string& pattern) {
    auto& p = patterns[pattern];
    if (patterns.size() > 512) fail("too many patterns");
    if (!p) p = std::make_unique<Regex>(pattern);
    return *p;
  }
  void space() {
    while (pos < source.size() && std::isspace((unsigned char)source[pos])) ++pos;
  }
  bool eat(string_view token) {
    space();
    if (source.compare(pos, token.size(), token)) return false;
    pos += token.size();
    return true;
  }
  void expect(string_view token) {
    if (!eat(token)) fail("expected " + string(token));
  }
  string identifier() {
    space();
    size_t start = pos;
    while (std::isalnum((unsigned char)source[pos]) || source[pos] == '_') ++pos;
    return source.substr(start, pos - start);
  }
  static double value(const string& s) { return std::strtod(s.c_str(), nullptr); }
  static bool numeric(const string& s) {
    char* end;
    std::strtod(s.c_str(), &end);
    return !s.empty() && end == s.c_str() + s.size();
  }
  static bool truth(const string& s) { return numeric(s) ? value(s) != 0 : !s.empty(); }
  static string format(double n) {
    if (!std::isfinite(n)) fail("invalid arithmetic");
    std::ostringstream out;
    out << n;
    return out.str();
  }

  string primary(int depth) {
    if (depth > 48) fail("expression too deep");
    if (eat("(")) {
      auto v = expression(0, depth + 1);
      expect(")");
      return v;
    }
    if (eat("\"")) return unescape(delimited(source, pos, '"'));
    if (eat("/")) return regex(delimited(source, pos, '/')).find(record) ? "1" : "0";
    if (eat("!")) return truth(primary(depth + 1)) ? "0" : "1";
    if (eat("-")) return format(-value(primary(depth + 1)));
    if (eat("$")) {
      string index = primary(depth + 1);
      size_t field = number(index);
      return !field ? record : field <= fields.size() ? fields[field - 1] : "";
    }
    if (std::isdigit((unsigned char)source[pos]) || source[pos] == '.') {
      char* end;
      const char* begin = source.c_str() + pos;
      std::strtod(begin, &end);
      if (end == begin) fail("invalid number");
      pos += end - begin;
      return string(begin, size_t(end - begin));
    }
    auto name = identifier();
    if (name.empty()) fail("expected expression");
    if (eat("(")) {
      auto arg = expression(0, depth + 1);
      expect(")");
      if (name == "length") return to_string(arg.size());
      if (name == "tolower") return lower(arg);
      if (name == "toupper") {
        for (auto& c : arg) c = char(std::toupper((unsigned char)c));
        return arg;
      }
      if (name == "int") return format(std::trunc(value(arg)));
      fail("unsupported function: " + name);
    }
    if (name == "length") return to_string(record.size());
    return vars[name];
  }

  string expression(int priority = 0, int depth = 0) {
    auto a = primary(depth);
    for (;;) {
      space();
      static constexpr std::pair<string_view, int> operators[] = {
        {"||",1}, {"&&",2}, {"!~",3}, {"~",3}, {"==",3}, {"!=",3},
        {">=",3}, {"<=",3}, {"<",3}, {">",3}, {"+",5}, {"-",5}, {"*",6}, {"/",6}, {"%",6}
      };
      string_view op;
      int level = 0;
      for (auto [symbol, prec] : operators) {
        if (!source.compare(pos, symbol.size(), symbol)) { op = symbol; level = prec; break; }
      }
      if (!level && (source[pos] == '$' || source[pos] == '"' ||
                     std::isalnum((unsigned char)source[pos]) || source[pos] == '_')) level = 4;
      if (level <= priority) break;
      pos += op.size();
      if (op == "~" || op == "!~") {
        auto pattern = eat("/") ? delimited(source, pos, '/') : primary(depth + 1);
        a = regex(pattern).find(a) != (op == "!~") ? "1" : "0";
        continue;
      }
      auto b = expression(level, depth + 1);
      if (op.empty()) { append(a, b); continue; }
      double x = value(a), y = value(b);
      if (level >= 5) {
        if (y == 0 && (op == "/" || op == "%")) fail("division by zero");
        a = format(op == "+" ? x + y : op == "-" ? x - y : op == "*" ? x * y :
                   op == "/" ? x / y : std::fmod(x, y));
      } else {
        int cmp = numeric(a) && numeric(b) ? int(x > y) - int(x < y) : a.compare(b);
        bool pass = op == "==" ? cmp == 0 : op == "!=" ? cmp != 0 :
                    op == "<" ? cmp < 0 : op == "<=" ? cmp <= 0 :
                    op == ">" ? cmp > 0 : op == ">=" ? cmp >= 0 :
                    op == "&&" ? truth(a) && truth(b) : truth(a) || truth(b);
        a = pass ? "1" : "0";
      }
    }
    return a;
  }

  void statement() {
    auto name = identifier();
    if (name.empty()) fail("expected statement");
    if (name == "print") {
      space();
      if (source[pos] == ';' || source[pos] == '}' || pos == source.size()) cmd.print(record);
      else {
        cmd.print(expression());
        while (eat(",")) { cmd.print(vars["OFS"]); cmd.print(expression()); }
      }
      cmd.print(vars["ORS"]);
    } else {
      auto& v = vars[name];
      if (eat("++")) v = format(value(v) + 1);
      else if (eat("--")) v = format(value(v) - 1);
      else if (eat("+=")) v = format(value(v) + value(expression()));
      else if (eat("-=")) v = format(value(v) - value(expression()));
      else if (eat("=")) v = expression();
      else fail("unsupported statement: " + name);
    }
  }

  struct Rule { string pattern, action; };
  void execute(const Rule& rule) {
    source = rule.pattern;
    pos = 0;
    if (!source.empty() && source != "BEGIN" && source != "END") {
      bool match = truth(expression());
      space();
      if (pos != source.size()) fail("invalid pattern");
      if (!match) return;
    }
    source = rule.action;
    pos = 0;
    while (true) {
      space();
      if (pos == source.size()) break;
      if (eat(";")) continue;
      statement();
      if (pos < source.size() && !eat(";")) fail("expected ';'");
    }
  }

  void run(const string& script) {
    if (script.size() > 65536) fail("program too long");
    std::vector<Rule> rules;
    size_t begin = 0;
    bool in_action = false;
    Rule rule;
    auto trimmed = [](string s) {
      s.erase(0, s.find_first_not_of(" \r\n\t"));
      s.erase(s.find_last_not_of(" \r\n\t") + 1);
      return s;
    };
    for (size_t i = 0; i < script.size();) {
      char c = script[i++];
      if (c == '"' || (c == '/' && !in_action && (i - 1 == script.find_first_not_of(" \t", begin) ||
          (i > 1 && script.substr(begin, i - 1 - begin).find('~') != npos)))) {
        delimited(script, i, c);
      } else if (c == '{' && !in_action) {
        rule.pattern = trimmed(script.substr(begin, i - 1 - begin));
        in_action = true;
        begin = i;
      } else if (c == '}' && in_action) {
        rule.action = script.substr(begin, i - 1 - begin);
        rules.push_back(rule);
        in_action = false;
        begin = i;
      } else if ((c == ';' || c == '\n') && !in_action) {
        string pattern = trimmed(script.substr(begin, i - 1 - begin));
        if (!pattern.empty()) rules.push_back({pattern, "print"});
        begin = i;
      }
    }
    if (in_action) fail("unclosed action");
    auto last = trimmed(script.substr(begin));
    if (!last.empty()) rules.push_back({last, "print"});
    if (cmd.opt.has('F')) vars["FS"] = unescape(cmd.opt.get('F'));
    if (cmd.opt.has('v')) {
      for (const auto& assignment : cmd.opt.flags.at('v')) {
        auto equals = assignment.find('=');
        if (!equals || equals == npos) fail("expected VAR=VALUE");
        vars[assignment.substr(0, equals)] = unescape(assignment.substr(equals + 1));
      }
    }
    vars["NR"] = vars["FNR"] = vars["NF"] = "0";
    for (const auto& r : rules) if (r.pattern == "BEGIN") execute(r);
    size_t nr = 0;
    for (const auto& file : cmd.files()) {
      size_t fnr = 0;
      vars["FILENAME"] = file;
      for (auto& line : split(cmd.read(file))) {
        record = std::move(line);
        vars["NR"] = to_string(++nr);
        vars["FNR"] = to_string(++fnr);
        const auto& sep = vars["FS"];
        if (record.empty()) fields.clear();
        else if (sep == " ") fields = words(record);
        else if (sep.size() == 1) fields = split(record, sep[0], true);
        else {
          fields.clear();
          size_t pos = 0;
          while (pos < record.size()) {
            if (fields.size() >= record_limit) fail("too many fields");
            if (sep.empty()) {
              size_t next = next_char(record, pos);
              fields.push_back(record.substr(pos, next - pos));
              pos = next;
            } else {
              auto& re = regex(sep);
              if (!re.find(record, pos)) { fields.push_back(record.substr(pos)); break; }
              if (re.end() == re.begin()) fail("empty field separator match");
              fields.push_back(record.substr(pos, re.begin() - pos));
              pos = re.end();
              if (pos == record.size()) fields.emplace_back();
            }
          }
        }
        vars["NF"] = to_string(fields.size());
        for (const auto& r : rules)
          if (r.pattern != "BEGIN" && r.pattern != "END") execute(r);
      }
    }
    for (const auto& r : rules) if (r.pattern == "END") execute(r);
  }
};

void awk(Command& cmd) {
  Awk interpreter{cmd};
  interpreter.run(program(cmd));
}

void cmp(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(1, 4);
  string first = o.args[0], second = o.args.size() < 2 ? "-" : o.args[1];
  auto a = cmd.read(first), b = cmd.read(second);
  if (o.args.size() > 2) a.erase(0, bytes(o.args[2]));
  if (o.args.size() > 3) b.erase(0, bytes(o.args[3]));
  size_t line = 1;
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    if (a[i] != b[i]) {
      cmd.code = 1;
      if (o.has('s')) return;
      if (!o.has('l')) {
        cmd.line(first + " " + second + " differ: byte " + to_string(i + 1) + ", line " + to_string(line));
        return;
      }
      std::ostringstream diff;
      diff << std::setw(6) << i + 1 << std::oct << ' ' << std::setw(3)
           << unsigned((unsigned char)a[i]) << ' ' << std::setw(3) << unsigned((unsigned char)b[i]);
      cmd.line(diff.str());
    }
    if (a[i] == '\n') ++line;
  }
  if (a.size() != b.size()) {
    cmd.code = 1;
    if (!o.has('s')) cmd.line("cmp: EOF on " + (a.size() < b.size() ? first : second));
  }
}

void comm(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(2, 2);
  auto a = split(cmd.read(o.args[0])), b = split(cmd.read(o.args[1]));
  for (size_t i = 0, j = 0; i < a.size() || j < b.size();) {
    int col = j == b.size() || (i < a.size() && a[i] < b[j]) ? 1 :
              i == a.size() || b[j] < a[i] ? 2 : 3;
    if (!o.has(char('0' + col))) {
      for (int k = 1; k < col; ++k) if (!o.has(char('0' + k))) cmd.print("\t");
      cmd.line(col == 2 ? b[j] : a[i]);
    }
    i += col != 2;
    j += col != 1;
  }
}

void diff(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(2, 2);
  size_t context = number(o.get('U', "3"), record_limit);
  auto left = cmd.read(o.args[0]), right = cmd.read(o.args[1]);
  auto a = split(left), b = split(right);
  bool newline_a = left.ends_with('\n'), newline_b = right.ends_with('\n');
  string files = "Files " + o.args[0] + " and " + o.args[1];
  if (!o.has('a') && (left.find('\0') != npos || right.find('\0') != npos) && left != right) {
    cmd.code = 1;
    cmd.line("Binary files " + files.substr(6) + " differ");
    return;
  }
  auto keys = [&](Strings lines, bool newline) {
    for (auto& line : lines) {
      if (o.has('i')) line = lower(line);
      if (o.has('w') || o.has('b')) line = join(words(line), o.has('w') ? "" : " ");
    }
    if (!newline && !lines.empty()) lines.back() += '\n';
    return lines;
  };
  auto x = keys(a, newline_a), y = keys(b, newline_b);
  if (x == y) {
    if (o.has('s')) cmd.line(files + " are identical");
    return;
  }
  cmd.code = 1;
  if (o.has('q')) { cmd.line(files + " differ"); return; }
  size_t prefix = 0, suffix = 0;
  while (prefix < std::min(x.size(), y.size()) && x[prefix] == y[prefix]) ++prefix;
  while (suffix + prefix < std::min(x.size(), y.size()) &&
         x[x.size()-suffix-1] == y[y.size()-suffix-1]) ++suffix;

  // Reconstruct an LCS only for the changed middle. For very large diffs,
  // emit a single replacement instead of allocating a quadratic matrix.
  const size_t m = a.size() - prefix - suffix, n = b.size() - prefix - suffix;
  string edits(prefix, ' ');
  if (!m || !n || m > 4'000'000 / n) {
    edits.append(m, '-').append(n, '+');
  } else {
    std::vector<uint32_t> lengths((m + 1) * (n + 1));
    auto length = [&](size_t i, size_t j) -> uint32_t& { return lengths[i * (n + 1) + j]; };
    auto same = [&](size_t i, size_t j) { return x[prefix+i] == y[prefix+j]; };
    for (size_t i = m; i--;) {
      for (size_t j = n; j--;)
        length(i,j) = same(i,j) ? 1 + length(i+1,j+1) : std::max(length(i+1,j), length(i,j+1));
    }
    for (size_t i = 0, j = 0; i < m || j < n;) {
      if (i < m && j < n && same(i,j)) { edits += ' '; ++i; ++j; }
      else if (j == n || (i < m && length(i+1,j) >= length(i,j+1))) { edits += '-'; ++i; }
      else { edits += '+'; ++j; }
    }
  }
  edits.append(suffix, ' ');
  cmd.line("--- " + o.args[0]);
  cmd.line("+++ " + o.args[1]);
  auto range = [](size_t offset, size_t len) {
    return to_string(offset + (len != 0)) + (len == 1 ? "" : "," + to_string(len));
  };
  size_t old_pos = 0, new_pos = 0, cursor = 0;
  while (cursor < edits.size()) {
    size_t change = edits.find_first_not_of(' ', cursor);
    if (change == npos) break;
    size_t begin = change - std::min(context, change), end = change;
    while (end < edits.size()) {
      size_t next = edits.find_first_not_of(' ', end);
      if (next == npos || next - end > 2 * context) break;
      end = next + 1;
    }
    end = std::min(edits.size(), end + context);
    old_pos += begin - cursor;
    new_pos += begin - cursor;
    auto hunk = string_view(edits).substr(begin, end - begin);
    auto old_count = hunk.size() - std::count(hunk.begin(), hunk.end(), '+');
    auto new_count = hunk.size() - std::count(hunk.begin(), hunk.end(), '-');
    cmd.line("@@ -" + range(old_pos, old_count) + " +" + range(new_pos, new_count) + " @@");
    for (char kind : hunk) {
      cmd.out += kind;
      cmd.line(kind == '+' ? b[new_pos] : a[old_pos]);
      if ((kind == '+' && !newline_b && new_pos + 1 == b.size()) ||
          (kind != '+' && !newline_a && old_pos + 1 == a.size()))
        cmd.line("\\ No newline at end of file");
      old_pos += kind != '+';
      new_pos += kind != '-';
    }
    cursor = end;
  }
}

void strings(Command& cmd) {
  auto& o = cmd.opt;
  size_t min = positive(o.get('n', "4"));
  for (const auto& file : cmd.files()) {
    auto data = cmd.read(file);
    size_t start = 0;
    for (size_t i = 0; i <= data.size(); ++i) {
      if (data[i] == '\t' || (data[i] >= 32 && data[i] < 127)) continue;
      if (i - start >= min) {
        if (o.has('f')) cmd.print(file + ": ");
        if (o.has('o')) {
          std::ostringstream stream;
          stream << std::setw(7) << std::oct << start << ' ';
          cmd.print(stream.str());
        }
        cmd.line(string_view(data).substr(start, i - start));
      }
      start = i + 1;
    }
  }
}

void undump(Command& cmd, const string& data) {
  auto& o = cmd.opt;
  int high = -1;
  for (auto& line : split(data)) {
    if (!o.has('p')) {
      size_t colon = line.find(':');
      if (colon == npos) fail("expected a hex offset or use -p");
      size_t offset = number(line.substr(0, colon), byte_limit, 16);
      if (offset < cmd.out.size()) fail("out-of-order offsets");
      cmd.out.resize(offset, '\0');
      line.erase(0, colon + 1);
      size_t ascii = line.find("  ");
      if (ascii != npos) line.erase(ascii);
    }
    for (unsigned char c : line) {
      if (std::isspace(c)) continue;
      if (!std::isxdigit(c)) fail("invalid hexadecimal input");
      int digit = c <= '9' ? c - '0' : std::tolower(c) - 'a' + 10;
      if (high < 0) high = digit;
      else {
        if (cmd.out.size() == byte_limit) fail("output too large");
        cmd.out += char(16 * high + digit);
        high = -1;
      }
    }
  }
  if (high >= 0) fail("incomplete hexadecimal input");
}

void dump(Command& cmd) {
  auto& o = cmd.opt;
  bool xxd = cmd.name == "xxd", od = cmd.name == "od";
  bool canonical = cmd.name == "hd" || o.has('C');
  bool plain = xxd && o.has('p');
  string destination;
  if (xxd) {
    o.operands(0, 2);
    if (o.args.size() == 2) { destination = o.args.back(); o.args.pop_back(); }
  }
  auto data = cmd.all();
  if (xxd && o.has('r')) undump(cmd, data);
  else {
    size_t columns = xxd ? positive(o.get('c', plain ? "30" : "16"), 1024) : 16;
    size_t group = xxd ? number(o.get('g', "2"), 1024) : 0;
    size_t offset = std::min(data.size(), bytes(o.get(od ? 'j' : 's', "0")));
    char limit = xxd ? 'l' : od ? 'N' : 'n';
    size_t end = o.has(limit) ? std::min(data.size(), offset + bytes(o.get(limit))) : data.size();
    string address = od ? o.get('A', "o") : "x";
    if (address != "x" && address != "d" && address != "o" && address != "n")
      fail("invalid address radix");
    string format = o.get('t', o.has('b') ? "o1" : o.has('c') ? "c" :
        o.has('d') ? "u2" : o.has('x') ? "x2" : od || o.has('o') ? "o2" : "x2");
    if (!xxd && !canonical && format != "c" && format != "x1" && format != "x2" &&
        format != "o1" && format != "o2" && format != "u1" && format != "u2")
      fail("unsupported dump format");
    auto addr = [&](std::ostringstream& line, size_t i) {
      line << std::setfill('0') << (address == "x" ? std::hex : address == "o" ? std::oct : std::dec);
      if (address != "n") line << std::setw(canonical || xxd ? 8 : 7) << i;
    };
    for (size_t i = offset; i < end; i += columns) {
      size_t len = std::min(end - i, columns);
      std::ostringstream line;
      if (!plain) addr(line, i);
      line << std::hex << std::setfill('0');
      if (xxd && o.has('u')) line << std::uppercase;
      if (xxd && !plain) line << ": ";
      if (canonical) line << ' ';
      if (xxd || canonical) {
        for (size_t j = 0; j < (plain ? len : columns); ++j) {
          if (canonical || (!plain && j && group && j % group == 0)) line << ' ';
          if (canonical && j == 8) line << ' ';
          if (j < len) line << std::setw(2) << unsigned((unsigned char)data[i+j]);
          else line << "  ";
        }
        if (!plain) {
          line << (canonical ? "  |" : "  ");
          for (size_t j = 0; j < len; ++j) {
            unsigned char c = data[i+j];
            line << (c >= 32 && c < 127 ? char(c) : '.');
          }
          if (canonical) line << '|';
        }
      } else {
        bool pair = format.ends_with('2');
        for (size_t j = 0; j < len; j += pair ? 2 : 1) {
          unsigned v = (unsigned char)data[i+j];
          if (pair && j + 1 < len) v += (unsigned char)data[i+j+1] * 256;
          line << ' ';
          if (format == "c" && (v == 0 || v == '\n' || v == '\r' || v == '\t' || (v >= 32 && v < 127))) {
            string repr = !v ? "\\0" : v == '\n' ? "\\n" : v == '\r' ? "\\r" : v == '\t' ? "\\t" : string(1, char(v));
            line << std::setfill(' ') << std::setw(3) << repr;
          } else {
            bool hex = format[0] == 'x', decimal = format[0] == 'u';
            line << std::setfill('0') << (hex ? std::hex : decimal ? std::dec : std::oct)
                 << std::setw(hex ? (pair ? 4 : 2) : pair ? (decimal ? 5 : 6) : 3) << v;
          }
        }
      }
      cmd.line(line.str());
    }
    if (!xxd && address != "n") {
      std::ostringstream final;
      addr(final, end);
      cmd.line(final.str());
    }
  }
  if (!destination.empty()) { cmd.write(destination, cmd.out); cmd.out.clear(); }
}

void timestamp(Command& cmd) {
  auto& o = cmd.opt;
  o.operands(0, 1);
  bool relative = o.has('i') || o.has('s');
  string format = o.args.empty() ? (relative ? "%H:%M:%S" : "%b %d %H:%M:%S") : o.args[0];
  auto start = std::chrono::steady_clock::now();
  for (const auto& line : split(cmd.input)) {
    auto now = std::chrono::steady_clock::now();
    std::time_t time = relative ? std::chrono::duration_cast<std::chrono::seconds>(now - start).count()
                                : std::time(nullptr);
    if (o.has('i')) start = now;
    std::tm tm{};
    gmtime_r(&time, &tm);
    std::ostringstream stream;
    stream << std::put_time(&tm, format.c_str()) << ' ' << line;
    cmd.line(stream.str());
  }
}

void tsort(Command& cmd) {
  cmd.opt.operands(0, 1);
  auto tokens = words(cmd.all());
  if (tokens.size() % 2) fail("expected pairs of names");
  struct Vertex { size_t incoming = 0; Strings next; };
  std::map<string, Vertex> graph;
  for (size_t i = 0; i < tokens.size(); i += 2) {
    const auto& a = tokens[i];
    const auto& b = tokens[i+1];
    auto& v = graph[a];
    if (a == b) continue;
    v.next.push_back(b);
    ++graph[b].incoming;
  }
  Strings ready;
  for (const auto& [name, v] : graph) if (!v.incoming) ready.push_back(name);
  for (size_t i = 0; i < ready.size(); ++i) {
    cmd.line(ready[i]);
    for (const auto& name : graph.at(ready[i]).next)
      if (!--graph.at(name).incoming) ready.push_back(name);
  }
  if (ready.size() != graph.size()) fail("cycle detected");
}

struct AppletSpec {
  string_view name, flags, params, usage;
  void (*run)(Command&);
};

constexpr AppletSpec commands[] = {
  {"awk", "", "Fvef", "[-F SEP] [-v VAR=VALUE] PROGRAM [FILE...]", awk},
  {"cat", "AbEeTnstuv", "", "[-AbEeTnstuv] [FILE...]", cat},
  {"catv", "etv", "", "[-etv] [FILE...]", cat},
  {"cmp", "ls", "", "[-ls] FILE [FILE [SKIP1 [SKIP2]]]", cmp},
  {"comm", "123", "", "[-123] FILE FILE", comm},
  {"cut", "sn", "bcfd", "[-s] [-d SEP] (-b|-c|-f) LIST [FILE...]", cut},
  {"diff", "abiqsuw", "U", "[-abiqsuw] [-U LINES] FILE FILE", diff},
  {"dos2unix", "du", "", "[-du] [FILE...]", convert_eol},
  {"egrep", "EFHILRchilnoqrsvwxz", "ABCefm", "[-Hchilnoqrsvwx] PATTERN [FILE...]", grep},
  {"expand", "i", "t", "[-i] [-t TABSIZE] [FILE...]", layout},
  {"fgrep", "EFHILRchilnoqrsvwxz", "ABCefm", "[-Hchilnoqrsvwx] PATTERN [FILE...]", grep},
  {"fold", "bs", "w", "[-bs] [-w WIDTH] [FILE...]", layout},
  {"grep", "EFHILRchilnoqrsvwxz", "ABCefm", "[-EFHILRchilnoqrsvwxz] [-A N] [-B N] [-C N] [-m N] [-e PATTERN|-f FILE|PATTERN] [FILE...]", grep},
  {"hd", "Cv", "ns", "[-v] [-n LENGTH] [-s OFFSET] [FILE...]", dump},
  {"head", "qv", "nc", "[-qv] [-n LINES|-c BYTES] [FILE...]", head_tail},
  {"hexdump", "Cbcdovx", "ns", "[-Cbcdovx] [-n LENGTH] [-s OFFSET] [FILE...]", dump},
  {"less", "N", "", "[-N] [FILE...]", cat},
  {"more", "", "", "[FILE...]", cat},
  {"nl", "", "bisvw", "[-b STYLE] [-i STEP] [-s SEP] [-v START] [-w WIDTH] [FILE...]", cat},
  {"od", "bcdovx", "ANjt", "[-bcdovx] [-A RADIX] [-t TYPE] [-j SKIP] [-N LENGTH] [FILE...]", dump},
  {"paste", "s", "d", "[-s] [-d LIST] [FILE...]", paste},
  {"rev", "", "", "[FILE...]", reverse},
  {"sed", "Einr", "ef", "[-Einr] [-e SCRIPT|-f FILE|SCRIPT] [FILE...]", sed},
  {"shuf", "ez", "ino", "[-ez] [-i LO-HI] [-n COUNT] [-o OUT] [FILE|ITEM...]", shuf},
  {"sort", "bcfgnrsuz", "kot", "[-bcfgnrsuz] [-k KEY] [-o OUT] [-t SEP] [FILE...]", sort_lines},
  {"split", "d", "abl", "[-d] [-a LEN] [-b BYTES|-l LINES] [FILE [PREFIX]]", split_files},
  {"strings", "afo", "n", "[-afo] [-n MIN] [FILE...]", strings},
  {"tac", "", "", "[FILE...]", reverse},
  {"tail", "qv", "nc", "[-qv] [-n LINES|-c BYTES] [FILE...]", head_tail},
  {"tee", "ai", "", "[-ai] [FILE...]", tee},
  {"tr", "Ccds", "", "[-Ccds] SET1 [SET2]", tr},
  {"ts", "is", "", "[-is] [FORMAT]", timestamp},
  {"tsort", "", "", "[FILE]", tsort},
  {"unexpand", "a", "t", "[-a] [-t TABSIZE] [FILE...]", layout},
  {"uniq", "cdiuz", "fsw", "[-cdiuz] [-f FIELDS] [-s CHARS] [-w CHARS] [IN [OUT]]", uniq},
  {"unix2dos", "du", "", "[-du] [FILE...]", convert_eol},
  {"wc", "Lclmw", "", "[-Lclmw] [FILE...]", wc},
  {"xxd", "pru", "cgls", "[-pru] [-c COLS] [-g GROUP] [-l LEN] [-s OFFSET] [IN [OUT]]", dump},
};
}  // namespace

std::optional<TerminalReply> text_applets(const Strings& args, VFS& vfs,
                                          const string& cwd, const string& input) {
  if (args.empty()) return {};
  for (const auto& spec : commands) {
    if (spec.name != args[0]) continue;
    if (args.size() > 1 && args[1] == "--help")
      return TerminalReply{{"Usage: " + args[0] + " " + string(spec.usage) + "\n"}, {}};
    try {
      if (input.size() > byte_limit) fail("input too large");
      Command cmd{args[0], vfs, cwd, input, parse(args, spec.flags, spec.params), {}};
      spec.run(cmd);
      TerminalReply result;
      if (!cmd.out.empty()) result.output.push_back(std::move(cmd.out));
      result.code = cmd.code;
      return result;
    } catch (const std::exception& error) {
      return TerminalReply{{args[0] + ": " + error.what() + "\n"}, {}, false, 2};
    }
  }
  return {};
}
