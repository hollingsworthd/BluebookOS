#include "fs/vfs.hpp"
#include "core/hash.hpp"
#include "core/log.hpp"
#include "core/time.hpp"
#include "util/path.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <sstream>

static const uint32_t kDirMode = 0755;
static const uint32_t kFileMode = 0644;

VFS::VFS() {
  // Root directory.
  Node root;
  root.id = 1;
  root.parent = 0;
  root.kind = NodeKind::Dir;
  root.name = "";
  root.mode = kDirMode;
  root.mtime = now_unix_seconds();
  root.size = 0;
  root.content_hash = compute_file_hash(ByteVec{});
  nodes_[1] = root;
  children_[1] = {};
  next_id_ = 2;
}

void VFS::bump_epoch() { ++vfs_epoch_; }

NodeId VFS::alloc_id() { return next_id_++; }

NodeId VFS::find_child(NodeId parent, const std::string& name) const {
  auto it = children_.find(parent);
  if (it == children_.end()) return 0;
  for (NodeId id : it->second) {
    auto nit = nodes_.find(id);
    if (nit != nodes_.end() && nit->second.name == name) return id;
  }
  return 0;
}

const Node& VFS::get_node(NodeId id) const {
  static const Node empty{};
  auto it = nodes_.find(id);
  return it != nodes_.end() ? it->second : empty;
}

Result<NodeId> VFS::resolve(const std::string& path) const {
  Result<NodeId> r;
  std::string np = normalize_path(path);
  if (np.empty()) { r.err = Err::InvalidPath; r.msg = "invalid path (NUL/empty segment)"; return r; }
  if (np == "/") { r.value = 1; return r; }
  std::vector<std::string> segs = split_path(np);
  NodeId cur = 1;
  for (const auto& s : segs) {
    NodeId child = find_child(cur, s);
    if (child == 0) { r.err = Err::NotFound; r.msg = "path component not found: " + s; return r; }
    cur = child;
  }
  r.value = cur;
  return r;
}

Result<NodeId> VFS::resolve_dir(const std::string& path) const {
  Result<NodeId> r = resolve(path);
  if (!is_ok(r.err)) return r;
  auto it = nodes_.find(r.value);
  if (it == nodes_.end() || it->second.kind != NodeKind::Dir) {
    r.err = Err::NotDir; r.msg = "not a directory: " + path; return r;
  }
  return r;
}

bool VFS::exists(const std::string& path) {
  auto r = resolve(path);
  return is_ok(r.err);
}

Result<Node> VFS::stat(const std::string& path) {
  Result<Node> r;
  // synthetic /proc
  if (is_synthetic(path)) {
    // handled by caller via read_synthetic; stat returns a synthetic node
    r.value.id = 0; r.value.kind = NodeKind::File; r.value.name = last_segment(path);
    r.value.size = 0; r.value.mtime = now_unix_seconds(); r.value.mode = 0644;
    return r;
  }
  auto id_r = resolve(path);
  if (!is_ok(id_r.err)) { r.err = id_r.err; r.msg = id_r.msg; return r; }
  auto it = nodes_.find(id_r.value);
  if (it == nodes_.end()) { r.err = Err::NotFound; r.msg = "node not found"; return r; }
  r.value = it->second;
  return r;
}

Result<std::vector<DirEnt>> VFS::list(const std::string& path) {
  Result<std::vector<DirEnt>> r;
  auto id_r = resolve_dir(path);
  if (!is_ok(id_r.err)) { r.err = id_r.err; r.msg = id_r.msg; return r; }
  auto it = children_.find(id_r.value);
  std::vector<DirEnt> out;
  if (it != children_.end()) {
    for (NodeId id : it->second) {
      auto nit = nodes_.find(id);
      if (nit == nodes_.end()) continue;
      const Node& n = nit->second;
      out.push_back(DirEnt{n.name, n.kind, n.size, n.mtime, n.mode});
    }
    std::sort(out.begin(), out.end(),
              [](const DirEnt& a, const DirEnt& b) { return a.name < b.name; });
  }
  r.value = out;
  return r;
}

Hash VFS::compute_file_hash(const ByteVec& data) { return sha256_hash(data); }

