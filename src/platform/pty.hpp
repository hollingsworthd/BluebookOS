#pragma once

#include "core/types.hpp"
#include <memory>

// Host terminals are opened from a deliberate UI action only. The plugin
// runtime and kernel tools never receive a handle to a host session.
void configure_terminal(const std::string& executable);

class Pty {
public:
  Pty();
  ~Pty();
  Pty(const Pty&) = delete;
  Pty& operator=(const Pty&) = delete;

  Result<void> start(int cols, int rows);
  bool running() const;
  std::string read(int timeout_ms = 0);
  bool write(const std::string& bytes);
  bool resize(int cols, int rows);
  void close();

private:
  struct State;
  std::unique_ptr<State> state_;
};
