#pragma once

#include "core/json.hpp"
#include "core/types.hpp"
#include "fs/persist.hpp"
#include "fs/vfs.hpp"
#include "kernel/cache.hpp"
#include "llm/client.hpp"
#include "prompt/uni.hpp"
#include "vcs/index.hpp"
#include "vcs/ops.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>

class Tools {
public:
  Tools(VFS& vfs, VcsOps& vcs, Persist& persist, LLMClient& llm,
        const Uni& uni, std::string cwd);

  Result<json> dispatch(const ToolCall& call);
  Result<json> run_program(const std::string& name, const std::vector<std::string>& argv,
                           const std::string& input = {});

  // inspector: one-line events from the last tool round
  const std::vector<std::string>& events() const { return events_; }
  void clear_events();
  using Progress = std::function<void(const std::string&)>;
  void set_progress(Progress progress) { progress_ = std::move(progress); }

  std::string cwd() const { return cwd_; }
  void set_cwd(const std::string& c) { cwd_ = c; }

private:
  Result<json> do_fs_stat(const json& a);
  Result<json> do_fs_list(const json& a);
  Result<json> do_fs_read(const json& a);
  Result<json> do_fs_write(const json& a);
  Result<json> do_fs_mkdir(const json& a);
  Result<json> do_fs_remove(const json& a);
  Result<json> do_fs_rename(const json& a);
  Result<json> do_fs_cd(const json& a);

  Result<json> do_vcs_status(const json& a);
  Result<json> do_vcs_add(const json& a);
  Result<json> do_vcs_commit(const json& a);
  Result<json> do_vcs_log(const json& a);
  Result<json> do_vcs_checkout(const json& a);
  Result<json> do_vcs_diff(const json& a);
  Result<json> do_vcs_branch(const json& a);

  Result<json> do_kernel_info(const json& a);
  Result<json> do_kernel_exec(const json& a);
  Result<json> do_kernel_generate(const json& a);
  Result<json> do_cache_get(const json& a);
  Result<json> do_cache_put(const json& a);

  Result<json> plugin(const std::string& name, const std::string& spec,
                      const std::vector<std::string>* argv, const std::string& input = {},
                      bool script = false);

  VFS& vfs_;
  Cache cache_;
  VcsOps& vcs_;
  Persist& persist_;
  LLMClient& llm_;
  const Uni& uni_;
  std::string cwd_;
  std::vector<std::string> events_;
  Progress progress_;

  void event(const std::string& line);
  std::unordered_map<std::string, ByteVec> bytecode_;
  std::string uni_hash_;
};
