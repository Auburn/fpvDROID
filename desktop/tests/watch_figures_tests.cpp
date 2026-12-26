// What is made of one status poll after another (app/radio_status.h): the figures of the info section
// (app/watch_figures.h) and the rule behind the "can't keep up" advice (app/keeping_up.h), at the edges of their
// figures. The Android app's WatchFiguresTest and KeepingUpTest.
#include "app/watch_figures.h"

#include <functional>

#include "app/info_place.h"
#include "app/keeping_up.h"
#include "checks.h"

using namespace kp::desk;

namespace {
constexpr int64_t kWindow = WatchFigures::kWindowMs;

// ---------------------------------------------------------------------------------------- the pictures by their names
void every_picture_is_known_by_its_name() {
  for (int i = 0; i <= static_cast<int>(VideoStd::Hdz1080p30); i++) {
    const auto s = static_cast<VideoStd>(i);
    CHECK(video_std_named(info(s).title) == s);
    CHECK(info(s).hdzero == (i >= 2));
  }
  CHECK(video_std_named("HDZero 960x720p60") == VideoStd::Hdz720p60 && !video_std_named("") &&
        !video_std_named("SECAM"));
}

// ---------------------------------------------------------------------------------------- a share of the last window
void a_share_is_of_what_the_window_added() {
  RecentShare s(kWindow);
  CHECK(!s.update(1000, 0, 0));  // the first count has nothing to be measured from
  NEAR(s.update(2000, 0, 250), 1.0, 1e-12);
  NEAR(s.update(2800, 200, 500), 0.9, 1e-12);  // 1800 of 2000
  RecentShare still(kWindow);
  still.update(5, 5, 0);
  CHECK(!still.update(5, 5, 250));  // nothing came, nothing was lost
}

void what_is_older_than_the_window_no_longer_counts() {
  RecentShare s(kWindow);
  s.update(0, 0, 0);
  NEAR(s.update(100, 100, 250), 0.5, 1e-12);  // a bad quarter of a second
  int64_t t = 250, good = 100;
  while (t < kWindow) {  // ... stays in the share, ever smaller, for as long as the window reaches back to it
    t += 250;
    good += 100;
    NEAR(s.update(good, 100, t), static_cast<double>(good) / static_cast<double>(good + 100), 1e-12);
  }
  NEAR(s.update(good + 100, 100, t + 250), 1.0, 1e-12);  // measured from the count after it: clean
}

void a_count_gone_down_or_not_heard_of_for_a_window_starts_over() {
  RecentShare s(kWindow);
  s.update(1000, 50, 0);
  NEAR(s.update(1050, 100, 250), 0.5, 1e-12);
  CHECK(!s.update(10, 0, 500));  // the adapter was opened again: its counts begin at 0
  NEAR(s.update(20, 0, 750), 1.0, 1e-12);
  CHECK(!s.update(5000, 4000, 750 + kWindow + 1));  // nobody polled for longer than the window
  NEAR(s.update(5010, 4000, 1000 + kWindow + 1), 1.0, 1e-12);
  s.clear();
  CHECK(!s.update(5020, 4000, 1250 + kWindow + 1));
}

void a_mean_is_of_the_polls_of_the_window() {
  RecentMean m(kWindow);
  NEAR(m.update(1.0, 0), 1.0, 1e-9);
  NEAR(m.update(0.5, 250), 0.75, 1e-9);
  NEAR(m.update(0.2, 250 + kWindow), 0.2, 1e-9);  // the first two are out
  m.clear();
  NEAR(m.update(0.4, 300 + kWindow), 0.4, 1e-9);
}

// ---------------------------------------------------------------------------------------- a watch's figures
using More = std::function<void(RadioStatus &)>;
RadioStatus analog(int64_t banks, int64_t lost, double lock, bool locked = true, const More &more = {}) {
  RadioStatus st;
  st.mode = RadioStatus::Mode::Watch;
  st.watch_hz = 5769.2e6;
  st.banks = banks, st.stream_dropped = lost;
  st.snr_db = 27;
  st.video.locked = locked, st.video.lock = lock;
  if (locked) st.video.std = "NTSC";
  if (more) more(st);
  return st;
}

// blocks decoded so far, bad of them received corrupt
RadioStatus hdzero(int64_t blocks, int64_t bad) {
  RadioStatus st;
  st.mode = RadioStatus::Mode::Watch;
  st.hdzero = true;
  st.watch_hz = 5800e6;
  st.snr_db = 21;
  st.video.locked = true, st.video.lock = 1, st.video.std = "HDZero 720p60";
  st.antennas = {DiversityChoice::Combine, 0, 21, 17, 0};
  st.hdz_blocks = {blocks, bad};
  return st;
}

void an_analog_watch_says_its_lines_locked_and_its_streams_blocks() {
  WatchFigures f;
  const WatchInfo first = f.update(analog(1000, 0, 0.9), "R4", 5769, 0);
  SAME(first.channel + " " + std::to_string(first.mhz) + " " + first.format, "R4 5769 NTSC");
  SAME(first.snr_a, std::optional(27.0));
  SAME(first.lock_percent, std::optional(90));
  SAME(first.load, std::optional(0));
  CHECK(!first.offset_mhz && !first.usb2 && !first.snr_b && !first.using_antenna && !first.corrupt &&
        !first.usb_percent && !first.rate_msps && !first.fell_back && !first.gain_db && !first.hdzero);
  // the stream lost 10 blocks of 1000; of the two polls' lines 80 % were locked
  const WatchInfo next = f.update(analog(1990, 10, 0.7), "R4", 5769, 250);
  SAME(next.usb_percent, std::optional(99));
  SAME(next.lock_percent, std::optional(80));
  // another channel: what the last one counted is no measure of it, with a clear() between or not
  const WatchInfo other = f.update(analog(3000, 500, 1.0), "R5", 5806, 500);
  CHECK(!other.usb_percent);
  SAME(other.lock_percent, std::optional(100));
  f.clear();
  CHECK(!f.update(analog(4000, 500, 1.0), "R5", 5806, 750).usb_percent);
  RadioStatus hdz = analog(4100, 500, 1.0);  // the same channel as HDZero: another watch
  hdz.hdzero = true;
  CHECK(!f.update(hdz, "R5", 5806, 1000).usb_percent);
}

void no_picture_locked_has_no_format_and_its_lines_are_not_locked() {
  const WatchInfo i = WatchFigures().update(analog(1000, 0, 0.04, false), "", 5772, 0);
  CHECK(i.channel.empty() && i.mhz == 5772 && i.format.empty());
  SAME(i.lock_percent, std::optional(4));
}

void two_antennas_each_have_their_figure_and_best_says_which_is_in_use() {
  const auto with = [](std::optional<RadioStatus::Antennas> antennas) {
    return WatchFigures().update(analog(1, 0, 1, true, [&](auto &st) { st.antennas = antennas; }), "R4", 5769, 0);
  };
  const WatchInfo best = with({{DiversityChoice::Best, 1, 24, 19, 26}}),
                  combine = with({{DiversityChoice::Combine, 0, 24, 19, 26}}), one = with(std::nullopt);
  CHECK(best.snr_a == 24.0 && best.snr_b == 19.0 && best.using_antenna == 1);
  CHECK(combine.snr_a == 24.0 && combine.snr_b == 19.0 && !combine.using_antenna);
  CHECK(one.snr_a == 27.0 && !one.snr_b && !one.using_antenna);  // one path: the watch's own figure is antenna A's
}

void an_hdzero_watch_says_its_blocks_received_corrupt() {
  WatchFigures f;
  const WatchInfo first = f.update(hdzero(21600, 0), "F4", 5800, 0);
  SAME(first.format, "HDZero 720p60");
  CHECK(first.hdzero && !first.corrupt && !first.lock_percent);  // none counted yet, and no lines on HDZero
  // 15 frames more, 540 of their blocks corrupt: 1 in 600
  NEAR(f.update(hdzero(16 * 21600, 540), "F4", 5800, 250).corrupt, 540.0 / (15 * 21600), 1e-12);
  CHECK(!f.update(hdzero(21600, 0), "F4", 5800, 500).corrupt);  // a new watch counts from 0 again
  NEAR(f.update(hdzero(2 * 21600, 0), "F4", 5800, 750).corrupt, 0, 0);
  CHECK(!f.update(hdzero(2 * 21600, 0), "F4", 5800, 3000).corrupt);  // no picture lately
  WatchFigures off;  // hiding off: nothing judged
  off.update(hdzero(0, 0), "F4", 5800, 0);
  CHECK(!off.update(hdzero(0, 0), "F4", 5800, 250).corrupt);
}

void the_vtxs_offset_is_where_the_radio_measures_it_less_the_channel() {
  WatchFigures f;
  const auto at = [&](std::optional<double> mhz, int64_t t) {
    return f.update(analog(1, 0, 1, true, [&](auto &st) { st.carrier_mhz = mhz; }), "R4", 5769, t).offset_mhz;
  };
  CHECK(!at(std::nullopt, 0));
  NEAR(at(5770.4, 250), 1.4, 1e-9);
  NEAR(at(5770.0, 500), 1.2, 1e-9);        // a mean of the window
  NEAR(at(std::nullopt, 750), 1.2, 1e-9);  // a poll with no measure leaves it
  NEAR(at(5768.5, 2700), -0.5, 1e-9);
  CHECK(!at(std::nullopt, 4800));
  RadioStatus hdz = hdzero(0, 0);
  hdz.carrier_mhz = 5800.12;
  NEAR(f.update(hdz, "F4", 5800, 6000).offset_mhz, 0.12, 1e-9);
}

void the_rate_is_said_whatever_it_is_and_the_gain_only_when_automatic() {
  WatchFigures f;
  const WatchInfo plain =
      f.update(analog(1, 0, 1, true, [](auto &st) { st.watch_msps = 40, st.gain_db = 30, st.load = 0.46; }), "R4", 5769, 0);
  CHECK(plain.rate_msps == 40 && !plain.fell_back && !plain.gain_db && plain.load == 46 && plain.usb2);
  const WatchInfo fell = f.update(analog(1, 0, 1, true,
                                         [](auto &st) {
                                           st.usb3 = st.fallback = st.gain_auto = true;
                                           st.watch_msps = 20, st.gain_db = 29.6, st.load = 0.91;
                                         }),
                                  "R4", 5769, 250);
  CHECK(fell.rate_msps == 20 && fell.fell_back && fell.gain_db == 30 && fell.load == 91 && !fell.usb2);
  // HDZero is at 40 all the same
  RadioStatus at_40 = hdzero(0, 0);
  at_40.usb3 = at_40.fallback = true, at_40.watch_msps = 40;
  const WatchInfo hdz = f.update(at_40, "F4", 5800, 500);
  CHECK(hdz.rate_msps == 40 && !hdz.fell_back);
}

void each_figure_turns_amber_then_red_where_it_should() {
  const auto of = [](auto level, auto... at) { return std::vector<Level>{level(at)...}; };
  using enum Level;
  SAME(of(levels::lock, 90, 89, 50, 49), (std::vector{Ok, Low, Low, Bad}));
  SAME(of(levels::corrupt, 0.009, 0.01, 0.099, 0.1), (std::vector{Ok, Low, Low, Bad}));
  SAME(of(levels::usb, 100, 98, 95, 94), (std::vector{Ok, Low, Low, Bad}));
  SAME(of(levels::load, 84, 85, 95), (std::vector{Ok, Low, Bad}));
  SAME(of(levels::offset, 1.9, 2.0, -2.4), (std::vector{Ok, Low, Low}));
}

// ---------------------------------------------------------------------------------------- keeping up
struct Keeping {
  std::vector<std::string> said;
  KeepingUp k{[this](const std::string &s) { said.push_back(s); }};
  bool at(int64_t now, int64_t queued = 0, double load = 0.3, int64_t late_busy = 0, bool watching = true) {
    RadioStatus st;
    st.queue_dropped = queued;
    st.load = load;
    st.late_busy = late_busy;
    return k.update(st, watching, now);
  }
};

void a_block_lost_in_the_queues_says_it_at_once_and_for_a_while() {
  Keeping k;
  CHECK(!k.at(0));
  CHECK(k.at(1000, 1));
  CHECK(k.at(1000 + KeepingUp::kHoldMs - 1, 1));
  CHECK(!k.at(1000 + KeepingUp::kHoldMs, 1));
}

void a_thread_over_full_load_says_it_at_once_and_for_a_while() {
  Keeping k;
  CHECK(!k.at(0, 0, KeepingUp::kFullLoad));  // at the line is not over it
  CHECK(k.at(1000, 0, KeepingUp::kFullLoad + 0.01));
  CHECK(k.at(1000 + KeepingUp::kHoldMs - 1));
  CHECK(!k.at(1000 + KeepingUp::kHoldMs));
}

void blocks_lost_while_busy_say_it_while_the_radio_counts_enough() {
  Keeping k;
  CHECK(!k.at(0, 0, 0.3, KeepingUp::kLateBlocks - 1));
  CHECK(k.at(250, 0, 0.3, KeepingUp::kLateBlocks));
  CHECK(!k.at(500, 0, 0.3, KeepingUp::kLateBlocks - 1));  // not held: how long they count is the radio's window
}

void outside_a_watch_nothing_is_said_nor_held_over() {
  Keeping k;
  CHECK(!k.at(0, 3, 1.0, 10, false));
  CHECK(!k.at(250, 3));  // the queues' count moved on meanwhile: those were not lost by the watch that follows
}

void a_reopened_radios_queues_count_from_zero_again() {
  Keeping k;
  CHECK(!k.at(0, 5, 0.3, 0, false));
  CHECK(!k.at(250, 1));  // fewer than it last had: nothing new as far as it can tell
  k.k.radio_up();
  CHECK(!k.at(500, 0));
  CHECK(k.at(500 + KeepingUp::kStartMs, 1));
}

void what_is_lost_as_the_radio_starts_says_nothing() {
  Keeping k;
  k.k.radio_up();
  CHECK(!k.at(1000, 1646));  // the threads that take the blocks were not there yet
  CHECK(!k.at(1000 + KeepingUp::kStartMs - 1, 1700));
  CHECK(!k.at(1000 + KeepingUp::kStartMs, 1700));  // nor later: none has been lost since
  CHECK(k.at(1250 + KeepingUp::kStartMs, 1701));
  Keeping busy;  // a thread with too much to do is that from the beginning
  busy.k.radio_up();
  CHECK(busy.at(1000, 0, 0.99));
}

void each_change_goes_to_the_log_once() {
  Keeping k;
  k.at(0);
  k.at(250, 0, 0.3, 3);
  k.at(500, 0, 0.3, 4);
  k.at(750);
  const auto line = [](const char *up, int late) {
    return std::string("can't keep up: advice ") + up + " (busier thread 30%, lost in the app's queues 0, by the " +
           "adapter's stream while busy lately " + std::to_string(late) + ")";
  };
  SAME(k.said, (std::vector{line("up", 3), line("down", 0)}));
}

void which_thread_filled_up_is_kept_while_the_advice_is_up() {
  KeepingUp k({});
  RadioStatus st;
  st.load = 0.99;
  st.demod_busiest = true;
  CHECK(k.update(st, true, 0) && k.demod_filled());
  st.load = 0.3;  // the weak signal that filled it is gone
  st.demod_busiest = false;
  CHECK(k.update(st, true, 1000) && k.demod_filled());
  CHECK(!k.update(st, true, 9000));
  k.update(st, true, 9250);
  CHECK(!k.demod_filled());
}
}  // namespace

