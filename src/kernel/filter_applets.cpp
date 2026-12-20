#include "kernel/applets.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>

namespace {
using std::string;
using std::string_view;
using Args = std::vector<string>;
constexpr auto npos = string_view::npos;
constexpr size_t max_bytes = 32 * 1024 * 1024;
constexpr size_t max_header = 64 * 1024;
constexpr size_t max_parts = 256;

[[noreturn]] void fail(const string& message) { throw std::runtime_error(message); }

TerminalReply output(string data) {
  TerminalReply reply;
  if (!data.empty()) reply.output.push_back(std::move(data));
  return reply;
}

void append(string& dest, string_view data) {
  if (dest.size() > max_bytes || data.size() > max_bytes - dest.size())
    fail("output exceeds 32 MiB");
  dest += data;
}

unsigned decimal(string_view text, unsigned max) {
  unsigned value = 0;
  if (text.empty()) fail("missing number");
  const auto end = text.data() + text.size();
  auto result = std::from_chars(text.data(), end, value);
  if (result.ec != std::errc{} || result.ptr != end || value > max)
    fail("invalid number: " + string(text));
  return value;
}

uint32_t ipv4(string_view address) {
  uint32_t bits = 0;
  for (int i = 0; i < 4; ++i) {
    size_t dot = address.find('.');
    if ((dot == npos) != (i == 3)) fail("expected a numeric IPv4 address");
    bits = (bits << 8) | decimal(address.substr(0, dot), 255);
    if (dot != npos) address.remove_prefix(dot + 1);
  }
  return bits;
}

string dotted(uint32_t bits) {
  string result;
  for (int shift = 24; shift >= 0; shift -= 8) {
    if (shift < 24) result += '.';
    result += std::to_string((bits >> shift) & 255);
  }
  return result;
}

TerminalReply ipcalc(const Args& args) {
  string flags;
  Args operands;
  bool options = true;
  for (size_t i = 1; i < args.size(); ++i) {
    const auto& arg = args[i];
    if (options && arg == "--") options = false;
    else if (options && arg.starts_with('-')) {
      if (arg == "--netmask") flags += 'm';
      else if (arg == "--broadcast") flags += 'b';
      else if (arg == "--network") flags += 'n';
      else if (arg == "--prefix") flags += 'p';
      else if (arg == "--silent") flags += 's';
      else flags += arg.substr(1);
    } else operands.push_back(arg);
  }
  auto has = [&](char flag) { return flags.find(flag) != npos; };
  try {
    if (flags.find_first_not_of("bmnps") != npos)
      fail("expected numeric IPv4 options -b, -m, -n, -p or -s");
    if (operands.empty() || operands.size() > 2) fail("expected ADDRESS[/PREFIX] [NETMASK]");
    const auto& first = operands[0];
    auto slash = first.find('/');
    uint32_t address = ipv4(first.substr(0, slash));
    unsigned prefix = address < 0x80000000u ? 8 : address < 0xc0000000u ? 16 : 24;
    if (slash != npos) {
      if (operands.size() != 1) fail("cannot combine prefix and netmask");
      prefix = decimal(first.substr(slash + 1), 32);
    }
    uint32_t mask = prefix ? UINT32_MAX << (32 - prefix) : 0;
    if (operands.size() == 2) {
      mask = ipv4(operands[1]);
      prefix = std::countl_one(mask);
      if (prefix != unsigned(std::popcount(mask))) fail("non-contiguous netmask");
    }
    if (flags.find_first_of("bmnp") == npos) flags += "bmnp";
    string out;
    if (has('m')) out += "NETMASK=" + dotted(mask) + "\n";
    if (has('b')) out += "BROADCAST=" + dotted(address | ~mask) + "\n";
    if (has('n')) out += "NETWORK=" + dotted(address & mask) + "\n";
    if (has('p')) out += "PREFIX=" + std::to_string(prefix) + "\n";
    return output(std::move(out));
  } catch (const std::runtime_error&) {
    if (!has('s')) throw;
    TerminalReply silent;
    silent.code = 1;
    return silent;
  }
}

string lower(string text) {
  for (char& c : text) c = char(std::tolower((unsigned char)c));
  return text;
}

string_view trim(string_view s) {
  auto start = s.find_first_not_of(" \t\r");
  if (start == npos) return {};
  return s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
}

bool printable(string_view s) {
  return !s.empty() && std::none_of(s.begin(), s.end(),
      [](unsigned char c) { return c < 32 || c == 127; });
}

// Never accept directories or path syntax from an attachment header.
void check_name(const string& name) {
  if (!printable(name) || name.size() > 255 || name == "." || name == ".." ||
      name.find_first_of("/\\") != npos || !is_valid_utf8(name)) fail("unsafe attachment name");
}

string quoted(const string& s) {
  string result = "\"";
  for (char c : s) {
    if (c == '"') result += '\\';
    result += c;
  }
  return result + '"';
}

string path(const string& cwd, const string& file) {
  if (file.empty() || file.find('\0') != npos) fail("invalid path");
  return normalize_path(is_absolute(file) ? file : cwd + "/" + file);
}

// Reuse the same byte-safe codec as the standalone base64 applet.
string base64(VFS& fs, const string& cwd, const string& data, bool decode) {
  auto reply = misc_applets(decode ? Args{"base64", "-d"} : Args{"base64", "-w76"}, fs, cwd, data);
  if (!reply || reply->code) fail("invalid or oversized base64 data");
  return reply->output.empty() ? string{} : std::move(reply->output.front());
}

TerminalReply makemime(const Args& args, VFS& fs, const string& cwd, const string& input) {
  string type = "application/octet-stream", charset, destination = "-", out;
  Args files;
  bool options = true;
  for (size_t i = 1; i < args.size(); ++i) {
    const auto& arg = args[i];
    if (options && arg == "--") { options = false; continue; }
    if (!options || arg.size() < 2 || arg[0] != '-') {
      files.push_back(arg);
      continue;
    }
    char flag = arg[1];
    if (string_view("ocaC").find(flag) == npos) fail("unknown option: " + arg);
    if (arg.size() == 2 && i + 1 == args.size()) fail("missing option value");
    auto value = arg.size() == 2 ? args[++i] : arg.substr(2);
    if (!printable(value) || value.size() > 4096) fail("invalid option value");
    if (flag == 'o') destination = value;
    else if (flag == 'c') type = value;
    else if (flag == 'C') charset = value;
    else {
      auto colon = value.find(':');
      auto key = lower(value.substr(0, colon));
      if (colon == npos || !colon || key.find_first_of(" \t") != npos ||
          key == "mime-version" || key.starts_with("content-")) fail("invalid extra header");
      append(out, value + "\r\n");
      if (out.size() > max_header - 256) fail("too many headers");
    }
  }
  if (type.find('/') == npos || type.starts_with('/') || type.ends_with('/') ||
      lower(type).starts_with("multipart/") || type.find_first_of(" ;\"\\") != npos ||
      charset.find_first_of(" ;\"\\") != npos) fail("invalid type or charset");
  if (files.empty()) files.push_back("-");
  if (files.size() > max_parts) fail("too many attachments");
  // Base64 bodies cannot contain the delimiter's '-' characters.
  const string boundary = "=_BluebookOS_mixed";
  append(out, "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=" + quoted(boundary) + "\r\n\r\n");
  bool used = false;
  for (const auto& file : files) {
    string name = file == "-" ? "stdin" : last_segment(file);
    check_name(name);
    string data;
    if (file == "-") {
      if (!used) data = input;
      used = true;
    } else {
      auto location = path(cwd, file);
      auto id = fs.resolve(location);
      if (is_ok(id.err) && fs.get_node(id.value).content.size() > max_bytes * 3 / 4)
        fail("attachment too large");
      auto read = fs.read(location);
      if (!is_ok(read.err)) fail(file + ": " + read.msg);
      data.assign(read.value.begin(), read.value.end());
    }
    append(out, "--" + boundary + "\r\nContent-Type: " + type);
    if (!charset.empty()) append(out, "; charset=" + quoted(charset));
    append(out, "; name=" + quoted(name) + "\r\nContent-Disposition: attachment; filename=" +
                quoted(name) + "\r\nContent-Transfer-Encoding: base64\r\n\r\n");
    string body = base64(fs, cwd, data, false);
    for (size_t i = 0; i < body.size();) {
      auto end = body.find('\n', i);
      append(out, string_view(body).substr(i, end - i));
      append(out, "\r\n");
      if (end == npos) break;
      i = end + 1;
    }
    if (body.empty()) append(out, "\r\n");
  }
  append(out, "--" + boundary + "--\r\n");
  if (destination == "-") return output(std::move(out));
  auto written = fs.write(path(cwd, destination), ByteVec(out.begin(), out.end()), Create::May, false);
  if (!is_ok(written.err)) fail(written.msg);
  return {};
}

string_view next_line(string_view& remaining) {
  auto end = remaining.find('\n');
  auto line = remaining.substr(0, end);
  remaining.remove_prefix(end == npos ? remaining.size() : end + 1);
  if (line.ends_with('\r')) line.remove_suffix(1);
  return line;
}

using Fields = std::map<string, string>;

Fields headers(string_view& message) {
  size_t initial = message.size();
  Fields fields;
  string key;
  while (!message.empty()) {
    auto line = next_line(message);
    if (initial - message.size() > max_header) fail("MIME headers too large");
    if (line.empty()) return fields;
    if (line.find('\0') != npos) fail("invalid MIME header");
    if (!key.empty() && (line[0] == ' ' || line[0] == '\t')) {
      fields[key] += ' ';
      fields[key] += trim(line);
      continue;
    }
    auto colon = line.find(':');
    if (!colon || colon == npos) fail("invalid MIME header");
    key = lower(string(line.substr(0, colon)));
    if (key.starts_with("content-") && fields.contains(key)) fail("duplicate MIME header");
    fields[key] = trim(line.substr(colon + 1));
  }
  fail("missing MIME header separator");
}

// MIME parameters may be quoted and may themselves contain semicolons.
string parameter(string_view header, string_view wanted) {
  size_t separator = header.find(';');
  if (separator == npos) return {};
  header.remove_prefix(separator + 1);
  while (!(header = trim(header)).empty()) {
    auto equals = header.find('=');
    if (!equals || equals == npos) fail("invalid MIME parameter");
    string key = lower(string(trim(header.substr(0, equals))));
    header = trim(header.substr(equals + 1));
    string value;
    if (header.starts_with('"')) {
      header.remove_prefix(1);
      while (!header.empty() && header.front() != '"') {
        if (header.front() == '\\' && header.size() > 1) {
          if ((key == "name" || key == "filename") && header[1] != '"') fail("unsafe attachment name");
          header.remove_prefix(1);
        }
        value += header.front();
        header.remove_prefix(1);
      }
      if (header.empty()) fail("unterminated MIME parameter");
      header = trim(header.substr(1));
      if (!header.empty() && !header.starts_with(';')) fail("invalid MIME parameter");
    } else {
      auto end = header.find(';');
      value = trim(header.substr(0, end));
      header.remove_prefix(end == npos ? header.size() : end);
    }
    if (key == wanted) return value;
    if (!header.empty()) header.remove_prefix(1);
  }
  return {};
}

string quoted_printable(string_view data) {
  string decoded;
  for (size_t i = 0; i < data.size();) {
    char c = data[i++];
    if (c != '=') decoded += c;
    else if (data.substr(i, 2) == "\r\n") i += 2;
    else if (data.substr(i, 1) == "\n") ++i;
    else {
      if (i + 2 > data.size()) fail("incomplete quoted-printable data");
      unsigned value = 0;
      auto end = data.data() + i + 2;
      auto result = std::from_chars(data.data() + i, end, value, 16);
      if (result.ptr != end || result.ec != std::errc{}) fail("invalid quoted-printable data");
      decoded += char(value);
      i += 2;
    }
  }
  return decoded;
}

struct Part { string name, content; };

struct Reader {
  VFS& fs;
  const string& cwd;
  std::vector<Part> parts;
  size_t count = 0;

