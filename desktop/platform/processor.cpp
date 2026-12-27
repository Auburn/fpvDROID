#include "platform/processor.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "platform/platform.h"
#include "platform/program_name.h"

namespace kp::desk {

void add(ProcessorLook &seen, ProcessorLook now) {
  if (now.programs.empty()) return;
  std::set<std::pair<unsigned long, uint64_t>> there;
  for (const auto &p : now.programs) there.insert({p.pid, p.begun});
  for (auto &p : seen.programs) {
    if (there.contains({p.pid, p.begun})) continue;
    p.ended = true;
    now.programs.push_back(std::move(p));
  }
  seen = std::move(now);
}

ProcessorShares between(const ProcessorLook &before, const ProcessorLook &now, unsigned long self) {
  ProcessorShares s;
  const double all = now.all - before.all;
  if (all <= 0 || now.programs.empty()) return s;
  s.use.whole = std::clamp(1 - (now.idle - before.idle) / all, 0., 1.);
  std::map<std::pair<unsigned long, uint64_t>, double> had;
  for (const auto &p : before.programs) had[{p.pid, p.begun}] = p.used;
  const auto me = std::find_if(now.programs.begin(), now.programs.end(), [&](const auto &p) { return p.pid == self; });
  struct Sum {
    std::string file;
    double used = 0, most = 0;
    unsigned long pid = 0;
  };
  std::map<std::string, Sum> programs;
  for (const auto &p : now.programs) {
    if (p.pid == self || p.parent == self || (me != now.programs.end() && p.file == me->file)) continue;
    const auto was = had.find({p.pid, p.begun});  // (not there: it has begun since)
    const double used = p.used - (was == had.end() ? 0 : was->second);
    Sum &sum = programs[p.file];
    sum.file = p.file;
    sum.used += used;
    if (used > sum.most && !p.ended) sum.most = used, sum.pid = p.pid;
  }
  std::vector<Sum> most;
  for (const auto &[file, sum] : programs)
    if (sum.used > 0) most.push_back(sum);
  std::stable_sort(most.begin(), most.end(), [](const Sum &a, const Sum &b) { return a.used > b.used; });
  if (most.size() > ProcessorUse::kMost) most.resize(ProcessorUse::kMost);
  for (const Sum &sum : most) {
    s.use.programs.push_back({sum.file, std::min(sum.used / all, 1.)});
    s.pids.push_back(sum.pid);
  }
  return s;
}

#if defined(__APPLE__)
ProcessorUse processor_use(bool) { return {}; }  // (a Mac tells of the user's own programs alone: nobody has tried it)
#else
ProcessorUse processor_use(bool answer) {
  static std::mutex m;
  static ProcessorLook from, seen;                  // the look that this answer begins with, and all that was seen since
  static std::map<std::string, std::string> names;  // of the files in the last answer: a name is to stay as it is
  const std::lock_guard l(m);
  add(seen, look_at_processor());
  if (!answer) return {};
  ProcessorShares s;
  if (!from.programs.empty()) s = between(from, seen, this_process());
  std::erase_if(seen.programs, [](const auto &p) { return p.ended; });
  from = seen;
  std::map<std::string, std::string> now;
  for (size_t i = 0; i < s.pids.size(); i++) {
    std::string &name = s.use.programs[i].name;
    std::string &its = now[name];
    if (const auto known = names.find(name); known != names.end()) its = known->second;
    else if (s.pids[i]) its = program_name(s.pids[i]);
    if (its.empty() && can_be_read(name)) its = name;
    name = its;
  }
  names = std::move(now);
  return s.use;
}
#endif

}  // namespace kp::desk
