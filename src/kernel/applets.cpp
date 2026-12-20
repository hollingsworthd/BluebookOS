#include "kernel/applets.hpp"
#include "kernel/manuals.hpp"
#include "kernel/tidelock.hpp"

#include <algorithm>
#include <sstream>
#include "kernel/shell.hpp"
#include "fs/vfs.hpp"
#include "util/path.hpp"
#include <chrono>
#include <charconv>
#include <cmath>

namespace {
using Names = std::vector<std::string>;

Names names(const char* text) {
  std::istringstream stream(text);
  Names list;
  for (std::string name; stream >> name;) list.push_back(name);
  std::sort(list.begin(), list.end());
  return list;
}

// A single invocation may recursively compose scripts, xargs and run-parts.
// Charge all intermediate streams to one budget shared by the entire tree.
struct Budget {
  int calls = 1024;
  size_t remaining = 64 * 1024 * 1024;
  bool account(const TerminalReply& reply) {
    for (auto stream : {&reply.output, &reply.errors}) {
      for (const auto& data : *stream) {
        if (data.size() > remaining) { calls = 0; return false; }
        remaining -= data.size();
      }
    }
    return true;
  }
};

void append(TerminalReply& result, TerminalReply part) {
  result.sync |= part.sync;
  result.clear |= part.clear;
  if (part.code) result.code = part.code;
  for (auto& error : part.errors) result.errors.push_back(std::move(error));
  for (auto& line : part.output) result.output.push_back(std::move(line));
}

// The virtual terminal returns a complete batch. Reconstruct only the
// recorded bytes, omitting the script header and trailer, without sleeping.
TerminalReply replay(const Names& args, VFS& fs, const std::string& cwd) {
  const bool summary = args.size() > 1 && args[1] == "--summary";
  const size_t first = summary ? 2 : 1;
  if (args.size() <= first || args.size() > first+2)
    return TerminalReply::error("scriptreplay [--summary] TIMING [TYPESCRIPT]");
  auto path = [&](const std::string& file) { return is_absolute(file) ? file : cwd + "/" + file; };
  auto timing = fs.read_text(path(args[first]));
  if (!is_ok(timing.err)) return TerminalReply::error(timing.msg);
  auto log = fs.read(path(args.size() > first+1 ? args[first+1] : "typescript"));
  if (!is_ok(log.err)) return TerminalReply::error(log.msg);
  if (timing.value.size() > 4 * 1024 * 1024 || log.value.size() > 32 * 1024 * 1024)
    return TerminalReply::error("scriptreplay: recording too large");
  std::string data(log.value.begin(), log.value.end());
  size_t offset = 0, bytes = 0, events = 0;
  if (data.starts_with("Script started on ")) offset = data.find('\n') + 1;
  std::istringstream lines(timing.value);
  double total = 0;
  for (std::string line; std::getline(lines, line);) {
    if (line.empty() || line.starts_with("H ") || line.starts_with("S ")) continue;
    if (line.starts_with("O ")) line.erase(0,2);
    std::istringstream record(line);
    double seconds;
    size_t count;
    std::string extra;
    if (!(record >> seconds >> count) || (record >> extra) || seconds < 0 ||
        !std::isfinite(seconds + total) || count > data.size() - offset - bytes || ++events > 100000)
      return TerminalReply::error("scriptreplay: invalid timing or incomplete recording");
    total += seconds;
    bytes += count;
  }
  if (!events) return TerminalReply::error("scriptreplay: missing timing records");
  if (summary) return TerminalReply{{std::to_string(events) + " events, " + std::to_string(bytes) +
      " bytes, " + std::to_string(total) + " seconds\n"}};
  return TerminalReply{{data.substr(offset, bytes)}};
}

}  // namespace

