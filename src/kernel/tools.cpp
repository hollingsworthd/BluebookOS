#include "kernel/tools.hpp"
#include "kernel/applets.hpp"
#include "kernel/generation.hpp"
#include "prompt/assemble.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <sstream>

// -------- base64 --------
static const char* b64alph = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string base64_encode(const ByteVec& data) {
  std::string out;
  for (size_t i = 0; i < data.size(); i += 3) {
    uint32_t b = (uint32_t)data[i] << 16;
    if (i + 1 < data.size()) b |= (uint32_t)data[i + 1] << 8;
    if (i + 2 < data.size()) b |= (uint32_t)data[i + 2];
    out.push_back(b64alph[(b >> 18) & 0x3F]);
    out.push_back(b64alph[(b >> 12) & 0x3F]);
    out.push_back(i + 1 < data.size() ? b64alph[(b >> 6) & 0x3F] : '=');
    out.push_back(i + 2 < data.size() ? b64alph[b & 0x3F] : '=');
  }
  return out;
}
ByteVec base64_decode(const std::string& s) {
  ByteVec out;
  uint32_t buf = 0; int bits = 0;
  for (char c : s) {
    if (c == '=') break;
    int v = -1;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    if (v < 0) continue;
    buf = (buf << 6) | v; bits += 6;
    if (bits >= 8) { bits -= 8; out.push_back((uint8_t)((buf >> bits) & 0xFF)); }
  }
  return out;
}

Tools::Tools(VFS& vfs, VcsOps& vcs, Persist& persist, LLMClient& llm,
             const Uni& uni, std::string cwd)
    : vfs_(vfs), cache_(vfs_), vcs_(vcs), persist_(persist), llm_(llm), uni_(uni), cwd_(std::move(cwd)),
      uni_hash_(sha256_hex(uni.raw)) {}

void Tools::clear_events() { events_.clear(); }

void Tools::event(const std::string& line) { events_.push_back(line); }

// resolve a possibly-relative path against cwd_
static std::string resolve_cwd(const std::string& cwd, const std::string& path) {
  if (path.empty()) return cwd;
  if (path[0] == '/') return normalize_path(path);
  std::string combined = (cwd == "/") ? ("/" + path) : (cwd + "/" + path);
  return normalize_path(combined);
}

// ---------- dispatch ----------

Result<json> Tools::dispatch(const ToolCall& call) try {
  Result<json> r;
  r.value = json::object();
  const std::string& name = call.name;
  const json& args = call.args;

  if (name == "fs_stat") return do_fs_stat(args);
  if (name == "fs_list") return do_fs_list(args);
  if (name == "fs_read") return do_fs_read(args);
  if (name == "fs_write") return do_fs_write(args);
  if (name == "fs_mkdir") return do_fs_mkdir(args);
  if (name == "fs_remove") return do_fs_remove(args);
  if (name == "fs_rename") return do_fs_rename(args);
  if (name == "fs_cd") return do_fs_cd(args);

  if (name == "vcs_status") return do_vcs_status(args);
  if (name == "vcs_add") return do_vcs_add(args);
  if (name == "vcs_commit") return do_vcs_commit(args);
  if (name == "vcs_log") return do_vcs_log(args);
  if (name == "vcs_checkout") return do_vcs_checkout(args);
  if (name == "vcs_diff") return do_vcs_diff(args);
  if (name == "vcs_branch") return do_vcs_branch(args);

  if (name == "kernel_info") return do_kernel_info(args);
  if (name == "kernel_exec") return do_kernel_exec(args);
  if (name == "kernel_generate") return do_kernel_generate(args);
  if (name == "cache_get") return do_cache_get(args);
  if (name == "cache_put") return do_cache_put(args);

  r.err = Err::Tool; r.msg = "unknown tool: " + name;
  return r;
} catch (const json::exception&) {
  return {Err::Tool, {}, "Invalid arguments for " + call.name};
}

// ---------- fs ----------

Result<json> Tools::do_fs_stat(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  auto s = vfs_.stat(path);
  if (!is_ok(s.err)) { r.err = s.err; r.msg = s.msg; return r; }
  r.value["id"] = (json::number_integer_t)s.value.id;
  r.value["parent"] = (json::number_integer_t)s.value.parent;
  r.value["kind"] = (s.value.kind == NodeKind::Dir) ? "dir" : "file";
  r.value["name"] = s.value.name;
  r.value["mode"] = s.value.mode;
  r.value["mtime"] = (json::number_integer_t)s.value.mtime;
  r.value["size"] = (json::number_integer_t)s.value.size;
  r.value["hash"] = hex_encode(s.value.content_hash);
  event("fs.stat " + path);
  return r;
}

