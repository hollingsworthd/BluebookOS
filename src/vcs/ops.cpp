#include "vcs/ops.hpp"
#include "core/hash.hpp"
#include "core/time.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>

VcsOps::VcsOps(VFS& vfs, ObjectStore& objects, Index& index, Refs& refs)
    : vfs_(vfs), objects_(objects), index_(index), refs_(refs) {}

std::string VcsOps::head_hash_hex() const {
  Hash h;
  if (refs_.get("HEAD", h) == Err::Ok) return hex_encode(h);
  return std::string(40, '0');
}

std::string VcsOps::head_short() const {
  std::string h = head_hash_hex();
  return h.size() >= 8 ? h.substr(0, 8) : h;
}

bool VcsOps::should_skip(NodeId dir_id, const Node& child) const {
  const Node& parent = vfs_.get_node(dir_id);
  if (dir_id == 1 && child.name == "proc") return true;
  if (parent.name == "var" && child.name == "log") return true;
  return false;
}

Hash VcsOps::snapshot_tree(NodeId dir_id) const {
  auto cit = vfs_.children().find(dir_id);
  std::vector<NodeId> kids;
  if (cit != vfs_.children().end()) kids = cit->second;
  std::sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) {
    return vfs_.get_node(a).name < vfs_.get_node(b).name;
  });
  Tree tree;
  for (NodeId cid : kids) {
    const Node& child = vfs_.get_node(cid);
    if (should_skip(dir_id, child)) continue;
    TreeEntry e;
    e.name = child.name;
    e.kind = child.kind;
    e.mode = child.mode;
    if (child.kind == NodeKind::File) {
      Hash bh;
      objects_.write(ObjType::Blob, child.content, bh);
      e.hash = bh;
    } else {
      e.hash = snapshot_tree(cid);
    }
    tree.entries.push_back(e);
  }
  Hash th;
  objects_.write(ObjType::Tree, encode_tree(tree), th);
  return th;
}

Err VcsOps::resolve_ref(const std::string& ref, Hash& out) const {
  // ref can be a ref name ("HEAD", "refs/heads/main", "main") or a hex id.
  if (refs_.get(ref, out) == Err::Ok) return Err::Ok;
  std::string tried = ref;
  if (ref == "main" || ref == "master") {
    if (refs_.get("refs/heads/" + ref, out) == Err::Ok) return Err::Ok;
  }
  // short/full hex
  if (ref.size() == 64) {
    out = hex_to_hash(ref);
    return Err::Ok;
  }
  // short id: try to find an object whose hex starts with ref
  (void)tried;
  return Err::NotFound;
}

Err VcsOps::get_commit(const Hash& id, Commit& out) const {
  ObjType t; ByteVec payload;
  Err e = objects_.read(id, t, payload);
  if (!is_ok(e)) return e;
  if (t != ObjType::Commit) return Err::NotFound;
  out = decode_commit(payload);
  return Err::Ok;
}

Err VcsOps::get_tree(const Hash& id, Tree& out) const {
  ObjType t; ByteVec payload;
  Err e = objects_.read(id, t, payload);
  if (!is_ok(e)) return e;
  if (t != ObjType::Tree) return Err::NotFound;
  out = decode_tree(payload);
  return Err::Ok;
}

Err VcsOps::init() {
  Hash head;
  if (refs_.exists("HEAD") && refs_.get("HEAD", head) == Err::Ok) {
    return Err::Ok;  // already initialized
  }
  Hash tree = snapshot_tree(1);
  Commit c;
  c.tree = tree;
  c.parent.fill(0);
  c.message = "boot";
  c.author = "user";
  c.time = now_unix_seconds();
  Hash cid;
  objects_.write(ObjType::Commit, encode_commit(c), cid);
  refs_.set("HEAD", cid);
  refs_.set("refs/heads/main", cid);
  index_.clear();
  return Err::Ok;
}

Err VcsOps::add(const std::string& path) {
  auto id_r = vfs_.resolve(path);
  if (!is_ok(id_r.err)) return id_r.err;
  NodeId id = id_r.value;
  const Node& n = vfs_.get_node(id);
  if (n.kind == NodeKind::File) {
    Hash bh;
    objects_.write(ObjType::Blob, n.content, bh);
    return index_.add(path, bh, n.mode);
  }
  // directory: recurse
  auto cit = vfs_.children().find(id);
  if (cit != vfs_.children().end()) {
    for (NodeId cid : cit->second) {
      const Node& child = vfs_.get_node(cid);
      std::string cpath = path == "/" ? "/" + child.name : path + "/" + child.name;
      if (child.kind == NodeKind::File) {
        Hash bh;
        objects_.write(ObjType::Blob, child.content, bh);
        index_.add(cpath, bh, child.mode);
      } else {
        add(cpath);
      }
    }
  }
  return Err::Ok;
}

