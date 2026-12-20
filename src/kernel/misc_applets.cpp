#include "kernel/applets.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fnmatch.h>
#include <iomanip>
#include <map>
#include <regex.h>
#include <sstream>
#include <stdexcept>
#include <string_view>
#ifdef BLUEBOOKOS_WASM
#include <emscripten.h>
#else
#include <thread>
#endif

namespace {
using namespace std;
using Args = vector<string>;
constexpr size_t max_output = 8 * 1024 * 1024;
const auto boot = chrono::steady_clock::now();

[[noreturn]] void bad(const string& message) { throw invalid_argument(message); }

long long integer(const string& arg) {
  long long value;
  auto end = arg.data() + arg.size();
  auto r = from_chars(arg.data(), end, value);
  if (r.ec != errc{} || r.ptr != end) bad("expected integer: " + arg);
  return value;
}

double number(const string& arg) {
  if (arg.empty()) bad("expected number");
  char* end;
  double n = strtod(arg.c_str(), &end);
  if (end != arg.data()+arg.size() || end == arg.data() || !isfinite(n)) bad("invalid number: " + arg);
  return n;
}

string join(const Args& args, size_t from) {
  string text;
  for (size_t i = from; i < args.size(); ++i) {
    if (i != from) text.push_back(' ');
    text += args[i];
  }
  return text;
}


string escapes(string_view in, bool& stop, bool format_string = false) {
  string out;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] != '\\' || i+1 == in.size()) { out += in[i]; continue; }
    char c = in[++i];
    if (c == 'c') { stop = true; break; }
    constexpr string_view symbols = "abefnrtv\\";
    auto pos = symbols.find(c);
    if (pos != symbols.npos) out += "\a\b\033\f\n\r\t\v\\"[pos];
    else if (c == 'x' || (c >= '0' && c <= '7')) {
      const int base = c == 'x' ? 16 : 8;
      size_t j = i + (base == 16 || (c == '0' && i+1 < in.size() && in[i+1] >= '0' && in[i+1] <= '7'));
      unsigned n = 0;
      auto end = min(in.size(), j + (base == 16 ? 2 : 3));
      auto r = from_chars(in.data()+j, in.data()+end, n, base);
      if (r.ec != errc{}) bad("invalid escape");
      i = r.ptr - in.data() - 1;
      // An escaped percent is literal even in a printf format operand.
      if (format_string && char(n) == '%') out += '%';
      out += char(n);
    } else { out += '\\'; out += c; }
  }
  return out;
}

long long format_integer(const string& text) {
  if (text.empty()) return 0;
  if (text[0] == '\'' || text[0] == '"') return static_cast<unsigned char>(text[1]);
  char* end = nullptr;
  errno = 0;
  auto n = strtoll(text.c_str(), &end, 0);
  if (errno == ERANGE || end != text.data() + text.size()) bad("invalid integer: " + text);
  return n;
}

