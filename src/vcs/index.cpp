#include "vcs/index.hpp"
#include "core/log.hpp"

#include <cstring>

ObjectStore::ObjectStore(DB& db) : db_(db) {}

Err ObjectStore::write(ObjType type, const ByteVec& payload, Hash& out_id) {
  out_id = object_id(type, payload);
  if (exists(out_id)) return Err::Ok;
  auto st = db_.prepare("INSERT INTO objects(hash, type, payload) VALUES(?,?,?);");
  if (!st.s) return Err::Sqlite;
  st.bind_blob(1, out_id.data(), 32);
  st.bind_int64(2, (int64_t)type);
  // SQLite interprets a null pointer as SQL NULL even for a zero-byte blob.
  const uint8_t empty = 0;
  st.bind_blob(3, payload.empty() ? &empty : payload.data(), (int)payload.size());
  Err e = st.step();
  st.reset();
  return e;
}

Err ObjectStore::read(const Hash& id, ObjType& type, ByteVec& out) const {
  auto st = db_.prepare("SELECT type, payload FROM objects WHERE hash=?;");
  if (!st.s) return Err::Sqlite;
  st.bind_blob(1, id.data(), 32);
  Err e = st.step();
  if (!is_ok(e)) return e;
  if (!st.has_row()) { st.reset(); return Err::NotFound; }
  type = (ObjType)st.column_int64(0);
  const void* pb = st.column_blob(1);
  int plen = st.column_bytes(1);
  out.clear();
  if (pb && plen > 0) out.assign((const uint8_t*)pb, (const uint8_t*)pb + plen);
  st.reset();
  return Err::Ok;
}

bool ObjectStore::exists(const Hash& id) const {
  auto st = db_.prepare("SELECT 1 FROM objects WHERE hash=? LIMIT 1;");
  if (!st.s) return false;
  st.bind_blob(1, id.data(), 32);
  st.step();
  bool r = st.has_row();
  st.reset();
  return r;
}

// ---------- Index ----------

Index::Index(DB& db) : db_(db) {}

Err Index::add(const std::string& path, const Hash& hash, uint32_t mode) {
  auto st = db_.prepare(
    "INSERT INTO index_ents(path, hash, mode) VALUES(?,?,?) "
    "ON CONFLICT(path) DO UPDATE SET hash=excluded.hash, mode=excluded.mode;");
  if (!st.s) return Err::Sqlite;
  st.bind_text(1, path);
  st.bind_blob(2, hash.data(), 32);
  st.bind_int64(3, (int64_t)mode);
  Err e = st.step();
  st.reset();
  return e;
}

Err Index::remove(const std::string& path) {
  auto st = db_.prepare("DELETE FROM index_ents WHERE path=?;");
  if (!st.s) return Err::Sqlite;
  st.bind_text(1, path);
  Err e = st.step();
  st.reset();
  return e;
}

Err Index::clear() { return db_.exec("DELETE FROM index_ents;"); }

std::vector<IndexEnt> Index::entries() const {
  std::vector<IndexEnt> out;
  auto st = db_.prepare("SELECT path, hash, mode FROM index_ents ORDER BY path;");
  if (!st.s) return out;
  Err e = st.step();
  while (is_ok(e) && st.has_row()) {
    IndexEnt ent;
    ent.path = st.column_text(0);
    const void* hb = st.column_blob(1);
    int hlen = st.column_bytes(1);
    if (hb && hlen == 32) std::memcpy(ent.hash.data(), hb, 32);
    ent.mode = (uint32_t)st.column_int64(2);
    out.push_back(ent);
    e = st.step();
  }
  st.reset();
  return out;
}

// ---------- Refs ----------

Refs::Refs(DB& db) : db_(db) {}

Err Refs::set(const std::string& name, const Hash& hash) {
  auto st = db_.prepare(
    "INSERT INTO refs(name, hash) VALUES(?,?) "
    "ON CONFLICT(name) DO UPDATE SET hash=excluded.hash;");
  if (!st.s) return Err::Sqlite;
  st.bind_text(1, name);
  st.bind_blob(2, hash.data(), 32);
  Err e = st.step();
  st.reset();
  return e;
}

Err Refs::get(const std::string& name, Hash& hash) const {
  auto st = db_.prepare("SELECT hash FROM refs WHERE name=?;");
  if (!st.s) return Err::Sqlite;
  st.bind_text(1, name);
  Err e = st.step();
  if (!is_ok(e)) return e;
  if (!st.has_row()) { st.reset(); return Err::NotFound; }
  const void* hb = st.column_blob(0);
  int hlen = st.column_bytes(0);
  if (hb && hlen == 32) std::memcpy(hash.data(), hb, 32);
  st.reset();
  return Err::Ok;
}

bool Refs::exists(const std::string& name) const {
  auto st = db_.prepare("SELECT 1 FROM refs WHERE name=? LIMIT 1;");
  if (!st.s) return false;
  st.bind_text(1, name);
  st.step();
  bool r = st.has_row();
  st.reset();
  return r;
}

Err Refs::remove(const std::string& name) {
  return db_.exec("DELETE FROM refs WHERE name='" + name + "';");
}
