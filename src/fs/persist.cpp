#include "fs/persist.hpp"
#include "schema.hpp"

#include <cstring>

Persist::Persist() = default;
Persist::~Persist() { db_.close(); }

Err Persist::open(const std::string& db_path) {
  Err e = db_.open(db_path);
  if (!is_ok(e)) return e;
  saved_epoch_.reset();
  return db_.exec(BLUEBOOKOS_SCHEMA);
}

Err Persist::flush(VFS& vfs, const std::function<Err()>& related) {
  Err e = db_.exec("BEGIN IMMEDIATE;");
  if (!is_ok(e)) return e;

  // Do not let a stale desktop overwrite changes made by another process
  // sharing the same BLUEBOOKOS_HOME.
  if (saved_epoch_) {
    std::string epoch;
    e = get_meta("vfs_epoch", epoch);
    if (e == Err::NotFound) { e = Err::Ok; epoch = "0"; }
    if (is_ok(e) && epoch != std::to_string(*saved_epoch_)) e = Err::Conflict;
  }
  if (is_ok(e) && vfs.replace_snapshot_) {
    e = db_.exec("DELETE FROM nodes;");
    for (const auto& [id, node] : vfs.nodes()) {
      if (!is_ok(e)) break;
      e = flush_node(node);
    }
  } else {
    // A rename frees the old path before another node can take its place.
    for (NodeId id : vfs.removed_) {
      if (!is_ok(e)) break;
      e = remove_node(id);
    }
    for (NodeId id : vfs.dirty_) {
      if (!is_ok(e)) break;
      e = flush_node(vfs.get_node(id));
    }
  }
  if (is_ok(e)) e = flush_meta(vfs.epoch());
  if (is_ok(e) && related) e = related();
  if (is_ok(e)) e = db_.exec("COMMIT;");
  if (!is_ok(e)) {
    db_.exec("ROLLBACK;");
    conflicted_ = e == Err::Conflict;
    return e;
  }
  vfs.dirty_.clear();
  vfs.removed_.clear();
  vfs.replace_snapshot_ = false;
  saved_epoch_ = vfs.epoch();
  return Err::Ok;
}

Err Persist::set_meta(const std::string& key, const std::string& value) {
  auto st = db_.prepare(
    "INSERT INTO meta(key, value) VALUES(?, ?) "
    "ON CONFLICT(key) DO UPDATE SET value=excluded.value;");
  if (!st.s) return Err::Sqlite;
  Err e = st.bind_text(1, key);
  if (!is_ok(e)) return e;
  e = st.bind_text(2, value);
  if (!is_ok(e)) return e;
  e = st.step();
  st.reset();
  return e;
}

Err Persist::get_meta(const std::string& key, std::string& value) {
  auto st = db_.prepare("SELECT value FROM meta WHERE key=?;");
  if (!st.s) return Err::Sqlite;
  Err e = st.bind_text(1, key);
  if (!is_ok(e)) return e;
  e = st.step();
  if (!is_ok(e)) return e;
  if (st.has_row()) { value = st.column_text(0); st.reset(); return Err::Ok; }
  st.reset();
  return Err::NotFound;
}

Err Persist::increment_boot_count() {
  std::string cur;
  Err e = get_meta("boot_count", cur);
  uint64_t n = 0;
  if (is_ok(e)) n = std::stoull(cur);
  n++;
  boot_count_ = n;
  return set_meta("boot_count", std::to_string(n));
}