// Use an explicit grammar, never a user-supplied C format string. An argument
// such as "%d" stays data even when a %b conversion expands its escapes.
string format(const Args& args) {
  size_t next = args.at(1) == "--" ? 2 : 1;
  bool stop = false;
  string fmt = escapes(args.at(next++), stop, true);
  string out;
  auto argument = [&]() { return next < args.size() ? args[next++] : string(); };
  do {
    size_t before = next;
    for (size_t i = 0; i < fmt.size(); ++i) {
      if (out.size() > max_output) bad("output too large");
      if (fmt[i] != '%') { out += fmt[i]; continue; }
      if (++i < fmt.size() && fmt[i] == '%') { out += '%'; continue; }
      auto start = i;
      while (i < fmt.size() && string_view("-0+# ").find(fmt[i]) != string_view::npos) ++i;
      auto flags = string_view(fmt).substr(start, i - start);
      auto flag = [&](char c) { return flags.find(c) != string_view::npos; };
      auto digits = [&]() -> int {
        if (i < fmt.size() && fmt[i] == '*') {
          ++i;
          auto width = format_integer(argument());
          if (width < -4096 || width > 4096) bad("format width too large");
          return int(width);
        }
        int n = 0;
        while (i < fmt.size() && isdigit((unsigned char)fmt[i])) {
          n = n*10 + fmt[i++]-'0';
          if (n > 4096) bad("format width too large");
        }
        return n;
      };
      int width = digits(), precision = -1;
      const bool left = flag('-') || width < 0;
      width = abs(width);
      if (i < fmt.size() && fmt[i] == '.') { ++i; precision = digits(); }
      if (i == fmt.size()) bad("incomplete format");
      char type = fmt[i];
      auto value = argument();
      bool zero = flag('0') && !left;
      string prefix, body;
      if (type == 's' || type == 'b' || type == 'c') {
        zero = false;
        if (type == 'c') body.push_back(value[0]);
        else {
          bool cancel = false;
          body = type == 'b' ? escapes(value, cancel) : value;
          if (cancel) return out + body;
          if (precision >= 0 && body.size() > size_t(precision)) body.resize(precision);
        }
      } else if (string_view("diuoxX").find(type) != string_view::npos) {
        const bool sign = type == 'd' || type == 'i';
        auto n = format_integer(value);
        auto magnitude = static_cast<unsigned long long>(n);
        if (sign && n < 0) { prefix = "-"; magnitude = 0 - magnitude; }
        else if (sign) prefix = flag('+') ? "+" : flag(' ') ? " " : "";
        ostringstream part;
        if (type == 'x' || type == 'X') {
          part << hex;
          if (type == 'X') part << uppercase;
          if (flag('#') && magnitude) prefix = type == 'X' ? "0X" : "0x";
        } else if (type == 'o') part << oct;
        if (magnitude || precision != 0) part << magnitude;
        body = part.str();
        if (precision >= 0) {
          zero = false;
          if (size_t(precision) > body.size()) body.insert(0, precision - body.size(), '0');
        }
        if (flag('#') && type == 'o' && !body.starts_with('0')) body.insert(0, 1, '0');
      } else if (string_view("eEfFgG").find(type) != string_view::npos) {
        double n = value.empty() ? 0 : number(value);
        prefix = signbit(n) ? "-" : flag('+') ? "+" : flag(' ') ? " " : "";
        ostringstream part;
        if (isupper((unsigned char)type)) part << uppercase;
        if (flag('#')) part << showpoint;
        if (type == 'e' || type == 'E') part << scientific;
        if (type == 'f' || type == 'F') part << fixed;
        part << setprecision(precision < 0 ? 6 : precision) << abs(n);
        body = part.str();
      } else bad("unsupported format");
      const auto size = prefix.size() + body.size();
      const auto padding = size_t(width) > size ? size_t(width) - size : 0;
      if (!left && !zero) out.append(padding, ' ');
      out += prefix;
      if (zero) out.append(padding, '0');
      out += body;
      if (left) out.append(padding, ' ');
    }
    if (before == next || stop) break;
  } while (next < args.size());
  if (out.size() > max_output) bad("output too large");
  return out;
}

string coding(const string& input, unsigned bits, bool decode, size_t wrap) {
  const string_view alphabet = bits == 5 ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567" :
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  unsigned value = 0, count = 0;
  string out;
  if (input.size() > 32 * 1024 * 1024) bad("input too large");
  size_t padding = 0, symbols = 0;
  for (unsigned char c : input) {
    if (decode) {
      if (isspace(c)) continue;
      if (c == '=') { ++padding; continue; }
      auto index = alphabet.find(c);
      if (index == alphabet.npos || padding) bad("invalid input");
      ++symbols;
      value = value << bits | index;
      count += bits;
      if (count >= 8) { count -= 8; out += char(value >> count); }
    } else {
      value = value << 8 | c;
      count += 8;
      while (count >= bits) {
        count -= bits;
        out += alphabet[(value >> count) & (alphabet.size()-1)];
      }
    }
  }
  const unsigned block = bits == 5 ? 8 : 4;
  if (decode) {
    if (count >= bits || (value & ((1u << count)-1)) || padding >= block ||
        (padding && (symbols + padding) % block)) bad("invalid padding");
    return out;
  }
  if (count) out += alphabet[(value << (bits-count)) & (alphabet.size()-1)];
  while (out.size()%block) out += '=';
  if (!wrap) return out;
  string lines;
  for (size_t i = 0; i < out.size(); i += wrap) {
    lines.append(out, i, wrap);
    lines += '\n';
  }
  return lines;
}

string uuencode(const string& data, const string& name, bool mime) {
  if (mime) return "begin-base64 644 " + name + "\n" + coding(data, 6, false, 76) + "====\n";
  string out = "begin 644 " + name + "\n";
  auto encode = [](int n) { return char((n & 63) ? 32+(n & 63) : 96); };
  for (size_t start = 0; start < data.size(); start += 45) {
    size_t size = min<size_t>(45, data.size()-start);
    out += encode(size);
    for (size_t i = start; i < start+size; i += 3) {
      unsigned value = 0;
      for (size_t j = i; j < i+3; ++j) value = value << 8 | (j < data.size() ? (unsigned char)data[j] : 0);
      for (int n : {18,12,6,0}) out += encode(value >> n);
    }
    out += '\n';
  }
  return out + "\x60\nend\n";
}

string uudecode(const string& data, string& name) {
  istringstream in(data);
  string line, out;
  if (!getline(in,line)) bad("missing header");
  bool mime = line.starts_with("begin-base64 ");
  if (!mime && !line.starts_with("begin ")) bad("invalid header");
  auto pos = line.find(' ', line.find(' ')+1);
  if (pos == string::npos) bad("missing filename");
  name = last_segment(line.substr(pos+1));
  while (getline(in,line)) {
    if (line == (mime ? "====" : "end")) return mime ? coding(out,6,true,0) : out;
    if (mime) { out += line; continue; }
    if (line.empty()) continue;
    int left = (line[0]-32)&63;
    unsigned acc = 0, n = 0;
    for (size_t i = 1; left && i < line.size(); ++i) {
      acc = acc << 6 | ((line[i]-32)&63);
      n += 6;
      if (n >= 8) { n -= 8; out += char(acc >> n); --left; }
    }
    if (left) bad("incomplete line");
  }
  bad("missing end");
}