void VFS::recompute_dir_hash(NodeId id) {
  auto it = children_.find(id);
  if (it == children_.end()) return;
  std::string canon;
  for (NodeId cid : it->second) {
    auto nit = nodes_.find(cid);
    if (nit == nodes_.end()) continue;
    const Node& n = nit->second;
    canon += n.name;
    canon.push_back('\0');
    canon.push_back((char)(n.kind == NodeKind::Dir ? 1 : 0));
    canon.append(reinterpret_cast<const char*>(n.content_hash.data()), 32);
  }
  nodes_[id].content_hash = sha256_hash(ByteVec(canon.begin(), canon.end()));
}

void VFS::recompute_dir_hash_recursive(NodeId id) {
  auto it = children_.find(id);
  if (it != children_.end()) {
    // process children first (deepest first) - but we only need dir hashes bottom-up
    for (NodeId cid : it->second) {
      auto nit = nodes_.find(cid);
      if (nit != nodes_.end() && nit->second.kind == NodeKind::Dir)
        recompute_dir_hash_recursive(cid);
    }
  }
  recompute_dir_hash(id);
}

void VFS::remove_subtree(NodeId id) {
  auto it = children_.find(id);
  if (it != children_.end()) {
    for (NodeId cid : it->second) remove_subtree(cid);
    children_.erase(it);
  }
  nodes_.erase(id);
  // remove from parent's children
  auto nit = nodes_.find(id); // already erased
  (void)nit;
}

Result<ByteVec> VFS::read(const std::string& path) {
  if (is_synthetic(path)) {
    return read_synthetic(path, "", "", 0, 0);  // caller fills real values
  }
  auto id_r = resolve(path);
  if (!is_ok(id_r.err)) { Result<ByteVec> r; r.err = id_r.err; r.msg = id_r.msg; return r; }
  auto it = nodes_.find(id_r.value);
  if (it == nodes_.end() || it->second.kind != NodeKind::File) {
    Result<ByteVec> r; r.err = Err::NotFound; r.msg = "not a file"; return r;
  }
  Result<ByteVec> r; r.value = it->second.content; return r;
}

Result<std::string> VFS::read_text(const std::string& path) {
  auto r = read(path);
  if (!is_ok(r.err)) { Result<std::string> rr; rr.err = r.err; rr.msg = r.msg; return rr; }
  if (!is_valid_utf8(std::string(r.value.begin(), r.value.end()))) {
    Result<std::string> rr; rr.err = Err::InvalidUtf8; rr.msg = "not valid UTF-8"; return rr;
  }
  Result<std::string> rr; rr.value = std::string(r.value.begin(), r.value.end()); return rr;
}

Result<Node> VFS::write(const std::string& path, const ByteVec& data,
                        Create create, bool mkdirs) {
  Result<Node> r;
  std::string np = normalize_path(path);
  if (np.empty()) { r.err = Err::InvalidPath; r.msg = "invalid path"; return r; }
  if (np == "/") { r.err = Err::IsDir; r.msg = "cannot write root"; return r; }
  std::string parent = parent_path(np);
  std::string name = last_segment(np);

  // ensure parent exists
  NodeId pid;
  if (parent == "/") { pid = 1; }
  else {
    auto pr = resolve_dir(parent);
    if (is_ok(pr.err)) { pid = pr.value; }
    else if (mkdirs) {
      auto mr = mkdir(parent, true);
      if (!is_ok(mr.err)) { r.err = mr.err; r.msg = mr.msg; return r; }
      pid = mr.value.id;
    } else {
      r.err = Err::NotFound; r.msg = "parent directory not found: " + parent; return r;
    }
  }

  NodeId existing = find_child(pid, name);
  if (existing != 0) {
    if (create == Create::Never) {
      r.err = Err::Exists; r.msg = "already exists"; return r;
    }
    auto it = nodes_.find(existing);
    if (it == nodes_.end() || it->second.kind != NodeKind::File) {
      r.err = Err::IsDir; r.msg = "target is a directory"; return r;
    }
    Node& n = it->second;
    n.content = data;
    n.mtime = now_unix_seconds();
    n.size = (int64_t)data.size();
    n.content_hash = compute_file_hash(data);
    bump_epoch();
    recompute_dir_hash(pid);
    r.value = n; return r;
  }

  if (create == Create::Must) {
    r.err = Err::NotFound; r.msg = "does not exist"; return r;
  }
  // Create::May -> create new file
  Node n;
  n.id = alloc_id();
  n.parent = pid;
  n.kind = NodeKind::File;
  n.name = name;
  n.mode = kFileMode;
  n.mtime = now_unix_seconds();
  n.size = (int64_t)data.size();
  n.content = data;
  n.content_hash = compute_file_hash(data);
  nodes_[n.id] = n;
  children_[pid].push_back(n.id);
  bump_epoch();
  recompute_dir_hash(pid);
  r.value = n;
  return r;
}

