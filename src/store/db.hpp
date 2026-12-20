#pragma once

#include "core/types.hpp"

#include <sqlite3.h>
#include <string>
#include <functional>
#include <memory>
#include <vector>

class DB {
public:
  DB();
  ~DB();

  Err open(const std::string& path);
  Err open_readonly(const std::string& path);
  void close();

  // Execute a statement (no results).
  Err exec(const std::string& sql);

  // Prepare + bind + step helpers.
  struct Stmt {
    sqlite3_stmt* s = nullptr;
    DB* db = nullptr;
    bool has_row_ = false;
    ~Stmt();
    Err bind_text(int idx, const std::string& v);
    Err bind_int64(int idx, int64_t v);
    Err bind_blob(int idx, const void* data, int n);
    Err step();                       // sets has_row_, returns Ok/Sqlite
    Err reset();
    int column_int(int idx);
    int64_t column_int64(int idx);
    const void* column_blob(int idx);
    int column_bytes(int idx);
    std::string column_text(int idx);
    bool has_row() const { return has_row_; }
  };

  Stmt prepare(const std::string& sql);
  sqlite3* handle() const { return db_; }

private:
  sqlite3* db_ = nullptr;
  bool wal_ = false;
};

inline DB::Stmt::~Stmt() { if (s) sqlite3_finalize(s); }