Result<json> Tools::do_fs_list(const json& a) {
  Result<json> r; r.value = json::array();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  auto l = vfs_.list(path);
  if (!is_ok(l.err)) { r.err = l.err; r.msg = l.msg; return r; }
  for (const auto& d : l.value) {
    json e;
    e["name"] = d.name;
    e["kind"] = (d.kind == NodeKind::Dir) ? "dir" : "file";
    e["size"] = d.size;
    e["mtime"] = d.mtime;
    e["mode"] = d.mode;
    r.value.push_back(e);
  }
  event("fs.list " + path);
  return r;
}

Result<json> Tools::do_fs_read(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  auto rd = vfs_.read(path);
  if (!is_ok(rd.err)) { r.err = rd.err; r.msg = rd.msg; return r; }
  const ByteVec& data = rd.value;
  if (data.size() > 64 * 1024) {
    r.value["truncated"] = true;
    r.value["size"] = (json::number_integer_t)data.size();
    r.value["text"] = std::string(data.begin(), data.begin() + 64 * 1024);
    event("fs.read " + path + " (truncated)");
    return r;
  }
  std::string text(data.begin(), data.end());
  if (is_valid_utf8(text)) {
    r.value["text"] = text;
  } else {
    r.value["base64"] = base64_encode(data);
    r.value["media"] = "application/octet-stream";
  }
  event("fs.read " + path);
  return r;
}

Result<json> Tools::do_fs_write(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  if (path.starts_with("/bin/"))
    return {Err::Tool, {}, "Use kernel_generate to install a verified program"};
  bool mkdirs = a.value("mkdirs", false);
  ByteVec data;
  if (a.contains("base64")) data = base64_decode(a["base64"].get<std::string>());
  else if (a.contains("text")) {
    std::string t = a["text"].get<std::string>();
    data.assign(t.begin(), t.end());
  }
  Create create = Create::May;
  auto w = vfs_.write(path, data, create, mkdirs);
  if (!is_ok(w.err)) { r.err = w.err; r.msg = w.msg; return r; }
  r.value["id"] = (json::number_integer_t)w.value.id;
  r.value["hash"] = hex_encode(w.value.content_hash);
  event("fs.write " + path);
  return r;
}

Result<json> Tools::do_fs_mkdir(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  bool recursive = a.value("recursive", false);
  auto m = vfs_.mkdir(path, recursive);
  if (!is_ok(m.err)) { r.err = m.err; r.msg = m.msg; return r; }
  r.value["id"] = (json::number_integer_t)m.value.id;
  event("fs.mkdir " + path);
  return r;
}

Result<json> Tools::do_fs_remove(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  bool recursive = a.value("recursive", false);
  auto rm = vfs_.remove(path, recursive);
  if (!is_ok(rm.err)) { r.err = rm.err; r.msg = rm.msg; return r; }
  event("fs.remove " + path);
  return r;
}

Result<json> Tools::do_fs_rename(const json& a) {
  Result<json> r; r.value = json::object();
  std::string src = resolve_cwd(cwd_, a.value("src", ""));
  std::string dst = resolve_cwd(cwd_, a.value("dst", ""));
  if (dst.starts_with("/bin/") && !src.starts_with("/bin/"))
    return {Err::Tool, {}, "Use kernel_generate to install a verified program"};
  auto rn = vfs_.rename(src, dst);
  if (!is_ok(rn.err)) { r.err = rn.err; r.msg = rn.msg; return r; }
  event("fs.rename " + src + " -> " + dst);
  return r;
}

Result<json> Tools::do_fs_cd(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  auto s = vfs_.stat(path);
  if (!is_ok(s.err)) { r.err = s.err; r.msg = s.msg; return r; }
  if (s.value.kind != NodeKind::Dir) { r.err = Err::NotDir; r.msg = "not a dir"; return r; }
  cwd_ = path;
  r.value["cwd"] = cwd_;
  event("fs.cd " + cwd_);
  return r;
}

// ---------- vcs ----------

Result<json> Tools::do_vcs_status(const json& /*a*/) {
  Result<json> r; r.value = json::object();
  std::string out;
  vcs_.status(out);
  r.value["text"] = out;
  event("vcs.status");
  return r;
}