Result<Node> VFS::mkdir(const std::string& path, bool recursive) {
  Result<Node> r;
  std::string np = normalize_path(path);
  if (np.empty()) { r.err = Err::InvalidPath; r.msg = "invalid path"; return r; }
  if (np == "/") { r.err = Err::Exists; r.msg = "root exists"; return r; }
  std::string parent = parent_path(np);
  std::string name = last_segment(np);

  NodeId pid;
  if (parent == "/") { pid = 1; }
  else {
    auto pr = resolve_dir(parent);
    if (is_ok(pr.err)) { pid = pr.value; }
    else if (recursive) {
      auto mr = mkdir(parent, true);
      if (!is_ok(mr.err)) { r.err = mr.err; r.msg = mr.msg; return r; }
      pid = mr.value.id;
    } else {
      r.err = Err::NotFound; r.msg = "parent directory not found"; return r;
    }
  }

  if (find_child(pid, name) != 0) {
    r.err = Err::Exists; r.msg = "already exists"; return r;
  }
  Node n;
  n.id = alloc_id();
  n.parent = pid;
  n.kind = NodeKind::Dir;
  n.name = name;
  n.mode = kDirMode;
  n.mtime = now_unix_seconds();
  n.size = 0;
  n.content_hash = compute_file_hash(ByteVec{});
  nodes_[n.id] = n;
  children_[pid].push_back(n.id);
  children_[n.id] = {};
  bump_epoch();
  recompute_dir_hash(pid);
  r.value = n;
  return r;
}

Result<void> VFS::remove(const std::string& path, bool recursive) {
  Result<void> r;
  if (normalize_path(path) == "/") { r.err = Err::InvalidPath; r.msg = "refusing to remove /"; return r; }
  auto id_r = resolve(path);
  if (!is_ok(id_r.err)) { r.err = id_r.err; r.msg = id_r.msg; return r; }
  NodeId id = id_r.value;
  auto it = nodes_.find(id);
  if (it == nodes_.end()) { r.err = Err::NotFound; r.msg = "not found"; return r; }
  const NodeId pid = it->second.parent;
  if (it->second.kind == NodeKind::Dir) {
    auto cit = children_.find(id);
    bool has_children = (cit != children_.end() && !cit->second.empty());
    if (has_children && !recursive) {
      r.err = Err::NotEmpty; r.msg = "directory not empty"; return r;
    }
    remove_subtree(id);
  } else {
    nodes_.erase(id);
  }
  // remove from parent children
  auto pit = children_.find(pid);
  if (pit != children_.end()) {
    auto& vec = pit->second;
    vec.erase(std::remove(vec.begin(), vec.end(), id), vec.end());
  }
  bump_epoch();
  if (pid != 0) recompute_dir_hash(pid);
  return r;
}

