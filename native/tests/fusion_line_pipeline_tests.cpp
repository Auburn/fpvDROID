#include "fusion_line_pipeline.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>
namespace {
bool check(bool v,const char *s){if(!v)std::cerr<<"FAIL: "<<s<<'\n';return v;}
template <size_t N>
bool push(kp::FusionLineQueue<N> &queue, const kp::CompletedLine &row) {
  return queue.push(row, row.row_completion_time_estimate);
}
uint32_t px(uint8_t y){return static_cast<uint32_t>(y)|(static_cast<uint32_t>(y)<<8)|(static_cast<uint32_t>(y)<<16)|0xff000000u;}
bool test_registration_offset(){
  std::array<uint32_t,160>a{},b{};
  uint32_t state=0x12345678u;
  for(auto &v:a){state^=state<<13;state^=state>>17;state^=state<<5;v=px(static_cast<uint8_t>(state>>24));}
  b.fill(px(0));
  for(int x=0;x<157;x++)b[static_cast<std::size_t>(x+3)]=a[static_cast<std::size_t>(x)];
  auto r=kp::fusion::register_decoded_lines(a,b,{8,18.0f,0.75f});
  return check(r.valid,"shifted textured rows register")&&check(r.b_offset_pixels==3,"correct horizontal offset")&&
         check(r.overlap_width==144,"bounded common overlap")&&check(r.confidence>0.0f,"registration confidence");
}
bool test_ambiguous_line_rejected(){
  std::array<uint32_t,160>a{},b{};a.fill(px(128));b.fill(px(128));
  auto r=kp::fusion::register_decoded_lines(a,b);
  return check(!r.valid,"flat row has no unique horizontal registration");
}
bool test_pair_processing(){
  kp::FusionLineQueue<4> qa,qb;
  std::array<uint32_t,720>a{},b{};
  uint32_t state=0x9e3779b9u;
  for(auto &v:a){state^=state<<13;state^=state>>17;state^=state<<5;v=px(static_cast<uint8_t>(state>>24));}
  b.fill(px(0));for(int x=0;x<717;x++)b[static_cast<std::size_t>(x+3)]=a[static_cast<std::size_t>(x)];
  auto make=[](std::array<uint32_t,720>&p,double t){
    kp::CompletedLine l{};l.pixels=p.data();l.width=720;l.identity_valid=true;l.input_stream_generation=1;
    l.decoder_instance_generation=1;l.field_parity=0;l.picture_row=12;l.source_line_time_estimate=t;
    l.row_completion_time_estimate=t+0.0001;l.source_line_time_valid=true;l.row_completion_time_valid=true;
    l.samples_valid=true;l.hsync_locked=true;l.colour_valid=true;return l;
  };
  if(!check(push(qa, make(a,1.0))&&push(qb, make(b,1.0)),"queue paired rows"))return false;
  kp::FusionLinePairer<4> pairer(qa,qb,{0,0,1,0.00001,true});
  kp::FusionLinePair pair;
  if(!check(pairer.next(1.01,pair)==kp::FusionPairStatus::Pair,"pairer emits row pair"))return false;
  kp::fusion::RegionSelector selector({4,0.05f,2});
  selector.prepare(704);  // allocate selector state before the live row-processing path
  kp::fusion::FusionLineWorkspace workspace;
  std::array<uint32_t,720> output{};
  kp::fusion::FusionLineProcessResult result;
  const bool ok=kp::fusion::register_score_and_fuse_pair(pair,1.01,{}, {},selector,workspace,output,result);
  pairer.consume_pair();
  return check(ok&&result.valid,"registered quality-scored pair fuses")&&
         check(result.b_offset_pixels==3,"processor reports registration offset")&&
         check(result.output_width==704,"processor emits common registered overlap")&&
         check(result.selected_a_pixels + result.selected_b_pixels == 704,
               "per-source selected pixel counts cover the fused overlap");
}
bool test_unrelated_host_and_source_clock_epochs(){
  kp::FusionLineQueue<4> qa,qb;
  std::array<uint32_t,720>a{},b{};
  uint32_t state=0x6d2b79f5u;
  for(auto &v:a){state^=state<<13;state^=state>>17;state^=state<<5;v=px(static_cast<uint8_t>(state>>24));}
  b=a;
  auto make=[](std::array<uint32_t,720>&pixels,double source,double completion){
    kp::CompletedLine l{};l.pixels=pixels.data();l.width=720;l.identity_valid=true;
    l.input_stream_generation=1;l.decoder_instance_generation=1;l.field_parity=0;l.picture_row=12;
    l.source_line_time_estimate=source;l.row_completion_time_estimate=completion;
    l.source_line_time_valid=true;l.row_completion_time_valid=true;l.samples_valid=true;
    l.hsync_locked=true;l.colour_valid=true;return l;
  };
  // Receiver source clocks are around 1,000,000 s; host steady-clock arrivals are around 50 s.
  // A's source epoch is calibrated into B's domain, and both rows have a 0.5 ms comb-row delay.
  const auto row_a=make(a,1000000.0000,1000000.0005);
  const auto row_b=make(b,1000000.0001,1000000.0006);
  if(!check(qa.push(row_a,50.0005)&&qb.push(row_b,50.0006),
            "enqueue rows with unrelated source and host clock epochs"))return false;
  kp::FusionLinePairer<4> pairer(qa,qb,{0.0001,0.0,1000000.0,0.00001,true});
  kp::FusionLinePair pair;
  if(!check(pairer.next(50.002,pair)==kp::FusionPairStatus::Pair,
            "fresh host-arrival rows pair after source-clock calibration"))return false;
  if(!check(std::abs(pair.common_completion_time_a_s-1000000.0006)<1e-8 &&
            std::abs(pair.common_completion_time_b_s-1000000.0006)<1e-8,
            "completion timestamps share the calibrated B source-clock domain"))return false;
  kp::fusion::RegionSelector selector({4,0.05f,2});
  selector.prepare(704);
  kp::fusion::FusionLineWorkspace workspace;
  std::array<uint32_t,720> output{};
  kp::fusion::FusionLineProcessResult result;
  const bool ok=kp::fusion::register_score_and_fuse_pair(
      pair,50.002,{}, {},selector,workspace,output,result);
  pairer.consume_pair();
  return check(ok&&result.valid,
               "quality age gate accepts fresh rows across unrelated clock epochs")&&
         check(result.output_width==704,"registered overlap remains the output width");
}
bool test_holdover_is_not_trusted(bool hsync_locked){
  kp::FusionLineQueue<4> qa,qb;std::array<uint32_t,720>a{},b{};
  uint32_t state=77;for(auto &v:a){state=state*1664525u+1013904223u;v=px(static_cast<uint8_t>(state>>24));}b=a;
  auto make=[hsync_locked](std::array<uint32_t,720>&p){kp::CompletedLine l{};l.pixels=p.data();l.width=720;l.identity_valid=true;
    l.input_stream_generation=1;l.decoder_instance_generation=1;l.field_parity=0;l.picture_row=1;
    l.source_line_time_estimate=2;l.row_completion_time_estimate=2.0001;l.source_line_time_valid=true;
    l.row_completion_time_valid=true;l.samples_valid=true;l.holdover=true;l.hsync_locked=hsync_locked;l.colour_valid=true;return l;};
  push(qa, make(a));push(qb, make(b));kp::FusionLinePairer<4> pairer(qa,qb,{0,0,2,0.00001,true});
  kp::FusionLinePair pair;if(pairer.next(2.01,pair)!=kp::FusionPairStatus::Pair)return check(false,"pair exists");
  kp::fusion::RegionSelector selector;kp::fusion::FusionLineWorkspace workspace;std::array<uint32_t,720>out{};
  kp::fusion::FusionLineProcessResult result;
  const bool ok=kp::fusion::register_score_and_fuse_pair(pair,2.01,{}, {},selector,workspace,out,result);
  pairer.consume_pair();
  return check(!ok,"holdover rows are rejected regardless of hsync_locked flag");
}
}
int main(){return test_registration_offset()&&test_ambiguous_line_rejected()&&test_pair_processing()&&
  test_unrelated_host_and_source_clock_epochs()&&test_holdover_is_not_trusted(false)&&
  test_holdover_is_not_trusted(true)?0:1;}