Result<json> Tools::do_vcs_add(const json& a) {
  Result<json> r; r.value = json::object();
  std::string path = resolve_cwd(cwd_, a.value("path", ""));
  auto e = vcs_.add(path);
  if (!is_ok(e)) { r.err = e; r.msg = "vcs add failed"; return r; }
  int staged = 0; // count not tracked precisely here
  r.value["staged"] = staged;
  event("vcs.add " + path);
  return r;
}

Result<json> Tools::do_vcs_commit(const json& a) {
  Result<json> r; r.value = json::object();
  std::string message = a.value("message", "commit");
  auto e = vcs_.commit(message);
  if (!is_ok(e)) { r.err = e; r.msg = "vcs commit failed"; return r; }
  r.value["id"] = vcs_.head_short();
  event("vcs.commit " + message);
  return r;
}

Result<json> Tools::do_vcs_log(const json& a) {
  Result<json> r; r.value = json::array();
  int limit = a.value("limit", 10);
  std::string out;
  vcs_.log(limit, out);
  r.value["text"] = out;
  event("vcs.log");
  return r;
}

Result<json> Tools::do_vcs_checkout(const json& a) {
  Result<json> r; r.value = json::object();
  std::string ref = a.value("ref", "");
  bool force = a.value("force", false);
  auto e = vcs_.checkout(ref, force);
  if (!is_ok(e)) { r.err = e; r.msg = "vcs checkout failed"; return r; }
  r.value["head"] = vcs_.head_short();
  event("vcs.checkout " + ref);
  return r;
}

Result<json> Tools::do_vcs_diff(const json& a) {
  Result<json> r; r.value = json::object();
  std::string ref = a.value("ref", "");
  std::string path = a.value("path", "");
  std::string out;
  vcs_.diff(ref, path, out);
  r.value["patch"] = out;
  event("vcs.diff");
  return r;
}

Result<json> Tools::do_vcs_branch(const json& a) {
  Result<json> r; r.value = json::object();
  std::string name = a.value("name", "");
  std::string out;
  vcs_.branch(name, out);
  r.value["text"] = out;
  event("vcs.branch");
  return r;
}

// ---------- kernel ----------

Result<json> Tools::do_kernel_info(const json& /*a*/) {
  Result<json> r; r.value = json::object();
  r.value["model"] = llm_.config().model;
  r.value["context_tokens"] = llm_.config().context_tokens;
  r.value["max_tokens"] = llm_.config().max_tokens;
  r.value["endpoint"] = llm_.config().base_url;
  r.value["cwd"] = cwd_;
  r.value["head"] = vcs_.head_short();
  r.value["epoch"] = (json::number_integer_t)vfs_.epoch();
  event("kernel.info");
  return r;
}

Result<json> Tools::do_kernel_exec(const json& a) {
  if (!a.is_object() || !a.contains("path") || !a["path"].is_string())
    return {Err::Tool, {}, "Expected a program name or /bin/name"};
  std::vector<std::string> argv;
  if (a.contains("argv")) {
    if (!a["argv"].is_array()) return {Err::Tool, {}, "Expected an argv array"};
    for (const auto& arg : a["argv"]) {
      if (!arg.is_string()) return {Err::Tool, {}, "Expected string arguments"};
      argv.push_back(arg.get<std::string>());
    }
  }
  return run_program(a["path"].get<std::string>(), argv);
}