bool numeric(const string& text, long long& value) {
  auto end = text.data() + text.size();
  auto result = from_chars(text.data(), end, value);
  return result.ec == errc{} && result.ptr == end;
}

struct Expression {
  const Args& args;
  size_t pos = 1;

  static bool truth(const string& value) { return !value.empty() && value != "0"; }
  static int precedence(const string& op) {
    if (op == "|") return 1;
    if (op == "&") return 2;
    if (op == "<" || op == "<=" || op == "=" || op == "==" || op == "!=" || op == ">=" || op == ">") return 3;
    if (op == "+" || op == "-") return 4;
    if (op == "*" || op == "/" || op == "%") return 5;
    if (op == ":") return 6;
    return 0;
  }

  static string match(const string& text, const string& pattern) {
    regex_t regex{};
    if (pattern.size() > 4096 || regcomp(&regex, pattern.c_str(), 0)) bad("invalid pattern");
    regmatch_t groups[2]{};
    bool capture = regex.re_nsub != 0;
    int result = regexec(&regex, text.c_str(), 2, groups, 0);
    regfree(&regex);
    if (result && result != REG_NOMATCH) bad("match failed");
    if (result || groups[0].rm_so != 0) return capture ? "" : "0";
    if (!capture) return to_string(groups[0].rm_eo);
    return groups[1].rm_so < 0 ? "" : text.substr(groups[1].rm_so, groups[1].rm_eo - groups[1].rm_so);
  }

  static string binary(const string& lhs, const string& op, const string& rhs) {
    if (op == "|") return truth(lhs) ? lhs : truth(rhs) ? rhs : "0";
    if (op == "&") return truth(lhs) && truth(rhs) ? lhs : "0";
    if (op == ":") return match(lhs, rhs);
    long long a, b, n;
    bool numbers = numeric(lhs, a) && numeric(rhs, b);
    if (precedence(op) == 3) {
      auto order = numbers ? (a > b) - (a < b) : lhs.compare(rhs);
      return to_string(op == "!=" ? order != 0 : op == "<" ? order < 0 : op == "<=" ? order <= 0 :
                       op == ">" ? order > 0 : op == ">=" ? order >= 0 : order == 0);
    }
    if (!numbers) bad("expected integer operands");
    if (op == "/" || op == "%") {
      if (!b) bad("division by zero");
      if (a == LLONG_MIN && b == -1) bad("integer overflow");
      n = op == "/" ? a / b : a % b;
    } else {
      bool overflow = op == "+" ? __builtin_add_overflow(a, b, &n) :
                      op == "-" ? __builtin_sub_overflow(a, b, &n) : __builtin_mul_overflow(a, b, &n);
      if (overflow) bad("integer overflow");
    }
    return to_string(n);
  }

  string operand(int depth, bool evaluate) {
    if (depth > 64) bad("expression too deep");
    auto word = args.at(pos++);
    if (word == "+") return args.at(pos++);
    if (word == "(") {
      auto value = expression(1, depth + 1, evaluate);
      if (args.at(pos++) != ")") bad("missing closing parenthesis");
      return value;
    }
    if (word == ")") bad("unexpected closing parenthesis");
    if (word == "length") return to_string(operand(depth + 1, evaluate).size());
    if (word == "substr" || word == "index" || word == "match") {
      auto text = operand(depth + 1, evaluate);
      auto param = operand(depth + 1, evaluate);
      if (word == "substr") {
        auto count = operand(depth + 1, evaluate);
        if (!evaluate) return {};
        auto first = integer(param), length = integer(count);
        if (first <= 0 || uint64_t(first) > text.size() || length <= 0) return {};
        return text.substr(size_t(first - 1), min<uint64_t>(length, text.size()));
      }
      if (!evaluate) return {};
      if (word == "match") return match(text, param);
      return to_string(text.find_first_of(param) + 1);
    }
    return word;
  }

  string expression(int priority = 1, int depth = 0, bool evaluate = true) {
    string lhs = operand(depth, evaluate);
    while (pos < args.size() && precedence(args[pos]) >= priority) {
      const auto& op = args[pos++];
      bool skip = (op == "|" && truth(lhs)) || (op == "&" && !truth(lhs));
      auto rhs = expression(precedence(op) + 1, depth + 1, evaluate && !skip);
      if (evaluate) lhs = binary(lhs, op, rhs);
    }
    return lhs;
  }
};