Err VcsOps::commit(const std::string& message) {
  Hash tree = snapshot_tree(1);
  Hash parent;
  bool have_parent = (refs_.get("HEAD", parent) == Err::Ok);
  Commit c;
  c.tree = tree;
  if (have_parent) c.parent = parent;
  else c.parent.fill(0);
  c.message = message.empty() ? "commit" : message;
  c.author = "user";
  c.time = now_unix_seconds();
  Hash cid;
  Err e = objects_.write(ObjType::Commit, encode_commit(c), cid);
  if (!is_ok(e)) return e;
  refs_.set("HEAD", cid);
  refs_.set("refs/heads/main", cid);
  index_.clear();
  return Err::Ok;
}

Err VcsOps::status(std::string& out) {
  std::ostringstream os;
  Hash head;
  std::string branch = "main";
  if (refs_.get("HEAD", head) == Err::Ok) {
    // determine branch name pointing at head
    Hash main_h;
    if (refs_.get("refs/heads/main", main_h) == Err::Ok && main_h == head) branch = "main";
  }
  os << "On branch " << branch << "\n";
  if (head_hash_hex() != std::string(40, '0')) {
    os << "HEAD " << head_short() << "\n";
  }
  // compare working tree vs HEAD tree
  Hash head_tree;
  bool have_head = false;
  if (refs_.get("HEAD", head) == Err::Ok) {
    Commit c;
    if (is_ok(get_commit(head, c))) { head_tree = c.tree; have_head = true; }
  }
  Hash current = snapshot_tree(1);
  if (have_head && head_tree == current) {
    os << "working tree clean\n";
  } else {
    os << "working tree dirty (HEAD tree=" << hex_encode(head_tree)
       << " current=" << hex_encode(current) << ")\n";
  }
  out = os.str();
  return Err::Ok;
}

bool VcsOps::is_dirty() const {
  Hash head;
  if (refs_.get("HEAD", head) != Err::Ok) return true;
  Commit c;
  if (!is_ok(get_commit(head, c))) return true;
  Hash current = snapshot_tree(1);
  return current != c.tree;
}

Err VcsOps::checkout(const std::string& ref, bool force) {
  if (!force && is_dirty()) return Err::Busy;
  Hash commit_id;
  if (resolve_ref(ref, commit_id) != Err::Ok) return Err::NotFound;
  Commit c;
  if (get_commit(commit_id, c) != Err::Ok) return Err::NotFound;
  Tree root_tree;
  if (get_tree(c.tree, root_tree) != Err::Ok) return Err::NotFound;
  // Preserve the working tree if any nested object cannot be restored.
  VFS restored;
  restored.restore_epoch(vfs_.epoch());
  Err e = apply_tree(restored, "/", root_tree);
  if (!is_ok(e)) return e;
  vfs_ = std::move(restored);
  refs_.set("HEAD", commit_id);
  refs_.set("refs/heads/main", commit_id);
  index_.clear();
  return Err::Ok;
}

Err VcsOps::apply_tree(VFS& target, const std::string& base, const Tree& tree) {
  for (const auto& e : tree.entries) {
    std::string path = (base == "/") ? ("/" + e.name) : (base + "/" + e.name);
    if (e.kind == NodeKind::File) {
      ObjType type;
      ByteVec payload;
      Err err = objects_.read(e.hash, type, payload);
      if (!is_ok(err)) return err;
      if (type != ObjType::Blob) return Err::Io;
      auto r = target.write(path, payload, Create::May, true);
      if (!is_ok(r.err)) return r.err;
    } else {
      auto r = target.mkdir(path, true);
      if (!is_ok(r.err)) return r.err;
      Tree subtree;
      Err err = get_tree(e.hash, subtree);
      if (!is_ok(err)) return err;
      err = apply_tree(target, path, subtree);
      if (!is_ok(err)) return err;
    }
  }
  return Err::Ok;
}

Err VcsOps::log(int limit, std::string& out) {
  std::ostringstream os;
  Hash head;
  if (refs_.get("HEAD", head) != Err::Ok) { out = "no commits yet\n"; return Err::Ok; }
  Hash cur = head;
  int count = 0;
  while (count < limit) {
    Commit c;
    if (get_commit(cur, c) != Err::Ok) break;
    os << hex_encode(cur).substr(0, 8) << " ";
    bool zero = true;
    for (uint8_t b : c.parent) if (b != 0) { zero = false; break; }
    os << (zero ? "-" : hex_encode(c.parent).substr(0, 8)) << " ";
    os << c.time << " " << c.author << " " << c.message << "\n";
    if (zero) break;
    cur = c.parent;
    count++;
  }
  out = os.str();
  return Err::Ok;
}