Result<json> Tools::do_kernel_generate(const json& a) {
  Result<json> r; r.value = json::object();
  if (!a.is_object() || !a.contains("kind") || !a["kind"].is_string() ||
      !a.contains("name") || !a["name"].is_string() || (a.contains("spec") && !a["spec"].is_string()))
    return {Err::Tool, {}, "Expected string kind, name and spec"};
  std::string kind = a.value("kind", "");
  std::string name = a.value("name", "");
  std::string spec = a.value("spec", "");
  if (kind.empty() || name.empty()) { r.err = Err::Tool; r.msg = "kind+name required"; return r; }

  if (kind == "utility" || kind == "plugin" || kind == "script")
    return plugin(name, spec, nullptr, {}, kind == "script");
  if ((kind != "app" && kind != "icon" && kind != "wallpaper") || !valid_program_name(name))
    return {Err::Tool, {}, "Invalid artifact kind or name"};

  std::string key = sha256_hex(kind + "\n" + name + "\n" + spec + "\n" + uni_hash_);
  std::string cache_path = "/var/cache/" + key;
  {
    auto cres = cache_.get(key);
    if (cres.value.contains("hit") && cres.value["hit"].get<bool>()) {
      r.value["cached"] = true;
      r.value["path"] = cache_path;
      r.value["hash"] = key;
      event("cache.hit " + kind + "/" + name);
      return r;
    }
  }

  // one-shot LLM request (tools disabled)
  std::string prompt = "Generate a " + kind + " named \"" + name + "\".\nSpec:\n" + spec +
                       "\nReply with JSON only: { \"files\": { \"relpath\": \"content\" } }. "
                       "For images use base64 data URLs.";
  if (kind == "app")
    prompt += "\nProvide manifest.json and ui.json as JSON-encoded strings. Use a version 1 json-ui "
              "manifest with this name and entry ui.json, and a widgets array with typed, named "
              "elements (label, button, input, text or image, each with an id). No stubs or fake "
              "actions. If this cannot be implemented, return NEEDS_SPEC.";
  auto req = assemble(uni_, "Generate only the requested complete artifact.", {{"user", prompt}},
                      llm_.config().context_tokens - llm_.config().max_tokens - 512);
  if (req.messages.size() != 2) return {Err::ContextExceeded, {}, "Artifact request too long"};
  ChatResponse resp;
  generation::Preview preview(name, progress_);
  Err e = llm_.chat(req.messages, {}, kind == "app", false,
                    [&](const std::string& delta) { if (kind == "app") preview.feed(delta); }, {}, resp);
  if (!is_ok(e) || !resp.ok) { r.err = Err::Llm; r.msg = resp.error; return r; }
  if (const auto first = resp.text.find_first_not_of(" \n\r\t");
      first != resp.text.npos && resp.text.compare(first, 10, "NEEDS_SPEC") == 0)
    return {Err::Tool, {}, "Describe a supported artifact in more detail. Nothing installed."};

  json files;
  try { files = json::parse(resp.text); } catch (...) {
    r.err = Err::Llm; r.msg = "generate: model did not return JSON"; return r;
  }
  if (!files.is_object() || !files["files"].is_object() || files["files"].empty())
    return {Err::Llm, {}, "generate: no files"};
  if (kind == "app" && !generation::valid_app(name, files["files"]))
    return {Err::Tool, {}, "Incomplete or unsupported application. Nothing installed."};

  std::string dest;
  if (kind == "app") dest = "/apps/" + name;
  else if (kind == "icon") dest = "/usr/share/icons/" + name + ".png";
  else dest = "/usr/share/wallpapers/" + name + ".png";

  bool any_written = false;
  for (auto& [relpath, content] : files["files"].items()) {
    std::string fpath = kind == "app" ? dest + "/" + relpath : dest;
    std::string c = content.is_string() ? content.get<std::string>() : content.dump();
    ByteVec data(c.begin(), c.end());
    auto w = vfs_.write(fpath, data, Create::May, true);
    if (!is_ok(w.err)) { r.err = w.err; r.msg = w.msg; return r; }
    any_written = true;
  }
  if (!any_written) { r.err = Err::Tool; r.msg = "generate: no files written"; return r; }

  // write cache envelope
  json envelope;
  envelope["files"] = files["files"];
  const auto encoded = envelope.dump();
  auto w = vfs_.write(cache_path, ByteVec(encoded.begin(), encoded.end()),
                      Create::May, true);
  if (!is_ok(w.err)) { r.err = w.err; r.msg = w.msg; return r; }

  // vcs_add destination (no auto-commit)
  vcs_.add(dest);

  r.value["cached"] = false;
  r.value["path"] = dest;
  r.value["hash"] = key;
  event("generate " + kind + "/" + name);
  return r;
}

Result<json> Tools::do_cache_get(const json& a) {
  Result<json> r; r.value = json::object();
  std::string key = a.value("key", "");
  r = cache_.get(key);
  event("cache.get " + key);
  return r;
}

Result<json> Tools::do_cache_put(const json& a) {
  Result<json> r; r.value = json::object();
  std::string key = a.value("key", "");
  if (key.empty() || key == "." || key == ".." || key.find('/') != key.npos)
    return {Err::InvalidPath, {}, "Invalid cache key"};
  std::string path = a.value("path", "");
  r = cache_.put(key, path);
  event("cache.put " + key);
  return r;
}