struct Test {
  const Args& args;
  VFS& fs;
  const string& cwd;
  size_t end, i = 1;

  string path(const string& arg) const {
    return normalize_path(is_absolute(arg) ? arg : cwd + "/" + arg);
  }

  bool unary(const string& op, const string& arg) const {
    if (op == "-n") return !arg.empty();
    if (op == "-z") return arg.empty();
    if (op == "-L" || op == "-h" || op == "-b" || op == "-c" || op == "-p" || op == "-S") return false;
    if (op.size() != 2 || string_view("aedfsrwxugk").find(op[1]) == string_view::npos)
      bad("unknown test " + op);
    if (arg.empty()) return false;
    auto result = fs.stat(path(arg));
    if (!is_ok(result.err)) return false;
    const auto& node = result.value;
    if (op == "-f") return node.kind == NodeKind::File;
    if (op == "-d") return node.kind == NodeKind::Dir;
    if (op == "-s") return node.size > 0;
    if (op == "-r") return node.mode & 0400;
    if (op == "-w") return node.mode & 0200;
    if (op == "-x") return node.mode & 0100;
    if (op == "-u") return node.mode & 04000;
    if (op == "-g") return node.mode & 02000;
    if (op == "-k") return node.mode & 01000;
    return true;
  }

  bool binary(const string& lhs, const string& op, const string& rhs) const {
    if (op == "=" || op == "==" || op == "!=") {
      bool equal = args[0] == "[[" ? fnmatch(rhs.c_str(), lhs.c_str(), 0) == 0 : lhs == rhs;
      return equal != (op == "!=");
    }
    if (op == "<") return lhs < rhs;
    if (op == ">") return lhs > rhs;
    if (op == "-nt" || op == "-ot" || op == "-ef") {
      if (lhs.empty() || rhs.empty()) return false;
      auto a = fs.stat(path(lhs)), b = fs.stat(path(rhs));
      if (op == "-nt") return is_ok(a.err) && (!is_ok(b.err) || a.value.mtime > b.value.mtime);
      if (op == "-ot") return is_ok(b.err) && (!is_ok(a.err) || a.value.mtime < b.value.mtime);
      return is_ok(a.err) && is_ok(b.err) && path(lhs) == path(rhs);
    }
    auto a = integer(lhs), b = integer(rhs);
    if (op == "-lt") return a < b;
    if (op == "-gt") return a > b;
    if (op == "-le") return a <= b;
    if (op == "-ge") return a >= b;
    if (op == "-eq") return a == b;
    if (op == "-ne") return a != b;
    bad("invalid operator " + op);
  }

  bool primary(int depth) {
    if (depth > 64 || i == end) bad("invalid expression");
    const auto& lhs = args[i++];
    if (i == end) return !lhs.empty();
    if (lhs == "!") return !primary(depth + 1);
    if (lhs == "(") {
      bool value = expression(depth + 1);
      if (i == end || args[i++] != ")") bad("missing closing parenthesis");
      return value;
    }
    if (args[i] == "-a" || args[i] == "-o" || args[i] == ")") return !lhs.empty();
    if (lhs.size() == 2 && lhs[0] == '-' && !isdigit((unsigned char)lhs[1]) &&
        !(i + 1 < end && (args[i] == "=" || args[i] == "!=")))
      return unary(lhs, args[i++]);
    if (i + 1 >= end) bad("missing operand");
    const auto& op = args[i++];
    return binary(lhs, op, args[i++]);
  }

  bool expression(int depth) {
    bool group = primary(depth), result = false;
    while (i < end && args[i] != ")") {
      const auto& op = args[i++];
      if (op == "-o") { result |= group; group = primary(depth); }
      else if (op == "-a") group &= primary(depth);
      else bad("unexpected operand " + op);
    }
    return result || group;
  }

  bool run() {
    if (args[0] != "test") {
      if (args.back() != (args[0] == "[" ? "]" : "]]")) bad("missing closing bracket");
      --end;
    }
    if (i == end) return false;
    bool value = expression(0);
    if (i != end) bad("unexpected closing parenthesis");
    return value;
  }
};

double arithmetic(double a, const string& op, double b) {
  if (op == "+") return a+b;
  if (op == "-") return a-b;
  if (op == "*") return a*b;
  if ((op == "/" || op == "%") && b == 0) bad("division by zero");
  if (op == "/") return a/b;
  if (op == "%") return fmod(a,b);
  if (op == "^") return pow(a,b);
  bad("invalid operator");
}

string calendar(int year, int month) {
  if (year < 1 || year > 9999 || month < 1 || month > 12) bad("invalid date");
  chrono::year_month_day day{chrono::year(year), chrono::month(month), chrono::day{1}};
  auto start = chrono::sys_days(day);
  int weekday = chrono::weekday(start).c_encoding();
  ostringstream out;
  out << "    " << year << "-" << setw(2) << setfill('0') << month << "\nSu Mo Tu We Th Fr Sa\n"
      << string(weekday*3, ' ') << setfill(' ');
  for (unsigned i = 1; i <= unsigned((day.year()/day.month()/chrono::last).day()); ++i)
    out << setw(2) << i << (++weekday % 7 == 0 ? "\n" : " ");
  if (weekday % 7) out << '\n';
  return out.str();
}