  void parse(string_view message, int depth = 0) {
    if (depth > 8 || ++count > max_parts + 1) fail("too many MIME parts");
    auto fields = headers(message);
    const auto& type = fields["content-type"];
    auto encoding = lower(fields["content-transfer-encoding"]);
    if (lower(type).starts_with("multipart/")) {
      auto boundary = parameter(type, "boundary");
      if (!printable(boundary) || boundary.size() > 70) fail("invalid multipart boundary");
      auto delimiter = "--" + boundary, closing = delimiter + "--";
      size_t start = npos;
      auto rest = message;
      while (!rest.empty()) {
        size_t end = message.size() - rest.size();
        auto line = trim(next_line(rest));
        if (line != delimiter && line != closing) continue;
        if (start != npos) {
          auto section = message.substr(start, end - start);
          // The CRLF immediately before a boundary belongs to the delimiter.
          if (section.ends_with("\r\n")) section.remove_suffix(2);
          else if (section.ends_with('\n')) section.remove_suffix(1);
          parse(section, depth + 1);
        }
        if (line == closing) {
          if (start == npos) fail("empty multipart message");
          return;
        }
        start = message.size() - rest.size();
      }
      fail("missing final multipart boundary");
    }

    string name = parameter(fields["content-disposition"], "filename");
    if (name.empty()) name = parameter(type, "name");
    if (name.empty()) name = "part-" + std::to_string(parts.size() + 1);
    check_name(name);
    string content;
    if (encoding == "base64") content = base64(fs, cwd, string(message), true);
    else if (encoding == "quoted-printable") content = quoted_printable(message);
    else if (encoding.empty() || encoding == "binary" || encoding == "7bit" || encoding == "8bit")
      content = message;
    else fail("unsupported transfer encoding");
    parts.push_back({std::move(name), std::move(content)});
  }
};

TerminalReply reformime(const Args& args, VFS& fs, const string& cwd, const string& input) {
  Args filter;
  string prefix;
  if (args.size() >= 2 && args[1] == "-X") {
    if (args.size() == 2) fail("expected a filter");
    filter.assign(args.begin() + 2, args.end());
    // Never delegate message bytes to a shell, generated program, or a
    // recursive applet dispatcher. These commands have no file-writing mode.
    static const std::set<string> allowed{
      "cat", "catv", "cut", "egrep", "expand", "fgrep", "fold", "grep", "hd", "head",
      "hexdump", "nl", "od", "paste", "rev", "strings", "tac", "tail", "tr", "unexpand", "wc"
    };
    if (!allowed.contains(filter.front())) fail("expected a read-only text filter");
  } else if (args.size() == 3 && args[1] == "-x") prefix = args[2];
  else if (args.size() == 2 && args[1].starts_with("-x")) prefix = args[1].substr(2);
  else if (args.size() != 1) fail("expected -x [PREFIX] or -X FILTER [ARGS...]");

  Reader reader{fs, cwd, {}};
  reader.parse(input);
  if (!filter.empty()) {
    string out;
    for (const auto& part : reader.parts) {
      auto reply = text_applets(filter, fs, cwd, part.content);
      if (!reply) fail("unknown filter");
      if (reply->code) return TerminalReply::error("reformime: filter failed: " + filter.front(), reply->code);
      for (const auto& block : reply->output) append(out, block);
    }
    return output(std::move(out));
  }

  // Resolve all targets before the first write. A late invalid name,
  // duplicate or existing destination must not leave a partial extraction.
  if (prefix.size() > 4096 || !is_valid_utf8(prefix)) fail("invalid output prefix");
  for (const auto& segment : split_path(prefix))
    if (segment == "..") fail("unsafe output prefix");
  std::set<string> targets;
  for (auto& part : reader.parts) {
    part.name = path(cwd, prefix + part.name);
    if (fs.exists(part.name) || fs.is_synthetic(part.name) || !targets.insert(part.name).second)
      fail("destination exists: " + part.name);
    if (!is_ok(fs.resolve_dir(parent_path(part.name)).err)) fail("missing output directory");
  }
  for (const auto& part : reader.parts) {
    auto result = fs.write(part.name, ByteVec(part.content.begin(), part.content.end()), Create::Never, false);
    if (!is_ok(result.err)) fail(result.msg);
  }
  return {};
}
}  // namespace

