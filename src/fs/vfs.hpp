#pragma once

#include "core/types.hpp"

#include <unordered_map>
#include <unordered_set>
#include <vector>

enum class NodeKind { File, Dir };

enum class Create { Must, May, Never };

struct DirEnt {
  std::string name;
  NodeKind kind;
  int64_t size;
  int64_t mtime;
  uint32_t mode;
};

struct Node {
  NodeId id = 0;
  NodeId parent = 0;     // 0 for /
  NodeKind kind = NodeKind::Dir;
  std::string name;      // single segment, no slash
  uint32_t mode = 0755;  // 0755 dirs, 0644 files
  int64_t mtime = 0;     // unix seconds
  int64_t size = 0;      // bytes of content; dirs = 0
  Hash content_hash{};   // SHA-256 of file bytes; dirs hash the canonical tree listing
  ByteVec content;       // files only; dirs ignore
};

class VFS {
public:
  VFS();

  NodeId root_id() const { return 1; }
  uint64_t epoch() const { return vfs_epoch_; }

  // Path resolution.
  Result<NodeId> resolve(const std::string& path) const;   // node id or error
  Result<NodeId> resolve_dir(const std::string& path) const; // must be a dir

  // Operations (§7.2).
  Result<Node> stat(const std::string& path);
  Result<std::vector<DirEnt>> list(const std::string& path);
  Result<ByteVec> read(const std::string& path);
  Result<std::string> read_text(const std::string& path);
  Result<Node> write(const std::string& path, const ByteVec& data,
                     Create create, bool mkdirs);
  Result<Node> mkdir(const std::string& path, bool recursive);
  Result<void> remove(const std::string& path, bool recursive);
  Result<void> rename(const std::string& src, const std::string& dst);
  Result<void> touch(const std::string& path, int64_t mtime);
  Result<void> chmod(const std::string& path, uint32_t mode);
  bool exists(const std::string& path);

  // Synthetic /proc /sys files produced on read, not stored.
  bool is_synthetic(const std::string& path) const;
  Result<ByteVec> read_synthetic(const std::string& path,
                                 const std::string& model,
                                 const std::string& endpoint,
                                 uint64_t uptime,
                                 uint64_t epoch);

  // Accessors used by VCS snapshots.
  const std::unordered_map<NodeId, Node>& nodes() const { return nodes_; }
  const std::unordered_map<NodeId, std::vector<NodeId>>& children() const {
    return children_;
  }
  const Node& get_node(NodeId id) const;

  // Persistence bulk-load (no epoch bumps).
  void restore_begin();            // reset in-memory tree (re-inserts root)
  NodeId restore_insert(Node n);   // insert a stored node, returns its id
  void restore_link(NodeId parent, NodeId child);
  void restore_epoch(uint64_t e);
  void restore_next_id(NodeId n);

private:
  std::unordered_map<NodeId, Node> nodes_;
  // Each directory's children are indexed by name. Unlink a node before
  // changing its name or parent so binary search always sees sorted entries.
  std::unordered_map<NodeId, std::vector<NodeId>> children_;
  NodeId next_id_ = 2;
  uint64_t vfs_epoch_ = 0;

  // Changes since the last successful SQLite checkpoint. A VCS checkout
  // builds a fresh VFS, so the next checkpoint replaces the snapshot.
  friend class Persist;
  bool replace_snapshot_ = true;
  std::unordered_set<NodeId> dirty_;
  std::unordered_set<NodeId> removed_;

  void bump_epoch();
  NodeId alloc_id();
  std::vector<NodeId>::const_iterator child_position(
      const std::vector<NodeId>& entries, const std::string& name) const;
  void link_child(NodeId parent, NodeId child);
  void unlink_child(const Node& child);
  NodeId find_child(NodeId parent, const std::string& name) const;
  Result<const ByteVec*> file_bytes(const std::string& path) const;
  bool is_descendant(NodeId parent, NodeId id) const;
  Hash compute_file_hash(const ByteVec& data);
  void recompute_dir_hash(NodeId id);
  void recompute_dir_hash_recursive(NodeId id);
  void remove_subtree(NodeId id);
};
