// Which other programs take the most of the processor (platform/processor.h): the reckoning with looks made up here, and the
// system's own look while other processes of this program are at work. And which names can be shown (platform/program_name.h).
#include "platform/processor.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "checks.h"
#include "platform/platform.h"
#include "platform/program_name.h"

using namespace kp::desk;

namespace {
using Clock = std::chrono::steady_clock;
constexpr unsigned long kMe = 100;

ProcessorLook at(double s, double idle, std::vector<ProcessorLook::Program> programs) {
  return {s * 8, idle, std::move(programs)};  // of 8 cores
}

std::string names(const ProcessorShares &s) {
  std::string all;
  for (const auto &p : s.use.programs) all += (all.empty() ? "" : " ") + p.name;
  return all;
}

void the_reckoning() {
  const ProcessorLook a = at(1000, 5000,
                             {{kMe, 1, 7, "fpvdroid", 50}, {200, 1, 7, "chrome", 900}, {201, 200, 8, "chrome", 10},
                              {300, 1, 9, "ffmpeg", 5}, {400, 1, 9, "old", 70}});
  // 10 s later, 80 s of the cores: 8 idle
  const ProcessorLook b = at(1010, 5008,
                             {{kMe, 1, 7, "fpvdroid", 80}, {200, 1, 7, "chrome", 904}, {201, 200, 8, "chrome", 26},
                              {300, 1, 9, "ffmpeg", 20}, {500, kMe, 99, "ffmpeg", 40}, {501, 1, 99, "fpvdroid", 60}});
  const ProcessorShares s = between(a, b, kMe);
  NEAR(s.use.whole, 0.9, 1e-9);
  // both of its processes, 20 s; not the clip that this program makes with an ffmpeg, 40 s, but the other ffmpeg's 15
  SAME(names(s), "chrome ffmpeg");
  NEAR(s.use.programs[0].share, 0.25, 1e-9);
  NEAR(s.use.programs[1].share, 15 / 80., 1e-9);
  SAME(s.pids, (std::vector<unsigned long>{201, 300}));  // the busier of them
  // to nobody in particular this one is the busiest, the later process with all it has had since it began
  const ProcessorShares t = between(a, b, 2);
  SAME(names(t), "fpvdroid ffmpeg chrome");
  SAME(t.use.programs[0].share, 1.);  // (90 s of 80: the system's times are not of one moment)
}

void no_more_than_four() {
  std::vector<ProcessorLook::Program> p;
  for (unsigned long i = 0; i < 9; i++)
    p.push_back({200 + i, 1, 9, std::string(1, static_cast<char>('a' + i)), 1. + static_cast<double>(i % 5)});
  SAME(names(between(at(1000, 0, {}), at(1010, 0, p), kMe)), "e d i c");
}

// A compiler: ten processes at a time of 2 s each on the 8 cores, with looks 0.5 s apart. All but what each did after the last
// look at it is counted; by a first and a last look alone it was a quarter.
void what_has_ended_counts() {
  const auto now_at = [](double s) {
    std::vector<ProcessorLook::Program> p{{300, 1, 1, "editor", s}};
    for (int k = 0; k < 40; k++) {  // one begins every 0.2 s
      const double from = 1000.1 + 0.2 * k;
      if (from <= s && s < from + 2)
        p.push_back({static_cast<unsigned long>(400 + k % 12), 1, static_cast<uint64_t>(k), "cl", (s - from) * 0.8});
    }
    return at(s, 0, p);
  };
  const ProcessorLook from = now_at(1002);
  ProcessorLook seen = from;
  for (double s = 1002.5; s <= 1006; s += 0.5) add(seen, now_at(s));
  const ProcessorShares all = between(from, seen, kMe), two = between(from, now_at(1006), kMe);
  SAME(names(all), "cl editor");
  std::printf("  a compiler with all of 8 cores: %.0f%%, by two looks %.0f%%\n", all.use.programs[0].share * 100,
              two.use.programs[0].share * 100);
  CHECK(all.use.programs[0].share > 0.8 && all.use.programs[0].share <= 1);
  CHECK(two.use.programs[0].share < 0.3);
  NEAR(all.use.programs[1].share, 1 / 8., 1e-9);
  CHECK(all.pids[0] >= 400);  // one that is there still

  add(seen, at(1006.5, 0, {{300, 1, 1, "editor", 1006.5}}));  // the last of them has ended
  const ProcessorShares ended = between(from, seen, kMe);
  SAME(names(ended), "cl editor");
  SAME(ended.pids[0], 0ul);  // (whose pid may be another program's by now)
  add(seen, {});  // a look that failed takes nothing away
  SAME(names(between(from, seen, kMe)), "cl editor");
}

void which_names_can_be_shown() {
  for (const char *name : {"Google Chrome", "PlayRX", "OBS Studio 31.0", "a", "Microsoft\u00ae Windows\u00ae \u2013 Suche\u2122",
                           "\u00dcn\u00ef", "\u042f\u043d\u0434\u0435\u043a\u0441 \u0411\u0440\u0430\u0443\u0437\u0435\u0440",
                           "\u0395\u03bb\u03bb\u03b7\u03bd\u03b9\u03ba\u03ac", "Tr\u00ecnh duy\u1ec7t"})
    if (!can_be_read(name)) std::fprintf(stderr, "is said not to be readable: %s\n", name), g_failed++;
  for (const char *name : {"", " ", "two\nlines", "QQ\u6d4f\u89c8\u5668", "\u5fae\u4fe1", "\uce74\uce74\uc624\ud1a1",
                           "\u30df\u30e5\u30fc\u30b8\u30c3\u30af", "\u05d3\u05e4\u05d3\u05e4\u05df",
                           "\u0e40\u0e1a\u0e23\u0e32\u0e27", "Game \U0001f3ae"})
    if (can_be_read(name)) std::fprintf(stderr, "is said to be readable: %s\n", name), g_failed++;
}

void a_pid_that_is_given_out_again_is_another_program() {
  const ProcessorLook a = at(1000, 0, {{300, 1, 9, "old", 500}}), b = at(1010, 40, {{300, 1, 12, "new", 30}});
  const ProcessorShares s = between(a, b, kMe);
  SAME(names(s), "new");
  NEAR(s.use.programs[0].share, 30 / 80., 1e-9);
}

void nothing_to_go_by() {
  const ProcessorLook a = at(1000, 0, {{300, 1, 9, "x", 5}});
  for (const ProcessorShares &s : {between(a, a, kMe), between(a, {}, kMe), between({}, {}, kMe)})
    CHECK(s.use.programs.empty() && s.pids.empty() && s.use.whole == 0);
}

// Keeps two cores busy for so long
void work(double seconds) {
  std::atomic<double> sink{0};
  std::vector<std::thread> two;
  for (int i = 0; i < 2; i++)
    two.emplace_back([&] {
      double x = 1;
      for (const auto end = Clock::now() + std::chrono::duration<double>(seconds); Clock::now() < end;)
        for (int k = 0; k < 1000; k++) x = std::sqrt(x + k);
      sink = x;
    });
  for (auto &t : two) t.join();
}

void the_system_s_own_look(const char *self) {
#if defined(__APPLE__)
  (void)self;
  CHECK(processor_use(true).programs.empty());
#else
#if defined(_WIN32)
  const std::string again = "\"\"" + std::string(self) + "\" --work\"";  // (cmd takes the outer quotes off)
#else
  const std::string again = "\"" + std::string(self) + "\" --work";
#endif
  processor_use(true);
  int ended = -1;
  std::thread other([&] { ended = std::system(again.c_str()); });  // two cores for 3 s
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  const auto t0 = Clock::now();
  const ProcessorLook a = look_at_processor();
  work(1);
  const auto t1 = Clock::now();
  const ProcessorLook b = look_at_processor();
  std::printf("  a look at %zu programs: %.1f ms\n", b.programs.size(),
              std::chrono::duration<double, std::milli>(Clock::now() - t1).count());
  CHECK(!a.programs.empty() && a.all > 0 && a.idle > 0 && a.idle < a.all);
  const double cores = (b.all - a.all) / std::chrono::duration<double>(t1 - t0).count();
  NEAR(cores, std::thread::hardware_concurrency(), 0.1 * std::thread::hardware_concurrency() + 0.1);
  CHECK(b.idle >= a.idle && b.idle - a.idle <= (b.all - a.all) * 1.02);

  // what the two of this program have used, by the pid and by the file's name (a computer at work gives them less than all)
  double own = 0, others = 0;
  for (const auto &p : b.programs)
    for (const auto &was : a.programs)
      if (p.pid == was.pid && p.begun == was.begun && p.file == "desk_processor_tests")
        (p.pid == this_process() ? own : others) += p.used - was.used;
  std::printf("  two cores for a second: %.2f s, and %.2f s of the other\n", own, others);
  CHECK(own > 0.4 && own < 2.6);
  CHECK(others > 0.4 && others < 2.6);
  // neither is ever the busiest other program, whatever else runs here
  const ProcessorUse none = processor_use(false), u = processor_use(true);
  CHECK(none.whole == 0 && none.programs.empty());  // (that was only a look)
  other.join();
  SAME(ended, 0);
  CHECK(u.whole > 0 && u.whole <= 1 && u.programs.size() <= ProcessorUse::kMost);
  for (size_t i = 0; i < u.programs.size(); i++) {
    CHECK(u.programs[i].name != "desk_processor_tests");
    CHECK(u.programs[i].share > 0 && u.programs[i].share <= (i ? u.programs[i - 1].share : 1));
  }
  std::printf("  the processor: %.0f%% busy, the busiest other program %.0f%% of it\n", u.whole * 100,
              u.programs.empty() ? 0 : u.programs[0].share * 100);
#endif
}
}  // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string(argv[1]) == "--work") return work(3), 0;
  the_reckoning();
  no_more_than_four();
  what_has_ended_counts();
  which_names_can_be_shown();
  a_pid_that_is_given_out_again_is_another_program();
  nothing_to_go_by();
  the_system_s_own_look(argv[0]);
  return done("processor_tests");
}