std::optional<TerminalReply> filter_applets(const Args& args, VFS& fs, const string& cwd,
                                            const string& input) {
  if (args.empty()) return {};
  const auto& cmd = args.front();
  string usage;
  if (cmd == "ipcalc") usage = " [-bmnps] ADDRESS[/PREFIX] [NETMASK]";
  else if (cmd == "makemime") usage = " [-a HEADER] [-c TYPE] [-C CHARSET] [-o FILE] [FILE...]";
  else if (cmd == "reformime") usage = " [-x [PREFIX] | -X FILTER [ARGS...]]";
  else if (cmd != "pipe_progress") return {};
  if (args.size() == 2 && args[1] == "--help") return output("Usage: " + cmd + usage + "\n");
  try {
    if (input.size() > max_bytes) fail("input exceeds 32 MiB");
    if (cmd == "ipcalc") return ipcalc(args);
    if (cmd == "makemime") return makemime(args, fs, cwd, input);
    if (cmd == "reformime") return reformime(args, fs, cwd, input);
    if (args.size() != 1) fail("expected no arguments");
    auto reply = output(input);
    // The shell delivers one buffered block per pipeline stage.
    if (!input.empty()) reply.errors.emplace_back(".\n");
    return reply;
  } catch (const std::exception& error) {
    return TerminalReply::error(cmd + ": " + error.what(), 2);
  }
}