const Names& applet_names() {
  static const auto list = names(R"(
    lzop lzopcat unlzop ipcalc makemime reformime pipe_progress resize ttysize
    busybox ash hush man run-parts scriptreplay sh time xargs tidelock
    basename chmod cp dd df dirname du find install ls mkdir mktemp mv pwd readlink
    ed fsync getopt patch realpath rm rmdir stat touch truncate unlink
    awk cat catv cmp comm cut diff dos2unix egrep expand fgrep fold grep hd head
    hexdump less more nl od paste rev sed shuf sort split strings tac tail tee tr
    ts tsort unexpand uniq unix2dos wc xxd
    ar bunzip2 bzcat bzip2 cksum cpio dpkg-deb gunzip gzip md5sum rpm rpm2cpio volname sha1sum sha256sum sha512sum
    sum tar unzip zcat lzmacat uncompress xz unxz xzcat lzma unlzma lzcat sha3sum
    [ [[ arch base32 base64 cal clear date dc echo env expr false factor groups
    hostid hostname id length logger logname logread mountpoint nproc
    printenv printf reset seq sleep sync test true tty uname uptime usleep
    uudecode uuencode which who whoami yes
  )");
  return list;
}

bool is_applet(const std::string& name) {
  const auto& list = applet_names();
  return std::binary_search(list.begin(), list.end(), name);
}

// A request for a real Linux subsystem should never silently turn into an AI
// simulation of a privileged, destructive or network command.
static const Names& reserved_names() {
  static const auto reserved = names(R"(
    add-shell blkdiscard blkzone blockdev bootchartd conspy
    cttyhack fstrim fsfreeze getfattr i2cdetect i2cdump i2cget
    i2cset i2ctransfer ipneigh link load_policy lsof lspci lsscsi
    lsusb makedevs modinfo mpstat nbd-client nologin
    nslcd ntpd partprobe pmap powertop pstree pwdx remove-shell
    rfkill seedrng setfattr setpriv setsebool smemcap ssl_client
    svc svok tc traceroute6 tunctl ubiattach ubidetach ubimkvol
    ubirename ubirmvol ubirsvol ubiupdatevol udhcpc6 unshare users vlan
    w wall whois codex opencode zork
    acpid addgroup adduser adjtimex arp arping beep blkid brctl chat chattr chgrp
    chown chpasswd chpst chroot chrt chvt crond crontab cryptpw deallocvt delgroup
    deluser depmod devmem dhcprelay dmesg dnsd dnsdomainname dpkg dumpkmap dumpleases
    eject envdir envuidgid fakeidentd fbset fbsplash fdflush fdformat fdisk
    findfs flash_lock flash_unlock free freeramdisk fsck fsck.minix ftpd
    ftpget ftpput fuser getty halt hdparm httpd hwclock ifconfig ifdown ifenslave
    ifplugd ifup inetd init inotifyd insmod ionice ip ipaddr ipcrm ipcs
    iplink iproute iprule iptunnel kbd_mode kill killall killall5 klogd last
    linux32 linux64 linuxrc ln loadfont loadkmap login losetup lpd lpq lpr lsattr
    lsmod mdev mesg microcom mkdosfs mkfifo
    mkfs.minix mkfs.vfat mknod mkpasswd mkswap modprobe mount mt nameif nc
    netstat nice nmeter nohup nslookup openvt passwd pgrep pidof ping
    ping6 pivot_root pkill popmaildir poweroff ps pscan raidautorun
    rdate rdev readprofile reboot renice rmmod route
    rtcwake runlevel runsv runsvdir rx script sendmail
    setarch setconsole setfont setkeycodes setlogcons setsid setuidgid showkey
    slattach softlimit ssh start-stop-daemon stty su sulogin sv svlogd swapoff
    swapon switch_root sysctl syslogd taskset tcpsvd telnet telnetd tftp tftpd
    timeout top traceroute udhcpc udhcpd udpsvd umount
    vconfig vi vlock watch watchdog wget zcip
  )");
  return reserved;
}

bool host_only_applet(const std::string& name) {
  const auto& reserved = reserved_names();
  return std::binary_search(reserved.begin(), reserved.end(), name);
}

bool valid_program_name(const std::string& name) {
  if (name.empty() || name.size() > 128 || name[0] == '.' || name[0] == '-') return false;
  return name.find_first_not_of(
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-") == std::string::npos;
}

std::string_view builtin_usage(std::string_view name) {
  if (name == "git" || name == "vcs")
    return "status | log | branch | add PATH | commit -m MESSAGE | diff\n"
           "Works on the virtual filesystem. Use Host for a Linux Git repository.";
  if (name == "ask") return "TEXT\nSend a question to chat.";
  if (name == "attach") return "\nOpen Host from the terminal. LAN guests have a separate temporary home.";
  if (name == "cd") return "[DIRECTORY]";
  if (name == "generate") return "NAME DESCRIPTION\nCreate a new virtual utility with the behavior you describe.";
  if (name == "help") return "[NAME]";
  if (name == "info") return "\nShow the active kernel settings.";
  if (name == "run") return "NAME [ARG...]";
  return {};
}

std::string host_guidance(const std::string& name) {
  if (name == "zork")
    return "This game requires a separate installation in Host. Try tidelock for an original virtual puzzle game.";
  if (name == "codex" || name == "opencode")
    return "Use Host on localhost with the private owner launcher for signed-in tools. "
           "LAN guests are offline and have a separate set of installed programs.";
  if (name == "vi")
    return "Use Host for an interactive editor. To edit virtual files here, use ed or the Files panel.";
  return "Requires Host and an installed system command. LAN guests have a separate, offline shell.";
}

// A manual lookup only reads the installed file. Never generate a program, run
// arbitrary JavaScript or use stale notes from a previous revision of the file.
static TerminalReply manual(const std::string& name, VFS& fs) {
  if (auto usage = builtin_usage(name); !usage.empty())
    return {{"Usage: " + name + (usage.front() == '\n' ? "" : " ") + std::string(usage) + "\n"}};
  if (host_only_applet(name))
    return TerminalReply::error(name + ": " + host_guidance(name) +
                                "\nCheck for a Linux reference with man --linux " + name + ".");
  if (!valid_program_name(name)) return TerminalReply::error("man: invalid program name");
  const auto path = "/bin/" + name;
  const auto id = fs.resolve(path);
  if (!is_ok(id.err) || fs.get_node(id.value).kind != NodeKind::File) {
    auto reference = linux_manual(name);
    if (!reference.code) return reference;
    return TerminalReply::error("man: " + name + " is not installed. Run it with example arguments "
                                "or use generate " + name + " DESCRIPTION.");
  }
  if (fs.get_node(id.value).content.size() > 65536)
    return TerminalReply::error("man: " + path + " exceeds the 64 KiB program limit");
  auto source = fs.read_text(path);
  if (!is_ok(source.err)) return TerminalReply::error("man: " + path + " is not a text program");
  std::istringstream lines(source.value);
  std::string notes;
  for (std::string line; std::getline(lines, line);) {
    const auto start = line.find_first_not_of(" \t\r");
    if (start == std::string::npos) continue;
    if (line.compare(start, 2, "//") != 0) break;
    const auto text = line.find_first_not_of(" \t", start + 2);
    if (text == std::string::npos) continue;
    if (line.compare(text, 6, "Check:") == 0) continue;
    if (notes.empty() && line.compare(text, 6, "Usage:") != 0) continue;
    if (line.ends_with('\r')) line.pop_back();
    notes += line.substr(text) + '\n';
  }
  if (notes.empty())
    notes = "Usage: " + name + " [ARG...]\nThis utility has no usage notes. Inspect it with cat " +
            path + " or define a new utility with generate NAME DESCRIPTION.\n";
  return {{std::move(notes)}};
}

static std::optional<TerminalReply> invoke(Names args, VFS& fs, const std::string& cwd,
                                           const std::string& input, int depth, Budget& budget);

static std::optional<TerminalReply> dispatch(Names args, VFS& fs, const std::string& cwd,
                                             const std::string& input, int depth, Budget& budget) {
  auto failure = [](const std::string& text) { return TerminalReply::error(text, 2); };
  if (args.empty()) return {};
  if (depth > 8 || --budget.calls < 0) return failure("applet execution limit reached");
  if (args.front().starts_with("/bin/")) args.front().erase(0,5);
  auto child = [&](const Names& a, const std::string& data) {
    auto r = invoke(a, fs, cwd, data, depth+1, budget);
    return r ? std::move(*r) : failure("expected a compiled applet");
  };
  if (args.front() == "busybox") {
    if (args.size() == 3 && args[1] == "--help") return child({args[2], "--help"}, "");
    const bool host = args.size() > 1 && args[1] == "--list-host";
    if (host || args.size() == 1 || args[1] == "--list" || args[1] == "--list-full" || args[1] == "--help") {
      std::string text;
      for (const auto& name : host ? reserved_names() : applet_names()) {
        if (args.size() > 1 && args[1] == "--list-full") text += "bin/";
        text += name + "\n";
      }
      return TerminalReply{{std::move(text)}};
    }
    if (args[1] != "busybox" && is_applet(args[1]))
      return child({args.begin()+1, args.end()}, input);
    return TerminalReply::error("busybox: applet unavailable: " + args[1], 127);
  }
  if (!is_applet(args[0])) return {};
  if (args.size() == 2 && args[1] == "--help") {
    std::string options;
    if (args[0] == "sh" || args[0] == "ash" || args[0] == "hush") options = "[-c COMMAND | FILE | -]";
    if (args[0] == "time") options = "APPLET [ARG...]";
    if (args[0] == "man") options = "[--linux | SECTION] NAME";
    if (args[0] == "run-parts") options = "[--test | --list] [--reverse] [--verbose] [--exit-on-error] DIR";
    if (args[0] == "scriptreplay") options = "[--summary] TIMING [TYPESCRIPT]\nReconstruct output in one batch.";
    if (args[0] == "xargs") options = "[-0r] [-n COUNT] [APPLET [ARG...]]";
    if (!options.empty()) return TerminalReply{{"Usage: " + args[0] + " " + options + "\n"}};
  }
  if (args[0] == "man") {
    if (args.size() == 3 && args[1] == "--linux") return linux_manual(args[2]);
    if (args.size() == 3 && !args[1].empty() && args[1][0] >= '0' && args[1][0] <= '9')
      return linux_manual(args[2], args[1]);
    if (args.size() != 2) return failure("Usage: man [--linux | SECTION] NAME");
    auto name = args[1].starts_with("/bin/") ? args[1].substr(5) : args[1];
    if (is_applet(name)) return child({name, "--help"}, "");
    return manual(name, fs);
  }
  if (args[0] == "tidelock") return tidelock(args, fs, cwd);
  if (args[0] == "scriptreplay") return replay(args, fs, cwd);
  if (args[0] == "run-parts") {
    bool list = false, test = false, reverse = false, verbose = false, stop = false, stdout_log = false;
    if (args.size() < 2 || args.back().empty()) return failure("run-parts: missing directory");
    for (size_t i = 1; i+1 < args.size(); ++i) {
      const auto& flag = args[i];
      if (flag == "--test" || flag == "-t") test = true;
      else if (flag == "--list" || flag == "-l") list = true;
      else if (flag == "--reverse" || flag == "-r") reverse = true;
      else if (flag == "--verbose" || flag == "-v") verbose = true;
      else if (flag == "--exit-on-error" || flag == "-e") stop = true;
      else if (flag == "--stdout") stdout_log = true;
      else if (flag != "--") return failure("run-parts: unknown option " + flag);
    }
    auto dir = args.back();
    auto files = fs.list(is_absolute(dir) ? dir : cwd + "/" + dir);
    if (!is_ok(files.err)) return failure(files.msg);
    if (reverse) std::reverse(files.value.begin(), files.value.end());
    if (!dir.ends_with('/')) dir += '/';
    TerminalReply result;
    size_t total = 0;
    for (const auto& file : files.value) {
      if (file.kind != NodeKind::File || (!list && !(file.mode & 0111)) ||
          file.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        continue;
      auto path = dir + file.name;
      total += path.size() + 1;
      if (total > 1024 * 1024) return failure("run-parts: too many paths");
      if (list || test) { result.output.push_back(path + "\n"); continue; }
      if (verbose) (stdout_log ? result.output : result.errors).push_back("run-parts: " + path + "\n");
      append(result, child({"sh", path}, ""));
      if ((stop && result.code) || budget.calls <= 0) break;
    }
    return result;
  }
  if (args[0] == "sh" || args[0] == "ash" || args[0] == "hush") {
    const bool stdin_script = args.size() == 1 || args[1] == "-";
    std::string script, dir = cwd;
    if (args.size() > 1 && args[1] == "-c") {
      if (args.size() < 3) return failure("sh -c COMMAND");
      script = args[2];
    } else if (!stdin_script) {
      auto file = fs.read_text(is_absolute(args[1]) ? args[1] : dir+"/"+args[1]);
      if (!is_ok(file.err)) return failure(file.msg);
      script = std::move(file.value);
    } else script = input;
    if (script.starts_with("#!")) {
      auto newline = script.find('\n');
      script.erase(0, newline == script.npos ? newline : newline + 1);
    }
    if (script.find_first_not_of(" \t\r\n") == script.npos) return TerminalReply{};
    auto commands = parse_commands(script);
    if (!is_ok(commands.err)) return failure(commands.msg);
    return execute_commands(commands.value, fs, dir, stdin_script ? "" : input, [&](const Names& a, const std::string& data) {
      if (a.front() == "cd") {
        auto dest = a.size() > 1 ? a[1] : "/home/user";
        auto path = normalize_path(is_absolute(dest) ? dest : dir+"/"+dest);
        if (!is_ok(fs.resolve_dir(path).err)) return failure("cd: directory not found");
        dir = std::move(path);
        return TerminalReply{};
      }
      auto result = invoke(a,fs,dir,data,depth+1,budget);
      return result ? std::move(*result) : failure("sh: unknown applet: "+a[0]);
    });
  }
  if (args[0] == "time") {
    auto start = std::chrono::steady_clock::now();
    auto r = child({args.begin()+1, args.end()}, input);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    r.errors.push_back("real "+std::to_string(secs)+"s\n");
    return r;
  }
  if (args[0] == "xargs") {
    if (input.size() > 32 * 1024 * 1024) return failure("xargs: input too large");
    size_t start = 1, batch = 65536;
    bool zero = false, skip_empty = false;
    for (; start < args.size(); ++start) {
      auto& flag = args[start];
      if (flag == "-0") zero = true;
      else if (flag == "-r") skip_empty = true;
      else if (flag == "-n" && start+1 < args.size()) {
        auto& n = args[++start];
        auto r = std::from_chars(n.data(), n.data()+n.size(), batch);
        if (r.ec != std::errc{} || r.ptr != n.data()+n.size() || !batch) return failure("xargs: bad count");
      } else break;
    }
    Names words;
    if (zero) {
      std::istringstream stream(input);
      for (std::string line; std::getline(stream,line,'\0');) {
        if (words.size() >= 65536) return failure("xargs: too many arguments");
        words.push_back(std::move(line));
      }
    } else {
      std::istringstream stream(input);
      for (std::string word; stream >> word;) {
        if (words.size() >= 65536) return failure("xargs: too many arguments");
        words.push_back(std::move(word));
      }
    }
    if (words.empty() && skip_empty) return TerminalReply{};
    TerminalReply result;
    size_t pos = 0;
    do {
      Names a(args.begin()+start, args.end());
      if (a.empty()) a.push_back("echo");
      auto take = std::min(batch, words.size()-pos);
      a.insert(a.end(), words.begin()+pos, words.begin()+pos+take);
      pos += take;
      append(result, child(a,""));
      if (result.code) break;
    } while (pos < words.size());
    return result;
  }
  for (auto* group : {file_applets, text_applets, archive_applets, misc_applets, filter_applets, lzop_applets}) {
    auto reply = group(args, fs, cwd, input);
    if (!reply) continue;
    const auto& cmd = args[0];
    // These applets use status 1 for an ordinary negative result. Their
    // output is still stdout and must survive pipes and redirections.
    const bool negative = reply->code == 1 && (cmd == "diff" || cmd == "cmp" ||
        cmd == "expr" || cmd == "grep" || cmd == "fgrep" || cmd == "egrep" ||
        cmd == "which" || cmd == "printenv" || cmd == "mountpoint");
    if (reply->code && !negative && reply->errors.empty()) reply->errors.swap(reply->output);
    reply->sync = !reply->code && (cmd == "sync" || cmd == "fsync");
    return reply;
  }
  return TerminalReply::error("Applet unavailable: " + args[0], 127);
}

static std::optional<TerminalReply> invoke(Names args, VFS& fs, const std::string& cwd,
                                           const std::string& input, int depth, Budget& budget) {
  auto reply = dispatch(std::move(args), fs, cwd, input, depth, budget);
  if (reply && !budget.account(*reply)) return TerminalReply::error("applet output limit reached");
  return reply;
}

std::optional<TerminalReply> run_applet(const Names& args, VFS& fs, const std::string& cwd,
                                        const std::string& input) {
  Budget budget;
  return invoke(args, fs, cwd, input, 0, budget);
}
