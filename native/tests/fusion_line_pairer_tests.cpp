#include "fusion_line_pairer.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
namespace {
bool check(bool v,const char *s){if(!v)std::cerr<<"FAIL: "<<s<<'\n';return v;}
template <size_t N>
bool push(kp::FusionLineQueue<N> &queue, const kp::CompletedLine &row, double arrival_time_s) {
  return queue.push(row, arrival_time_s);
}
template <size_t N>
bool push(kp::FusionLineQueue<N> &queue, const kp::CompletedLine &row) {
  // Simple fixtures use the configured completion timestamp as their synthetic host arrival.
  return queue.push(row, row.row_completion_time_estimate);
}
kp::CompletedLine line(std::array<uint32_t,720>&px,double t,int row,int parity=0,bool pal=false,bool vs=false,
                       uint64_t input=1,uint64_t decoder=1){
  kp::CompletedLine l{}; l.pixels=px.data();l.width=720;l.pal=pal;l.field_parity=parity;l.picture_row=row;
  l.input_stream_generation=input;l.decoder_instance_generation=decoder;l.identity_valid=true;
  l.source_line_time_estimate=t;l.row_completion_time_estimate=t+0.0002;
  l.source_line_time_valid=l.row_completion_time_valid=l.samples_valid=true;l.pal_v_switched=vs;return l;
}
bool test_pair_with_clock_offset_and_drift(){
  kp::FusionLineQueue<8>a,b;std::array<uint32_t,720>pa{},pb{};
  kp::FusionClockCalibration c{0.002,100.0,10.0,0.0001,true};
  for(int i=0;i<3;i++){double tb=1010.01+i*0.000064;double ta=(tb-0.002+0.001)/(1.0001);
    auto la=line(pa,ta,i),lb=line(pb,tb,i);
    if(!check(push(a, la, 10.010 + i * 0.000064) &&
              push(b, lb, 10.0101 + i * 0.000064),"push synthetic line"))return false;}
  kp::FusionLinePairer<8> p(a,b,c);
  kp::FusionLinePair pair;
  for(int i=0;i<3;i++){auto s=p.next(10.02+i*0.000064,pair);
    if(!check(s==kp::FusionPairStatus::Pair,"offset/drift corrected pair"))return false;
    if(!check(std::abs(pair.skew_s)<0.0002,"pair skew inside calibration uncertainty"))return false;
    p.consume_pair();}
  return check(p.next(10.1,pair)==kp::FusionPairStatus::NeedMore,"empty queues return immediately");
}
bool test_mismatch_and_skew_drop(){
  kp::FusionLineQueue<8>a,b;std::array<uint32_t,720>px{};
  auto la=line(px,1.0,4,0,false,false), lb=line(px,1.0001,5,0,false,false);
  push(a, la);push(b, lb);kp::FusionLinePairer<8> p(a,b,{0,0,0,0,true});
  kp::FusionLinePair out;
  if(!check(p.next(1.01,out)==kp::FusionPairStatus::DroppedMismatch,"row identity mismatch rejected"))return false;
  a.clear_consumer(); b.clear_consumer();
  la=line(px,2.0,5);lb=line(px,2.01,5);push(a, la);push(b, lb);
  return check(p.next(2.02,out)==kp::FusionPairStatus::DroppedSkew,"excessive timestamp skew rejected");
}
bool test_standard_parity_vswitch_and_generation_are_not_crossmatched(){
  kp::FusionLineQueue<8>a,b;std::array<uint32_t,720>px{};
  push(a, line(px,3.0,7,0,true,true,11,4));push(b, line(px,3.0001,7,0,true,false,12,8));
  kp::FusionLinePairer<8> p(a,b,{0,0,0,0,true});kp::FusionLinePair out;
  if(!check(p.next(3.01,out)==kp::FusionPairStatus::DroppedMismatch,"PAL V-switch mismatch rejected"))return false;
  a.clear_consumer();b.clear_consumer();
  push(a, line(px,3.02,7,1,true,true,11,4));push(b, line(px,3.0201,7,0,true,true,12,8));
  return check(p.next(3.03,out)==kp::FusionPairStatus::DroppedMismatch,"field parity mismatch rejected");
}
bool test_video_standard_and_width_mismatches_are_rejected() {
  kp::FusionLineQueue<4> a, b;
  std::array<uint32_t, 720> pixels_a{}, pixels_b{};
  auto pal = line(pixels_a, 7.0, 12, 0, true, false);
  auto ntsc = line(pixels_b, 7.0001, 12, 0, false, false);
  if (!check(push(a, pal) && push(b, ntsc), "enqueue PAL/NTSC mismatch")) return false;
  kp::FusionLinePairer<4> pairer(a, b, {0.0, 0.0, 0.0, 0.0, true});
  kp::FusionLinePair pair;
  if (!check(pairer.next(7.01, pair) == kp::FusionPairStatus::DroppedMismatch,
             "PAL and NTSC rows are never paired")) return false;

  a.clear_consumer();
  b.clear_consumer();
  auto narrow = line(pixels_a, 8.0, 13);
  auto full = line(pixels_b, 8.0001, 13);
  narrow.width = 640;
  if (!check(push(a, narrow) && push(b, full), "enqueue width mismatch")) return false;
  return check(pairer.next(8.01, pair) == kp::FusionPairStatus::DroppedMismatch,
               "different decoded row widths are never paired");
}

bool test_queue_is_bounded_and_validates_input(){
  kp::FusionLineQueue<3>q;std::array<uint32_t,720>px{};
  auto l=line(px,4.0,0);
  if(!check(push(q, l, 4.001)&&push(q, l, 4.002)&&push(q, l, 4.003),"queue accepts configured capacity"))return false;
  if(!check(q.high_watermark()==3,"queue records maximum observed occupancy"))return false;
  if(!check(!push(q, l, 4.004)&&q.overflow_count()==1,"full queue rejects newest without blocking"))return false;
  if(!check(q.last_overflow_time_ns()==4004000000LL,"queue records host monotonic time of latest overflow"))return false;
  kp::CompletedLine bad{};if(!check(!push(q, bad)&&q.invalid_count()==1,"invalid rows rejected"))return false;
  q.clear_consumer();
  if(!check(q.size()==0,"consumer clear empties queue"))return false;
  // A regressing timestamp within one generation must not poison chronological pairing.
  auto later=line(px,4.001,1);
  auto earlier=line(px,4.0005,2);
  if(!check(push(q, later)&&!push(q, earlier)&&q.invalid_count()==2,
            "out-of-order source timestamp rejected"))return false;
  // Decoder/input generations may restart their local steady-clock epoch.
  auto restarted=line(px,0.001,0,0,false,false,2,1);
  if(!check(push(q, restarted),"timestamp epoch reset on generation change"))return false;
  kp::FusionLineQueue<2> full;
  auto t1=line(px,1.0,0),t2=line(px,2.0,1),t3=line(px,3.0,2),regressed=line(px,2.5,3);
  if(!check(push(full, t1)&&push(full, t2)&&!push(full, t3),"overflow row is observed but not queued"))return false;
  full.clear_consumer();
  return check(!push(full, regressed),"timestamp regression behind an overflowed row rejected");
}
bool test_generation_change_flushes_both_queues(){
  kp::FusionLineQueue<8>a,b;std::array<uint32_t,720>px{};
  push(a, line(px,5.0,0,0,false,false,1,1));push(b, line(px,5.0001,0,0,false,false,2,1));
  kp::FusionLinePairer<8> p(a,b,{0,0,0,0,true});kp::FusionLinePair pair;
  if(!check(p.next(5.01,pair)==kp::FusionPairStatus::Pair,"initial generation pair"))return false;
  p.consume_pair();
  push(a, line(px,5.02,1,0,false,false,3,1));
  push(b, line(px,5.0201,1,0,false,false,2,1));
  if(!check(p.next(5.03,pair)==kp::FusionPairStatus::DroppedMismatch,"input generation change flushes pending rows"))return false;
  if(!check(a.size()==0&&b.size()==0,"generation boundary clears both queues"))return false;
  // The other stream can restart after the first side's boundary was observed.
  // Its first row must trigger one more flush; only the following stable pair is usable.
  push(a, line(px,5.04,2,0,false,false,3,2));push(b, line(px,5.0401,2,0,false,false,3,2));
  if(!check(p.next(5.05,pair)==kp::FusionPairStatus::DroppedMismatch,
            "second stream generation change flushes its first new row"))return false;
  if(!check(a.size()==0&&b.size()==0,"second generation boundary clears both queues"))return false;
  push(a, line(px,5.06,3,0,false,false,3,2));push(b, line(px,5.0601,3,0,false,false,3,2));
  if(!check(p.next(5.07,pair)==kp::FusionPairStatus::Pair,
            "stable rows pair after both generation boundaries"))return false;
  p.consume_pair();
  push(a, line(px,5.08,4,0,false,false,4,3));push(b, line(px,5.0801,4,0,false,false,4,3));
  return check(p.next(5.09,pair)==kp::FusionPairStatus::DroppedMismatch,
               "simultaneous input and decoder generation change flushes once");
}
bool test_generation_change_is_signalled_when_new_row_overflows(){
  kp::FusionLineQueue<2> a,b; std::array<uint32_t,720> px{};
  // Fill both queues with rows from the currently paired generations.
  push(a, line(px,10.0,0,0,false,false,1,1));
  push(a, line(px,10.0001,1,0,false,false,1,1));
  push(b, line(px,10.0,0,0,false,false,2,1));
  push(b, line(px,10.0001,1,0,false,false,2,1));
  kp::FusionLinePairer<2> p(a,b,{9.0,0.0,1.0,0.0,true});
  // The generation boundary is observed, but its first row cannot enter the full queue.
  if(!check(!push(a, line(px,1.0,0,0,false,false,3,1)) && a.overflow_count()==1,
            "new generation row may overflow")) return false;
  kp::FusionLinePair out;
  if(!check(p.next(10.01,out)==kp::FusionPairStatus::DroppedMismatch,
            "out-of-band generation epoch flushes stale queued rows")) return false;
  if(!check(a.size()==0 && b.size()==0,"both queues flushed on dropped boundary row")) return false;
  // A subsequent row from the new generation can pair with a fresh row from the unchanged peer.
  if(!check(push(a, line(px,1.001,2,0,false,false,3,1), 10.0012) &&
            push(b, line(px,10.001,2,0,false,false,2,1), 10.0013),"post-boundary rows accepted")) return false;
  return check(p.next(10.01,out)==kp::FusionPairStatus::Pair,
               "stable rows pair after overflowed generation boundary");
}

bool test_invalid_first_row_still_signals_generation_change(){
  kp::FusionLineQueue<4> a,b; std::array<uint32_t,720> px{};
  if(!check(push(a, line(px,6.0,0,0,false,false,1,1)) &&
            push(b, line(px,6.0001,0,0,false,false,2,1)),
            "enqueue old-generation rows")) return false;
  kp::FusionLinePairer<4> p(a,b,{0,0,0,0,true});
  // The decoder reports its new generation before it can produce a valid completed row.
  // This callback must still invalidate the old queued rows.
  auto invalid_restart = line(px,0.001,0,0,false,false,3,1);
  invalid_restart.identity_valid = false;
  invalid_restart.pixels = nullptr;
  if(!check(!push(a, invalid_restart), "malformed restart row is rejected")) return false;
  kp::FusionLinePair pair;
  if(!check(p.next(6.01,pair)==kp::FusionPairStatus::DroppedMismatch,
            "generation change is observed before payload validation")) return false;
  return check(a.size()==0 && b.size()==0,
               "malformed restart callback flushes both old queues");
}

bool test_generation_change_invalidates_inflight_pair(){
  kp::FusionLineQueue<4> a,b; std::array<uint32_t,720> px{};
  push(a, line(px,1.0,0,0,false,false,1,1));
  push(b, line(px,1.0001,0,0,false,false,2,1));
  kp::FusionLinePairer<4> p(a,b,{0,0,0,0,true});
  kp::FusionLinePair pair;
  if(!check(p.next(1.01,pair)==kp::FusionPairStatus::Pair,
            "initial pair is borrowed for processing")) return false;
  // A decoder restart arrives while the consumer still owns the borrowed pair.
  if(!check(push(a, line(px,0.001,0,0,false,false,3,1)),
            "new generation can enqueue while pair is pending")) return false;
  if(!check(!p.consume_pair(),
            "release rejects pair that crossed a generation boundary")) return false;
  return check(a.size()==0 && b.size()==0,
               "release-time generation check flushes both queues");
}
bool test_invalid_calibration_and_stale_rows(){
  kp::FusionLineQueue<4>a,b;std::array<uint32_t,720>px{};
  push(a, line(px,1.0,0));push(b, line(px,1.0,0));
  kp::FusionLinePair p0;
  kp::FusionLinePairer<4> bad(a,b,{0,0,0,0,false});
  if(!check(bad.next(1.01,p0)==kp::FusionPairStatus::InvalidClock,"uncalibrated clock rejected"))return false;
  kp::FusionLinePairer<4> stale(a,b,{0,0,0,0,true},{0.0015,0.0005,0.0001});
  return check(stale.next(2.0,p0)==kp::FusionPairStatus::DroppedSkew,"stale rows rejected");
}
bool test_comb_delayed_source_time_is_not_mistaken_for_stale_completion(){
  std::array<uint32_t,720> px{};
  kp::FusionLineQueue<4> a,b;
  auto la=line(px,0.900,0), lb=line(px,0.9001,0);
  la.row_completion_time_estimate=1.0002;
  lb.row_completion_time_estimate=1.0003;
  if(!check(push(a, la)&&push(b, lb),"enqueue comb-delayed but recently completed rows"))return false;
  kp::FusionLinePairer<4> p(a,b,{0,0,0,0,true});
  kp::FusionLinePair pair;
  if(!check(p.next(1.01,pair)==kp::FusionPairStatus::Pair,
            "old source-line origin is allowed when completed rows are fresh"))return false;
  if(!check(std::abs(pair.skew_s)<0.0002,
            "comb delay does not alter source-line correspondence skew"))return false;
  return check(p.consume_pair(),"comb-delayed pair releases normally");
}
bool test_callback_arrival_freshness_is_enforced(){
  std::array<uint32_t,720> px{};
  {
    kp::FusionLineQueue<4> a,b;
    auto la=line(px,1.0,0), lb=line(px,1001.0001,0);
    la.row_completion_time_estimate=1.0002;
    lb.row_completion_time_estimate=1001.0003; // B's receiver-local clock is far from host time
    if(!check(push(a, la, 1.0002) && push(b, lb, 1.0201),"enqueue future-arrival test rows"))return false;
    kp::FusionLinePairer<4> p(a,b,{0,0,0,0,true});
    kp::FusionLinePair pair;
    if(!check(p.next(1.01,pair)==kp::FusionPairStatus::DroppedSkew,
              "future host arrival rejects otherwise matching source times"))return false;
    if(!check(a.size()==1&&b.size()==0,
              "only the row with the future host arrival is evicted"))return false;
  }
  {
    kp::FusionLineQueue<4> a,b;
    auto la=line(px,1.0,0), lb=line(px,1001.0001,0);
    la.row_completion_time_estimate=1.0002;
    lb.row_completion_time_estimate=1001.0003;
    if(!check(push(a, la, 1.0002) && push(b, lb, 1.0003),"enqueue stale-arrival test rows"))return false;
    kp::FusionLinePairer<4> p(a,b,{0,0,0,0,true});
    kp::FusionLinePair pair;
    if(!check(p.next(1.2,pair)==kp::FusionPairStatus::DroppedSkew,
              "stale host arrivals reject old completed rows"))return false;
    return check(a.size()==0&&b.size()==0,"both stale completed rows are evicted");
  }
  return true;
}
}
int main(){
 if(!test_pair_with_clock_offset_and_drift()||!test_mismatch_and_skew_drop()||
    !test_video_standard_and_width_mismatches_are_rejected()||
    !test_standard_parity_vswitch_and_generation_are_not_crossmatched()||
    !test_queue_is_bounded_and_validates_input()||!test_generation_change_flushes_both_queues()||
    !test_generation_change_is_signalled_when_new_row_overflows()||
    !test_invalid_first_row_still_signals_generation_change()||
    !test_generation_change_invalidates_inflight_pair()||!test_invalid_calibration_and_stale_rows()||
    !test_callback_arrival_freshness_is_enforced()||
    !test_comb_delayed_source_time_is_not_mistaken_for_stale_completion())return 1;
 std::cout<<"Fusion line-pairer tests passed\n";return 0;
}