Err VcsOps::diff(const std::string& ref, const std::string& path, std::string& out) {
  std::ostringstream os;
  // Left tree: HEAD (or ref). Right tree: working tree.
  Hash left_head;
  if (resolve_ref(ref.empty() ? "HEAD" : ref, left_head) != Err::Ok) { out = "no HEAD\n"; return Err::Ok; }
  Commit left_c;
  if (get_commit(left_head, left_c) != Err::Ok) { out = "no commit\n"; return Err::Ok; }
  Tree left_tree;
  if (get_tree(left_c.tree, left_tree) != Err::Ok) { out = "no tree\n"; return Err::Ok; }

  // Collect left file paths -> hash
  std::map<std::string, Hash> left_files;
  std::function<void(const Tree&, std::string)> walk = [&](const Tree& t, std::string prefix) {
    for (const auto& e : t.entries) {
      std::string p = (prefix == "/") ? ("/" + e.name) : (prefix + "/" + e.name);
      if (e.kind == NodeKind::File) left_files[p] = e.hash;
      else {
        Tree st;
        if (get_tree(e.hash, st) == Err::Ok) walk(st, p);
      }
    }
  };
  walk(left_tree, "/");

  // Right (working tree) files
  std::map<std::string, const Node*> right_files;
  std::function<void(NodeId, std::string)> walk_vfs = [&](NodeId dir_id, std::string prefix) {
    auto cit = vfs_.children().find(dir_id);
    if (cit == vfs_.children().end()) return;
    for (NodeId cid : cit->second) {
      const Node& n = vfs_.get_node(cid);
      if (should_skip(dir_id, n)) continue;
      std::string p = (prefix == "/") ? ("/" + n.name) : (prefix + "/" + n.name);
      if (n.kind == NodeKind::File) right_files[p] = &n;
      else walk_vfs(cid, p);
    }
  };
  walk_vfs(1, "/");

  std::set<std::string> all;
  for (auto& kv : left_files) all.insert(kv.first);
  for (auto& kv : right_files) all.insert(kv.first);

  bool any = false;
  for (const auto& p : all) {
    if (path != "" && p != path) continue;
    auto lit = left_files.find(p);
    auto rit = right_files.find(p);
    if (lit == left_files.end()) {
      os << "+++ " << p << " (new)\n"; any = true;
    } else if (rit == right_files.end()) {
      os << "--- " << p << " (deleted)\n"; any = true;
    } else if (lit->second != object_id(ObjType::Blob, rit->second->content)) {
      os << "~~~ " << p << " (modified)\n";
      ObjType type;
      ByteVec old;
      Err err = objects_.read(lit->second, type, old);
      if (!is_ok(err)) return err;
      if (type != ObjType::Blob) return Err::Io;
      const ByteVec& current = rit->second->content;
      std::string lc(old.begin(), old.end());
      std::string rc(current.begin(), current.end());
      if (lc.find('\0') != std::string::npos || rc.find('\0') != std::string::npos ||
          !is_valid_utf8(lc) || !is_valid_utf8(rc)) {
        os << "Binary files differ\n";
      } else {
        // simple line diff
        os << "@@ " << p << " @@\n";
        // show right content lines prefixed with +, left with -
        auto lines = [](const std::string& s) {
          std::vector<std::string> out; std::string cur;
          for (char c : s) { if (c == '\n') { out.push_back(cur); cur.clear(); } else cur.push_back(c); }
          if (!cur.empty()) out.push_back(cur);
          return out;
        };
        auto ll = lines(lc), rl = lines(rc);
        size_t n = std::max(ll.size(), rl.size());
        for (size_t i = 0; i < n; ++i) {
          if (i < ll.size() && i < rl.size() && ll[i] == rl[i]) continue;
          if (i < ll.size()) os << "- " << ll[i] << "\n";
          if (i < rl.size()) os << "+ " << rl[i] << "\n";
        }
      }
      any = true;
    }
  }
  if (!any) os << "no changes\n";
  out = os.str();
  return Err::Ok;
}

Err VcsOps::branch(const std::string& name, std::string& out) {
  std::ostringstream os;
  if (name.empty()) {
    // list branches
    auto st = refs_.db().prepare("SELECT name FROM refs WHERE name LIKE 'refs/heads/%' ORDER BY name;");
    if (st.s) {
      Err e = st.step();
      while (is_ok(e) && st.has_row()) {
        std::string n = st.column_text(0);
        std::string bname = n.substr(std::string("refs/heads/").size());
        Hash h; refs_.get(n, h);
        os << bname << " " << hex_encode(h).substr(0, 8) << "\n";
        e = st.step();
      }
      st.reset();
    }
  } else {
    // create at HEAD
    Hash head;
    if (refs_.get("HEAD", head) != Err::Ok) { out = "no HEAD\n"; return Err::NotFound; }
    refs_.set("refs/heads/" + name, head);
    os << "created " << name << " at " << hex_encode(head).substr(0, 8) << "\n";
  }
  out = os.str();
  return Err::Ok;
}

Err VcsOps::show(const std::string& id, std::string& out) {
  Hash h;
  if (resolve_ref(id, h) != Err::Ok) { out = "not found\n"; return Err::NotFound; }
  Commit c;
  if (get_commit(h, c) != Err::Ok) { out = "not a commit\n"; return Err::NotFound; }
  std::ostringstream os;
  os << "commit " << hex_encode(h) << "\n";
  bool zero = true;
  for (uint8_t b : c.parent) if (b != 0) { zero = false; break; }
  if (!zero) os << "parent " << hex_encode(c.parent) << "\n";
  os << "author " << c.author << " " << c.time << "\n";
  os << "\n" << c.message << "\n";
  out = os.str();
  return Err::Ok;
}
