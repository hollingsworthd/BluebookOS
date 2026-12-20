#include "fs/seed.hpp"
#include "core/time.hpp"

Err seed_apply(VFS& vfs, const std::string& hostname, const std::string& config_toml) {
  auto mk = [&](const std::string& path) -> Err {
    auto r = vfs.mkdir(path, true);
    return r.err;
  };
  if (!is_ok(mk("/bin"))) return Err::Io;
  if (!is_ok(mk("/apps"))) return Err::Io;
  if (!is_ok(mk("/etc"))) return Err::Io;
  if (!is_ok(mk("/home"))) return Err::Io;
  if (!is_ok(mk("/home/user"))) return Err::Io;
  if (!is_ok(mk("/proc"))) return Err::Io;
  if (!is_ok(mk("/sys"))) return Err::Io;
  if (!is_ok(mk("/sys/prompt"))) return Err::Io;
  if (!is_ok(mk("/usr"))) return Err::Io;
  if (!is_ok(mk("/usr/share"))) return Err::Io;
  if (!is_ok(mk("/usr/share/wallpapers"))) return Err::Io;
  if (!is_ok(mk("/var"))) return Err::Io;
  if (!is_ok(mk("/var/cache"))) return Err::Io;
  if (!is_ok(mk("/var/vcs"))) return Err::Io;
  if (!is_ok(mk("/var/log"))) return Err::Io;

  auto write_file = [&](const std::string& path, const std::string& content) -> Err {
    auto r = vfs.write(path, ByteVec(content.begin(), content.end()), Create::May, false);
    return r.err;
  };

  if (!is_ok(write_file("/etc/hostname", hostname + "\n"))) return Err::Io;
  if (!is_ok(write_file("/etc/bluebookos.toml", config_toml))) return Err::Io;
  if (!is_ok(write_file("/var/log/kernel.log", "BluebookOS kernel log\n"))) return Err::Io;
  return Err::Ok;
}
