#include "platform/pty.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

extern char** environ;

namespace {
std::string program;

// A user service often starts with a system-only PATH. Keep the owner's
// existing search order and let the interactive shell run its normal startup.
std::string owner_shell_path() {
  const char* inherited = std::getenv("PATH");
  std::string path = inherited && *inherited ? inherited : "/usr/local/bin:/usr/bin:/bin";
  const char* home = std::getenv("HOME");
  if (home && *home == '/' && std::string_view(home).find(':') == std::string_view::npos) {
    for (auto suffix : {"/.local/bin", "/.opencode/bin"}) {
      auto dir = std::string(home) + suffix;
      struct stat info{};
      if (stat(dir.c_str(), &info) == 0 && S_ISDIR(info.st_mode) &&
          (":" + path + ":").find(":" + dir + ":") == std::string::npos)
        path += ":" + dir;
    }
  }
  return "PATH=" + path;
}

winsize dimensions(int cols, int rows) {
  winsize size{};
  size.ws_col = std::clamp(cols, 2, 500);
  size.ws_row = std::clamp(rows, 2, 300);
  return size;
}
}  // namespace

void configure_terminal(const std::string& executable) { program = executable; }

struct Pty::State {
  int fd = -1;
  pid_t pid = -1;
  std::string pending;

  bool drain() {
    while (!pending.empty()) {
      ssize_t sent = ::write(fd, pending.data(), pending.size());
      if (sent > 0) pending.erase(0, sent);
      else if (sent < 0 && errno == EINTR) continue;
      else return sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    }
    return true;
  }
};

Pty::Pty() = default;
Pty::~Pty() { close(); }

Result<void> Pty::start(int cols, int rows) {
  const char* path = program.empty() ? std::getenv("SHELL") : program.c_str();
  if (!path || !*path) path = "/bin/sh";
  return spawn(cols, rows, path, false);
}

Result<void> Pty::start_visitor(int cols, int rows, const std::string& gateway) {
  if (gateway.empty()) return {Err::InvalidPath, "No LAN terminal configured"};
  return spawn(cols, rows, gateway.c_str(), true);
}

Result<void> Pty::spawn(int cols, int rows, const char* path, bool visitor) {
  close();
  struct stat file{};
  if (*path != '/' || stat(path, &file) != 0 || !S_ISREG(file.st_mode) || access(path, X_OK) != 0) {
    if (visitor)
      return {Err::InvalidPath, "The guest launcher cannot run. Ask the server owner to check "
                                "the --lan-terminal path and permissions."};
    return {Err::InvalidPath, "Choose an executable with --terminal /absolute/path"};
  }

  // Prepare all allocations before forking in a multi-threaded application.
  std::vector<char*> env;
  char safe_path[] = "PATH=/usr/bin:/bin";
  auto shell_path = !visitor && program.empty() ? owner_shell_path() : std::string{};
  if (visitor) env.push_back(safe_path);
  else if (!shell_path.empty()) env.push_back(shell_path.data());
  for (auto p = environ; *p; ++p) {
    std::string_view var(*p);
    // The gateway uses the user service manager to bound each session.
    // No credentials, SSH agent or model settings should reach it.
    if (visitor && !var.starts_with("XDG_RUNTIME_DIR=")) continue;
    if (!shell_path.empty() && var.starts_with("PATH=")) continue;
    if (!var.starts_with("TERM=") && !var.starts_with("COLORTERM=") &&
        !var.starts_with("LINES=") && !var.starts_with("COLUMNS=")) env.push_back(*p);
  }
  char term[] = "TERM=xterm-256color", colors[] = "COLORTERM=truecolor";
  env.insert(env.end(), {term, colors, nullptr});
  char* argv[] = {const_cast<char*>(path), nullptr};
  auto size = dimensions(cols, rows);
  auto child = std::make_unique<State>();
  const int max_fd = getdtablesize();
  pid_t pid = forkpty(&child->fd, nullptr, nullptr, &size);
  if (pid == -1) return {Err::Io, "Could not create a host terminal"};
  if (!pid) {
    // No HTTP sockets, SQLite handles or other sessions in the child.
#if defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ * 100 + __GLIBC_MINOR__ >= 234)
    closefrom(3);
#else
    for (int fd = 3; fd < max_fd; ++fd) ::close(fd);
#endif
    signal(SIGPIPE, SIG_DFL);
    execve(path, argv, env.data());
    _exit(127);
  }
  child->pid = pid;
  state_ = std::move(child);
  if (fcntl(state_->fd, F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(state_->fd, F_SETFL, O_NONBLOCK) < 0) {
    close();
    return {Err::Io, "Could not configure host terminal"};
  }
  return {};
}

bool Pty::running() const { return state_ != nullptr; }

std::string Pty::read(int timeout_ms) {
  if (!state_) return {};
  state_->drain();
  pollfd p{state_->fd, POLLIN, 0};
  if (poll(&p, 1, timeout_ms) <= 0) return {};
  std::string output;
  char buf[16384];
  while (output.size() < 65536) {
    ssize_t n = ::read(p.fd, buf, sizeof(buf));
    if (n > 0) output.append(buf, n);
    else if (n < 0 && errno == EINTR) continue;
    else {
      if (!n || (errno != EAGAIN && errno != EWOULDBLOCK)) close();
      break;
    }
  }
  return output;
}

bool Pty::write(const std::string& bytes) {
  if (!state_ || state_->pending.size() + bytes.size() > 1024 * 1024) return false;
  state_->pending += bytes;
  return state_->drain();
}

bool Pty::resize(int cols, int rows) {
  auto size = dimensions(cols, rows);
  return state_ && ioctl(state_->fd, TIOCSWINSZ, &size) == 0;
}

void Pty::close() {
  if (!state_) return;
  auto child = std::move(state_);
  ::close(child->fd);
  auto exited = [&] {
    int rc;
    do { rc = waitpid(child->pid, nullptr, WNOHANG); } while (rc < 0 && errno == EINTR);
    return rc != 0;
  };
  if (exited()) return;
  kill(child->pid, SIGHUP);
  for (int i = 0; i < 20; ++i) {
    if (exited()) return;
    usleep(5000);
  }
  kill(child->pid, SIGKILL);
  while (waitpid(child->pid, nullptr, 0) == -1 && errno == EINTR) {}
}