Err Persist::flush_node(const Node& n) {
  auto st = db_.prepare(
    "INSERT INTO nodes(id, parent, kind, name, mode, mtime, size, hash, content) "
    "VALUES(?,?,?,?,?,?,?,?,?) "
    "ON CONFLICT(id) DO UPDATE SET "
    "parent=excluded.parent, kind=excluded.kind, name=excluded.name, "
    "mode=excluded.mode, mtime=excluded.mtime, size=excluded.size, "
    "hash=excluded.hash, content=excluded.content;");
  if (!st.s) return Err::Sqlite;
  st.bind_int64(1, (int64_t)n.id);
  st.bind_int64(2, (int64_t)n.parent);
  st.bind_int64(3, (int64_t)(n.kind == NodeKind::Dir ? 1 : 0));
  st.bind_text(4, n.name);
  st.bind_int64(5, (int64_t)n.mode);
  st.bind_int64(6, n.mtime);
  st.bind_int64(7, n.size);
  st.bind_blob(8, n.content_hash.data(), 32);
  if (n.kind == NodeKind::File) {
    st.bind_blob(9, n.content.data(), (int)n.content.size());
  } else {
    sqlite3_bind_null(st.s, 9);
  }
  Err e = st.step();
  st.reset();
  return e;
}

Err Persist::remove_node(NodeId id) {
  auto st = db_.prepare("DELETE FROM nodes WHERE id=?;");
  if (!st.s) return Err::Sqlite;
  st.bind_int64(1, (int64_t)id);
  Err e = st.step();
  st.reset();
  return e;
}

Err Persist::flush_meta(uint64_t epoch) {
  return set_meta("vfs_epoch", std::to_string(epoch));
}

Err Persist::load(VFS& vfs) {
  // Read the tree and its version from the same SQLite snapshot.
  if (!is_ok(db_.exec("BEGIN;"))) return Err::Sqlite;
  VFS snapshot;
  auto result = load_snapshot(snapshot);
  if (is_ok(result)) result = db_.exec("COMMIT;");
  if (!is_ok(result)) {
    db_.exec("ROLLBACK;");
    return result;
  }
  vfs = std::move(snapshot);
  saved_epoch_ = vfs.epoch();
  conflicted_ = false;
  return Err::Ok;
}

Err Persist::refresh(VFS& vfs) {
  if (conflicted_) return load(vfs);
#ifndef BLUEBOOKOS_WASM
  if (!saved_epoch_ || !vfs.dirty_.empty() || !vfs.removed_.empty() || vfs.replace_snapshot_)
    return Err::Ok;
  std::string epoch;
  auto status = get_meta("vfs_epoch", epoch);
  if (!is_ok(status)) return status;
  if (epoch != std::to_string(*saved_epoch_)) return load(vfs);
#endif
  return Err::Ok;
}

Err Persist::load_snapshot(VFS& vfs) {
  vfs.restore_begin();
  auto st = db_.prepare(
    "SELECT id, parent, kind, name, mode, mtime, size, hash, content FROM nodes;");
  if (!st.s) return Err::Sqlite;
  Err e = st.step();
  while (is_ok(e) && st.has_row()) {
    Node n;
    n.id = (NodeId)st.column_int64(0);
    n.parent = (NodeId)st.column_int64(1);
    n.kind = (st.column_int64(2) == 1) ? NodeKind::Dir : NodeKind::File;
    n.name = st.column_text(3);
    n.mode = (uint32_t)st.column_int64(4);
    n.mtime = st.column_int64(5);
    n.size = st.column_int64(6);
    const void* hb = st.column_blob(7);
    int hlen = st.column_bytes(7);
    if (hb && hlen == 32) std::memcpy(n.content_hash.data(), hb, 32);
    const void* cb = st.column_blob(8);
    int clen = st.column_bytes(8);
    if (cb && clen > 0) {
      n.content.assign((const uint8_t*)cb, (const uint8_t*)cb + clen);
    }
    const auto parent = n.parent;
    auto id = vfs.restore_insert(std::move(n));
    if (parent != 0) vfs.restore_link(parent, id);
    e = st.step();
  }
  st.reset();
  if (!is_ok(e)) return e;

  std::string ep;
  auto status = get_meta("vfs_epoch", ep);
  if (status != Err::NotFound && !is_ok(status)) return status;
  vfs.restore_epoch(is_ok(status) ? std::stoull(ep) : 0);
  vfs.replace_snapshot_ = false;
  if (status == Err::NotFound) vfs.dirty_.insert(vfs.root_id());
  return Err::Ok;
}