constexpr pair<string_view, string_view> help[] = {
  {"[", "EXPRESSION ]"}, {"[[", "EXPRESSION ]]"}, {"arch", ""},
  {"base32", "[-d] [-w WIDTH] [FILE]"}, {"base64", "[-d] [-w WIDTH] [FILE]"},
  {"cal", "[[MONTH] YEAR]"}, {"clear", ""}, {"date", "[-u] [-d @SECONDS | -r FILE] [+FORMAT]"},
  {"dc", "[-e EXPRESSION]\nRead reverse Polish arithmetic. Use p to print."},
  {"echo", "[-neE] [ARG...]"}, {"env", "[-i] [-u NAME] [NAME=VALUE...]"},
  {"expr", "EXPRESSION\nUse arithmetic, comparisons, |, &, :, length, substr, index or match."},
  {"false", ""}, {"factor", "[INTEGER...]"}, {"groups", "[user]"}, {"hostid", ""},
  {"hostname", "[NAME]"}, {"id", "[-ugGn] [user]"}, {"length", "STRING"},
  {"logger", "[MESSAGE...]"}, {"logname", ""}, {"logread", ""},
  {"mountpoint", "[-q] DIR"}, {"nproc", ""}, {"printenv", "[NAME...]"},
  {"printf", "FORMAT [ARG...]"}, {"reset", ""}, {"seq", "[-w] [-s SEPARATOR] [FIRST [STEP]] LAST"},
  {"sleep", "DURATION... (s, m, h or d, up to 60 seconds total)"}, {"sync", ""},
  {"test", "EXPRESSION"}, {"true", ""}, {"tty", "[-s]"}, {"uname", "[-asnrvmo]"},
  {"ttysize", "[w | h]..."}, {"resize", ""},
  {"uptime", ""}, {"usleep", "MICROSECONDS"}, {"uudecode", "[-o FILE] [INPUT]"},
  {"uuencode", "[-m] [FILE] NAME"}, {"which", "[-a] NAME..."}, {"who", ""},
  {"whoami", ""}, {"yes", "[STRING...]"}
};

}  // namespace