int main() {
  every_picture_is_known_by_its_name();
  a_share_is_of_what_the_window_added();
  what_is_older_than_the_window_no_longer_counts();
  a_count_gone_down_or_not_heard_of_for_a_window_starts_over();
  a_mean_is_of_the_polls_of_the_window();
  an_analog_watch_says_its_lines_locked_and_its_streams_blocks();
  no_picture_locked_has_no_format_and_its_lines_are_not_locked();
  two_antennas_each_have_their_figure_and_best_says_which_is_in_use();
  an_hdzero_watch_says_its_blocks_received_corrupt();
  the_vtxs_offset_is_where_the_radio_measures_it_less_the_channel();
  the_rate_is_said_whatever_it_is_and_the_gain_only_when_automatic();
  each_figure_turns_amber_then_red_where_it_should();
  a_block_lost_in_the_queues_says_it_at_once_and_for_a_while();
  a_thread_over_full_load_says_it_at_once_and_for_a_while();
  blocks_lost_while_busy_say_it_while_the_radio_counts_enough();
  outside_a_watch_nothing_is_said_nor_held_over();
  a_reopened_radios_queues_count_from_zero_again();
  what_is_lost_as_the_radio_starts_says_nothing();
  each_change_goes_to_the_log_once();
  which_thread_filled_up_is_kept_while_the_advice_is_up();
  return done("watch_figures_tests");
}