Result<void> VFS::rename(const std::string& src, const std::string& dst) {
  Result<void> r;
  auto sr = resolve(src);
  if (!is_ok(sr.err)) { r.err = sr.err; r.msg = sr.msg; return r; }
  NodeId sid = sr.value;
  if (sid == 1) { r.err = Err::InvalidPath; r.msg = "cannot rename /"; return r; }
  std::string dnp = normalize_path(dst);
  if (dnp.empty()) { r.err = Err::InvalidPath; r.msg = "invalid dst path"; return r; }
  if (dnp == "/") { r.err = Err::InvalidPath; r.msg = "cannot rename to /"; return r; }
  std::string dparent = parent_path(dnp);
  std::string dname = last_segment(dnp);

  NodeId dp;
  if (dparent == "/") dp = 1;
  else {
    auto dr = resolve_dir(dparent);
    if (!is_ok(dr.err)) { r.err = dr.err; r.msg = dr.msg; return r; }
    dp = dr.value;
  }

  // moving a dir into its own descendant is invalid
  auto sit = nodes_.find(sid);
  if (sit != nodes_.end() && sit->second.kind == NodeKind::Dir) {
    if (dp == sid || is_descendant(sid, dp)) {
      r.err = Err::InvalidPath; r.msg = "cannot move dir into itself"; return r;
    }
  }

  NodeId existing = find_child(dp, dname);
  if (existing != 0) {
    // replace if file
    auto eit = nodes_.find(existing);
    if (eit != nodes_.end() && eit->second.kind == NodeKind::Dir) {
      auto cit = children_.find(existing);
      if (cit != children_.end() && !cit->second.empty()) {
        r.err = Err::NotEmpty; r.msg = "dst dir not empty"; return r;
      }
      // remove empty dir target
      remove_subtree(existing);
      auto pit = children_.find(dp);
      if (pit != children_.end()) {
        auto& vec = pit->second;
        vec.erase(std::remove(vec.begin(), vec.end(), existing), vec.end());
      }
    } else {
      // replace file target
      nodes_.erase(existing);
      auto pit = children_.find(dp);
      if (pit != children_.end()) {
        auto& vec = pit->second;
        vec.erase(std::remove(vec.begin(), vec.end(), existing), vec.end());
      }
    }
  }

  // reparent
  Node& n = nodes_[sid];
  NodeId old_parent = n.parent;
  n.parent = dp;
  n.name = dname;
  n.mtime = now_unix_seconds();
  // remove from old parent children
  auto opit = children_.find(old_parent);
  if (opit != children_.end()) {
    auto& vec = opit->second;
    vec.erase(std::remove(vec.begin(), vec.end(), sid), vec.end());
  }
  children_[dp].push_back(sid);
  bump_epoch();
  if (old_parent != 0) recompute_dir_hash(old_parent);
  recompute_dir_hash(dp);
  return r;
}

bool VFS::is_descendant(NodeId parent, NodeId id) const {
  // is `id` under `parent`?
  NodeId cur = id;
  while (cur != 0 && cur != 1) {
    auto it = nodes_.find(cur);
    if (it == nodes_.end()) return false;
    if (it->second.parent == parent) return true;
    cur = it->second.parent;
  }
  return false;
}

Result<void> VFS::chmod(const std::string& path, uint32_t mode) {
  Result<void> r;
  auto id_r = resolve(path);
  if (!is_ok(id_r.err)) { r.err = id_r.err; r.msg = id_r.msg; return r; }
  auto it = nodes_.find(id_r.value);
  if (it == nodes_.end()) { r.err = Err::NotFound; r.msg = "not found"; return r; }
  it->second.mode = mode;
  bump_epoch();
  return r;
}

void VFS::restore_begin() {
  nodes_.clear();
  children_.clear();
  Node root;
  root.id = 1; root.parent = 0; root.kind = NodeKind::Dir; root.name = "";
  root.mode = kDirMode; root.mtime = now_unix_seconds(); root.size = 0;
  root.content_hash = compute_file_hash(ByteVec{});
  nodes_[1] = root;
  children_[1] = {};
  next_id_ = 2;
}

NodeId VFS::restore_insert(Node n) {
  nodes_[n.id] = n;
  if (children_.find(n.id) == children_.end()) children_[n.id] = {};
  if (n.id >= next_id_) next_id_ = n.id + 1;
  return n.id;
}

void VFS::restore_link(NodeId parent, NodeId child) {
  children_[parent].push_back(child);
}

void VFS::restore_epoch(uint64_t e) { vfs_epoch_ = e; }
void VFS::restore_next_id(NodeId n) { next_id_ = n; }

// ---------- synthetic /proc /sys ----------

bool VFS::is_synthetic(const std::string& path) const {
  std::string np = normalize_path(path);
  return np == "/proc/kernel" || np == "/proc/mounts";
}

Result<ByteVec> VFS::read_synthetic(const std::string& path, const std::string& model,
                                    const std::string& endpoint, uint64_t uptime,
                                    uint64_t epoch) {
  Result<ByteVec> r;
  std::string np = normalize_path(path);
  std::string content;
  if (np == "/proc/kernel") {
    content = "model=" + model + "\nuptime=" + std::to_string(uptime) +
              "\nepoch=" + std::to_string(epoch) + "\nendpoint=" + endpoint + "\n";
  } else if (np == "/proc/mounts") {
    content = "root / vfs rw 0 0\nproc /proc proc rw 0 0\n";
  } else {
    r.err = Err::NotFound; r.msg = "not found"; return r;
  }
  r.value = ByteVec(content.begin(), content.end());
  return r;
}
