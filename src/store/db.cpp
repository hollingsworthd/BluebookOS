#include "store/db.hpp"
#include "core/log.hpp"

DB::DB() = default;
DB::~DB() { close(); }

Err DB::open_readonly(const std::string& path) {
  if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
    close();
    return Err::Sqlite;
  }
  return Err::Ok;
}

Err DB::open(const std::string& path) {
  int rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  if (rc != SQLITE_OK) {
    LOG_ERROR("sqlite open failed: " + std::string(sqlite3_errmsg(db_)));
    if (db_) { sqlite3_close(db_); db_ = nullptr; }
    return Err::Sqlite;
  }
  exec("PRAGMA journal_mode=WAL;");
  exec("PRAGMA busy_timeout=5000;");
  exec("PRAGMA synchronous=NORMAL;");
  return Err::Ok;
}

void DB::close() {
  if (db_) { sqlite3_close(db_); db_ = nullptr; }
}

Err DB::exec(const std::string& sql) {
  char* errmsg = nullptr;
  int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    LOG_ERROR("sqlite exec failed: " + std::string(errmsg ? errmsg : ""));
    sqlite3_free(errmsg);
    return Err::Sqlite;
  }
  return Err::Ok;
}

DB::Stmt DB::prepare(const std::string& sql) {
  Stmt st;
  st.db = this;
  int rc = sqlite3_prepare_v2(db_, sql.c_str(), -1, &st.s, nullptr);
  if (rc != SQLITE_OK) {
    LOG_ERROR("sqlite prepare failed: " + std::string(sqlite3_errmsg(db_)));
    st.s = nullptr;
  }
  return st;
}

Err DB::Stmt::bind_text(int idx, const std::string& v) {
  int rc = sqlite3_bind_text(s, idx, v.data(), (int)v.size(), SQLITE_TRANSIENT);
  return rc == SQLITE_OK ? Err::Ok : Err::Sqlite;
}
Err DB::Stmt::bind_int64(int idx, int64_t v) {
  int rc = sqlite3_bind_int64(s, idx, v);
  return rc == SQLITE_OK ? Err::Ok : Err::Sqlite;
}
Err DB::Stmt::bind_blob(int idx, const void* data, int n) {
  int rc = sqlite3_bind_blob(s, idx, data, n, SQLITE_TRANSIENT);
  return rc == SQLITE_OK ? Err::Ok : Err::Sqlite;
}

Err DB::Stmt::step() {
  int rc = sqlite3_step(s);
  if (rc == SQLITE_ROW) { has_row_ = true; return Err::Ok; }
  if (rc == SQLITE_DONE) { has_row_ = false; return Err::Ok; }
  has_row_ = false;
  return Err::Sqlite;
}
Err DB::Stmt::reset() {
  has_row_ = false;
  int rc = sqlite3_reset(s);
  return rc == SQLITE_OK ? Err::Ok : Err::Sqlite;
}
int DB::Stmt::column_int(int idx) { return sqlite3_column_int(s, idx); }
int64_t DB::Stmt::column_int64(int idx) { return sqlite3_column_int64(s, idx); }
const void* DB::Stmt::column_blob(int idx) { return sqlite3_column_blob(s, idx); }
int DB::Stmt::column_bytes(int idx) { return sqlite3_column_bytes(s, idx); }
std::string DB::Stmt::column_text(int idx) {
  const char* t = (const char*)sqlite3_column_text(s, idx);
  return t ? std::string(t) : std::string();
}