std::optional<TerminalReply> misc_applets(const Args& a, VFS& fs, const string& cwd, const string& input) {
  if (a.empty()) return {};
  const string& cmd = a[0];
  auto path = [&](const string& p) {
    auto normalized = normalize_path(is_absolute(p) ? p : cwd+"/"+p);
    if (p.empty() || normalized.empty()) bad("invalid path");
    return normalized;
  };
  auto read = [&](const string& p) {
    if (p == "-") return input;
    auto r = fs.read(path(p));
    if (!is_ok(r.err)) bad(r.msg);
    return string(r.value.begin(), r.value.end());
  };
  auto write = [&](const string& p, const string& bytes) {
    if (fs.is_synthetic(path(p))) bad("read-only file");
    auto r = fs.write(path(p), ByteVec(bytes.begin(), bytes.end()), Create::May, false);
    if (!is_ok(r.err)) bad(r.msg);
  };
  TerminalReply result;
  ostringstream out;
  try {
    if (a.size() == 2 && a[1] == "--help") {
      for (auto [name, options] : help) if (name == cmd) {
        result.output = {"Usage: " + cmd + (options.empty() ? "" : " " + string(options)) + "\n"};
        return result;
      }
      return {};
    }
    if (cmd == "sync") {
      if (a.size() > 1) bad("expected no operands");
      return result;
    }
    if (cmd == "true") return result;
    if (cmd == "false") { result.code = 1; return result; }
    if (cmd == "clear" || cmd == "reset") { result.clear = true; return result; }
    if (cmd == "echo") {
      size_t i = 1;
      bool newline = true, decode = false;
      for (; i < a.size(); ++i) {
        if (a[i].size() < 2 || a[i][0] != '-' || a[i].find_first_not_of("neE",1) != string::npos) break;
        for (char c : a[i]) {
          if (c == 'n') newline = false;
          if (c == 'e' || c == 'E') decode = c == 'e';
        }
      }
      auto value = join(a,i);
      bool stop = false;
      out << (decode ? escapes(value, stop) : value);
      if (newline && !stop) out << '\n';
    } else if (cmd == "printf") out << format(a);
    else if (cmd == "length") {
      if (a.size() != 2) bad("expected one string");
      out << a[1].size() << '\n';
    }
    else if (cmd == "yes") {
      // Batch pipelines have finite buffers, even for infinite producers.
      string line = (a.size() > 1 ? join(a,1) : "y") + "\n";
      for (int i = 0; i < 4096 && out.tellp() < 65536; ++i) out << line;
    } else if (cmd == "date" || cmd == "cal") {
      time_t now = time(nullptr);
      tm utc{};
      gmtime_r(&now, &utc);
      if (cmd == "cal") {
        auto month = a.size() > 2 ? integer(a[1]) : utc.tm_mon+1;
        auto year = a.size() > 1 ? integer(a.back()) : utc.tm_year+1900;
        if (a.size() > 3 || year < 1 || year > 9999 || month < 1 || month > 12) bad("invalid date");
        if (a.size() == 2) for (int m = 1; m <= 12; ++m) out << calendar(year,m);
        else out << calendar(year,month);
      } else {
        string fmt = "%Y-%m-%dT%H:%M:%SZ";
        for (size_t i = 1; i < a.size(); ++i) {
          if (a[i] == "-u") continue;
          if (a[i].starts_with("+")) fmt = a[i].substr(1);
          else if (a[i] == "-d" && a.at(++i).starts_with("@")) now = integer(a[i].substr(1));
          else if (a[i] == "-r") {
            auto stat = fs.stat(path(a.at(++i)));
            if (!is_ok(stat.err)) bad(stat.msg);
            now = stat.value.mtime;
          } else bad("use -u, -r FILE, -d @SECONDS or +FORMAT");
        }
        if (!gmtime_r(&now, &utc)) bad("invalid date");
        if (fmt == "%s") out << now;
        else out << put_time(&utc, fmt.c_str());
        out << '\n';
      }
    } else if (cmd == "seq") {
      size_t i = 1;
      string sep = "\n";
      bool pad = false;
      while (i < a.size()) {
        if (a[i] == "-w") pad = true;
        else if (a[i] == "-s") sep = a.at(++i);
        else if (a[i] == "--") { ++i; break; }
        else break;
        ++i;
      }
      size_t count = a.size() - i;
      if (count < 1 || count > 3) bad("seq [-w] [-s SEPARATOR] [FIRST [STEP]] LAST");
      double first = count == 1 ? 1 : number(a[i]);
      double step = count == 3 ? number(a[i+1]) : 1;
      double last = number(a.back());
      if (step == 0) bad("zero increment");
      auto places = [](const string& s) {
        auto point = s.find('.');
        if (point == s.npos) return 0;
        return int(min<size_t>(15, min(s.size(), s.find_first_of("eE",point))-point-1));
      };
      auto precision = count > 1 ? places(a[i]) : 0;
      if (count == 3) precision = max(precision, places(a[i+1]));
      const auto span = (last - first) / step;
      if (span > 1'000'000) bad("output too large");
      if (span < 0) return result;
      size_t width = 0;
      if (pad) {
        for (double v : {first,last}) {
          ostringstream text;
          text << fixed << setprecision(precision) << v;
          width = max(width,text.str().size());
        }
      }
      out << fixed << setprecision(precision) << internal << setfill('0');
      for (size_t n = 0; n <= nextafter(span, INFINITY); ++n) {
        if (out.tellp() > streamoff(max_output)) bad("output too large");
        if (n) out << sep;
        out << setw(width) << first + step*n;
      }
      out << '\n';
    } else if (cmd == "factor") {
      istringstream in(a.size() > 1 ? join(a,1) : input);
      size_t budget = 2000000;
      for (string token; in >> token;) {
        long long n = integer(token);
        if (n < 0) bad("expected a nonnegative number");
        out << n << ':';
        for (long long d = 2; d <= n/d; d += d == 2 ? 1 : 2) {
          if (!budget--) bad("factorization limit reached");
          while (!(n % d)) { out << ' ' << d; n /= d; }
        }
        if (n > 1) out << ' ' << n;
        out << '\n';
        if (out.tellp() > streamoff(max_output)) bad("output too large");
      }
    } else if (cmd == "expr") {
      Expression parser{a};
      auto value = parser.expression();
      if (parser.pos != a.size()) bad("unexpected operand");
      result.code = !Expression::truth(value);
      out << value << '\n';
    } else if (cmd == "dc") {
      if (a.size() == 2 && a[1] == "-e") bad("expected expression");
      istringstream in(a.size() > 1 ? join(a,a[1] == "-e" ? 2 : 1) : input);
      vector<double> stack;
      auto pop = [&] {
        if (stack.empty()) bad("stack underflow");
        auto value = stack.back(); stack.pop_back(); return value;
      };
      for (string word; in >> word;) {
        if (word == "p" || word == "n") {
          if (stack.empty()) bad("stack underflow");
          if (word == "p") out << stack.back() << '\n';
          else out << pop();
        } else if (word == "d") {
          if (stack.empty()) bad("stack underflow");
          stack.push_back(stack.back());
        } else if (word == "r") {
          if (stack.size() < 2) bad("stack underflow");
          iter_swap(stack.end() - 1, stack.end() - 2);
        } else if (word == "c") stack.clear();
        else if (word.size() == 1 && word.find_first_of("+-*/%^") != string::npos) {
          double b = pop(), lhs = pop();
          auto value = arithmetic(lhs, word, b);
          if (!isfinite(value)) bad("arithmetic overflow");
          stack.push_back(value);
        } else stack.push_back(number(word));
        if (stack.size() > 1'000'000 || out.tellp() > streamoff(max_output)) bad("expression too large");
      }
    } else if (cmd == "test" || cmd == "[" || cmd == "[[") result.code = !Test{a,fs,cwd,a.size()}.run();
    else if (cmd == "base64" || cmd == "base32") {
      bool decode = false;
      size_t wrap = 76;
      string file = "-";
      bool selected = false, options = true;
      for (size_t i = 1; i < a.size(); ++i) {
        if (options && a[i] == "--") options = false;
        else if (options && (a[i] == "-d" || a[i] == "--decode")) decode = true;
        else if (options && a[i].starts_with("-w")) {
          const auto n = integer(a[i].size() == 2 ? a.at(++i) : a[i].substr(2));
          if (n < 0 || n > 1000000) bad("invalid line width");
          wrap = n;
        } else {
          if (selected || (options && a[i].size() > 1 && a[i].starts_with('-'))) bad("expected a single input file");
          file = a[i];
          selected = true;
        }
      }
      out << coding(read(file), cmd == "base32" ? 5 : 6, decode, wrap);
    } else if (cmd == "uuencode") {
      bool mime = a.at(1) == "-m";
      size_t i = mime ? 2 : 1;
      if (i >= a.size() || a.size() > i+2 || a.back().empty() ||
          a.back().find_first_of("\r\n") != string::npos) bad("uuencode [-m] [FILE] NAME");
      out << uuencode(a.size() > i+1 ? read(a[i]) : input, a.back(), mime);
    } else if (cmd == "uudecode") {
      bool option = a.size() > 1 && a[1] == "-o";
      if (a.size() > (option ? 4u : 2u) || (option && a.size() < 3)) bad("uudecode [-o FILE] [INPUT]");
      string name;
      auto bytes = uudecode(a.size() > (option ? 3 : 1) ? read(a.back()) : input, name);
      if (option) name = a.at(2);
      if (name == "-") out << bytes;
      else write(name,bytes);
    } else if (cmd == "sleep" || cmd == "usleep") {
      if (a.size() == 1 || (cmd == "usleep" && a.size() != 2)) bad("expected duration");
      double seconds = 0;
      for (size_t i = 1; i < a.size(); ++i) {
        auto value = a[i];
        double multiplier = cmd == "usleep" ? 1e-6 : 1;
        if (cmd == "sleep" && !value.empty() && string_view("smhd").find(value.back()) != string::npos) {
          multiplier = value.back() == 'd' ? 86400 : value.back() == 'h' ? 3600 : value.back() == 'm' ? 60 : 1;
          value.pop_back();
        }
        auto delay = number(value);
        seconds += delay * multiplier;
        if (delay < 0 || seconds > 60) bad("expected a delay up to 60 seconds");
      }
      if (seconds == 0) return result;
#ifdef BLUEBOOKOS_WASM
      emscripten_sleep(unsigned(ceil(seconds*1000)));
#else
      this_thread::sleep_for(chrono::duration<double>(seconds));
#endif
    } else if (cmd == "which") {
      if (a.size() == 1 || (a.size() == 2 && a[1] == "-a")) bad("expected a command name");
      for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == "-a") continue;
        string p = a[i].starts_with("/bin/") ? a[i] : "/bin/"+a[i];
        auto name = p.substr(5);
        auto id = fs.resolve(p);
        bool file = is_ok(id.err) && fs.get_node(id.value).kind == NodeKind::File;
        if (!name.empty() && name.find('/') == string::npos && (is_applet(name) || file)) out << p << '\n';
        else result.code = 1;
      }
    } else if (cmd == "env" || cmd == "printenv") {
      // Deliberately expose only the virtual session environment.
      map<string,string> vars = {{"HOME","/home/user"},{"PATH","/bin"},{"PWD",cwd},
                                     {"SHELL","/bin/sh"},{"TERM","xterm-256color"},{"USER","user"}};
      if (cmd == "env" || a.size() == 1) {
        for (size_t i = 1; i < a.size(); ++i) {
          if (a[i] == "-i" || a[i] == "-") vars.clear();
          else if (a[i] == "-u") vars.erase(a.at(++i));
          else if (auto pos = a[i].find('='); pos != string::npos && pos)
            vars[a[i].substr(0,pos)] = a[i].substr(pos+1);
          else bad("expected NAME=VALUE");
        }
        for (auto& [k,v] : vars) out << k << '=' << v << '\n';
      }
      else for (size_t i = 1; i < a.size(); ++i) {
        if (auto it = vars.find(a[i]); it != vars.end()) out << it->second << '\n';
        else result.code = 1;
      }
    } else if (cmd == "uname" || cmd == "arch") {
#if defined(__wasm__)
      const string arch = "wasm32";
#elif defined(__aarch64__)
      const string arch = "aarch64";
#elif defined(__x86_64__)
      const string arch = "x86_64";
#else
      const string arch = "native";
#endif
      if (cmd == "arch" && a.size() != 1) bad("expected no operands");
      for (size_t i = 1; i < a.size(); ++i)
        if (a[i].size() < 2 || a[i][0] != '-' || a[i].find_first_not_of("asnrvmo",1) != string::npos)
          bad("uname [-asnrvmo]");
      string flags = cmd == "arch" ? "m" : a.size() == 1 ? "s" : join(a,1);
      string hostname;
      if (flags.find_first_of("an") != string::npos) {
        hostname = read("/etc/hostname");
        if (hostname.ends_with('\n')) hostname.pop_back();
      }
      Args fields;
      for (auto& [flag, text] : vector<pair<char,string>>{{'s',"BluebookOS"},{'n',hostname},
            {'r',"0.1.0"},{'v',"C++20"},{'m',arch},{'o',"BluebookOS"}})
        if (flags.find(flag) != string::npos || flags.find('a') != string::npos) fields.push_back(text);
      if (fields.empty()) bad("uname [-asnrvmo]");
      out << join(fields,0) << '\n';
    } else if (cmd == "hostname" || cmd == "hostid") {
      if (cmd == "hostid") out << sha256_hex(read("/etc/hostname")).substr(0,8) << '\n';
      else if (a.size() == 1) out << read("/etc/hostname");
      else if (a.size() == 2 && !a[1].empty() && !a[1].starts_with('-') &&
               a[1].find_first_of(" \t\r\n") == string::npos) write("/etc/hostname",a[1]+"\n");
      else bad("hostname [NAME]");
    } else if (cmd == "logread") out << read("/var/log/kernel.log");
    else if (cmd == "logger") write("/var/log/kernel.log", read("/var/log/kernel.log") +
            now_iso8601() + " " + (a.size() == 1 ? input : join(a,1)) + "\n");
    else if (cmd == "mountpoint") {
      auto target = path(a.at(a.size() > 1 && a[1] == "-q" ? 2 : 1));
      const bool root = target == "/" || (target == "/proc" && fs.exists(target));
      result.code = !root;
      if (a[1] != "-q") out << a[1] << (root ? " is a mountpoint\n" : " is not a mountpoint\n");
    } else if (cmd == "id" || cmd == "groups") {
      bool names = false, field = false;
      size_t i = 1;
      while (cmd == "id" && i < a.size() && a[i].starts_with('-')) {
        auto& flag = a[i++];
        if (flag.size() < 2 || flag.find_first_not_of("ugGn",1) != string::npos) bad("id [-ugGn] [user]");
        names |= flag.find('n') != string::npos;
        field |= flag.find_first_of("ugG") != string::npos;
      }
      if (i < a.size() && (i+1 != a.size() || (a[i] != "user" && a[i] != "1000"))) bad("unknown user");
      if (cmd == "groups") out << "user\n";
      else if (field) out << (names ? "user\n" : "1000\n");
      else if (names) bad("-n requires -u, -g or -G");
      else out << "uid=1000(user) gid=1000(user) groups=1000(user)\n";
    } else if (cmd == "whoami" || cmd == "logname") out << "user\n";
    else if (cmd == "who") out << "user\tBluebookOS\n";
    else if (cmd == "ttysize") {
      if (a.size() == 1) out << terminal_size.cols << ' ' << terminal_size.rows;
      for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] != "w" && a[i] != "h") bad("expected w or h");
        if (i > 1) out << ' ';
        out << (a[i] == "w" ? terminal_size.cols : terminal_size.rows);
      }
      out << '\n';
    } else if (cmd == "resize") {
      if (a.size() != 1) bad("expected no operands");
      out << "COLUMNS=" << terminal_size.cols << "; LINES=" << terminal_size.rows
          << "; export COLUMNS LINES;\n";
    } else if (cmd == "tty") {
      if (a.size() == 1) out << "BluebookOS\n";
      else if (a.size() != 2 || a[1] != "-s") bad("expected -s");
    }
    else if (cmd == "uptime") out << "up " << chrono::duration_cast<chrono::seconds>(chrono::steady_clock::now()-boot).count() << " seconds\n";
    else if (cmd == "nproc") {
#ifdef BLUEBOOKOS_WASM
      out << "1\n";
#else
      out << max(1u, thread::hardware_concurrency()) << '\n';
#endif
    } else return {};
    auto text = std::move(out).str();
    if (!text.empty()) result.output.push_back(std::move(text));
  } catch (const out_of_range&) {
    result = {{cmd + ": missing operand"}, {}, false, 2};
  } catch (const invalid_argument& error) {
    result = {{cmd + ": " + error.what()}, {}, false, 2};
  }
  return result;
}
