#include "kernel/manuals.hpp"
#include "platform/home.hpp"
#include "store/db.hpp"
#include "util/utf8.hpp"

ManualPage lookup_manual(const std::string& name, const std::string& section, bool commands_only) {
  if (name.empty() || name.size() > 256 || name.find('/') != name.npos || section.size() > 24) return {};
  DB db;
  if (!is_ok(db.open_readonly(bluebookos_home() + "/manuals.sqlite"))) return {};
  // Prefer an actual command description over e.g. a C library function.
  // The catalog contains links for packages whose text was not imported.
  const std::string filter =
      " WHERE name=?1 AND (?2='' OR section=?2) " +
      std::string(commands_only ? "AND substr(section,1,1) IN ('1','8') " : "") +
      "ORDER BY CASE substr(section,1,1) WHEN '1' THEN 0 WHEN '8' THEN 1 ELSE 2 END, section LIMIT 1";
  for (const auto sql : {"SELECT section,text,source FROM manuals", "SELECT section,'',source FROM catalog"}) {
    auto q = db.prepare(sql + filter);
    if (!q.s || !is_ok(q.bind_text(1, name)) || !is_ok(q.bind_text(2, section)) ||
        !is_ok(q.step()) || !q.has_row()) continue;
    if (q.column_bytes(1) > 32 * 1024 * 1024) return {};
    ManualPage page{q.column_text(0), q.column_text(1), q.column_text(2)};
    if (is_valid_utf8(page.text) && is_valid_utf8(page.source)) return page;
  }
  return {};
}

TerminalReply linux_manual(const std::string& name, const std::string& section) {
  auto page = lookup_manual(name, section);
  if (page.section.empty())
    return TerminalReply::error("man: no Linux reference for " + name + " in the local index.");
  std::string out = "Linux reference: " + name + "(" + page.section +
                    "). Virtual commands may support fewer options.\n" + page.source + "\n";
  if (page.text.empty()) out += "Only the index entry is available offline.\n";
  else out += "\n" + page.text;
  if (!out.ends_with('\n')) out += '\n';
  return {{std::move(out)}};
}
