#pragma once

#include "core/types.hpp"
#include "fs/vfs.hpp"
#include "store/db.hpp"

#include <functional>
#include <optional>
#include <string>

class Persist {
public:
  Persist();
  ~Persist();

  Err open(const std::string& db_path);
  Err load(VFS& vfs);                     // read all nodes into RAM
  Err refresh(VFS& vfs);                  // pick up commits by a second native client
  // Checkpoint the VFS and related writes together (e.g. staging an install).
  Err flush(VFS& vfs, const std::function<Err()>& related = {});
  Err flush_node(const Node& n);          // upsert a node
  Err remove_node(NodeId id);
  Err flush_meta(uint64_t epoch);         // write vfs_epoch
  Err set_meta(const std::string& key, const std::string& value);
  Err get_meta(const std::string& key, std::string& value);
  Err increment_boot_count();
  uint64_t boot_count() const { return boot_count_; }

  DB& db() { return db_; }

private:
  DB db_;
  bool conflicted_ = false;
  Err load_snapshot(VFS& vfs);
  std::optional<uint64_t> saved_epoch_;
  uint64_t boot_count_ = 0;
};
