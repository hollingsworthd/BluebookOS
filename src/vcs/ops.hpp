#pragma once

#include "core/types.hpp"
#include "fs/vfs.hpp"
#include "vcs/index.hpp"

#include <set>
#include <string>

class VcsOps {
public:
  VcsOps(VFS& vfs, ObjectStore& objects, Index& index, Refs& refs);

  Err init();                          // snapshot / as first "boot" commit
  Err status(std::string& out);
  Err add(const std::string& path);
  Err commit(const std::string& message);
  Err log(int limit, std::string& out);
  Err checkout(const std::string& ref, bool force);
  Err diff(const std::string& ref, const std::string& path, std::string& out);
  Err branch(const std::string& name, std::string& out);  // empty name = list
  Err show(const std::string& id, std::string& out);

  std::string head_hash_hex() const;
  std::string head_short() const;
  bool is_dirty() const;

private:
  // snapshot the VFS tree rooted at dir_id into content-addressed objects.
  Hash snapshot_tree(NodeId dir_id) const;
  bool should_skip(NodeId dir_id, const Node& child) const;
  Err resolve_ref(const std::string& ref, Hash& out) const;
  Err get_commit(const Hash& id, Commit& out) const;
  Err get_tree(const Hash& id, Tree& out) const;
  Err apply_tree(VFS& target, const std::string& base, const Tree& tree);
  void collect_tree_paths(const Tree& tree, NodeId dir_id,
                          std::string prefix, std::set<std::string>& out);

  VFS& vfs_;
  ObjectStore& objects_;
  Index& index_;
  Refs& refs_;
};
