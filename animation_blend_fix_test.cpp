#include "animation_blend_fix.cpp"
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <vector>
using namespace jo_blend;
static void __cdecl TestSlerp(const float*a,const float*b,float w,float*out){
 float dot=0;for(int i=0;i<4;++i)dot+=a[i]*b[i];float sign=dot<0?-1.f:1.f;dot=std::min(1.f,std::abs(dot));
 float x=1-w,y=w;if(1-dot>.01f){float t=std::acos(dot);x=std::sin((1-w)*t)/std::sin(t);y=std::sin(w*t)/std::sin(t);}
 for(int i=0;i<4;++i)out[i]=x*a[i]+sign*y*b[i];
}
static void __cdecl TestEvent(const Track*t,Event*out){
 float frame=t->phase*Read<uint32_t>(t->clip+0xc)/Read<uint32_t>(t->clip+0x38);
 auto* e=(const Event*)Read<uintptr_t>(t->clip+0x40);size_t i=size_t(frame);float w=frame-i;
 for(int j=0;j<5;++j)out->v[j]=e[i].v[j]*(1-w)+e[i+1].v[j]*w;
 out->mask=e[i].mask;if(t->flags&0x10000){out->v[0]=out->v[1]=out->v[2]=0;out->mask=0;}
}
struct Clip{
 std::vector<unsigned char> data;Track track{};
 bool Load(const std::filesystem::path& p){
  std::ifstream in(p,std::ios::binary|std::ios::ate);if(!in)return false;
  auto size=in.tellg();if(size<80||size>500000)return false;
  data.resize(size_t(size));in.seekg(0);in.read((char*)data.data(),size);if(!in)return false;
  uintptr_t base=(uintptr_t)data.data();
  auto fix=[&](size_t at){if(at+4>data.size())return false;auto off=Read<uint32_t>(base+at);if(off>=data.size())return false;uintptr_t ptr=base+off;std::memcpy(data.data()+at,&ptr,4);return true;};
  if(!fix(0x1c)||!fix(0x40))return false;
  auto off=Read<uintptr_t>(base+0x1c)-base;
  for(size_t i=0;i<19;++i)if(!fix(off+i*12+4)||!fix(off+i*12+8))return false;
  track={base,0,0,Read<uint32_t>(base+0x10)&0xffff};return ValidTrack(track);
 }
};
int main(int argc,char**argv){
 if(argc!=2)return 1;sampleSlerp=TestSlerp;sampleEvent=TestEvent;
 std::array<Clip,std::size(kMovementNames)> clips;
 size_t samples=0,pairs=0;
 for(size_t i=0;i<clips.size();++i){
  if(!clips[i].Load(std::filesystem::path(argv[1])/kMovementNames[i])){std::printf("LOAD %s\n",kMovementNames[i]);return 2;}
  for(int k=0;k<100;++k){auto t=clips[i].track;t.phase=k/100.f;
   for(size_t j=0;j<19;++j){Quat q{};if(!SampleQuat(t,j,q)){std::printf("SAMPLE %s %d %zu\n",kMovementNames[i],k,j);return 3;}++samples;}}
 }
 Frozen snap;
 for(size_t i=0;i<clips.size();++i)for(size_t j=0;j<clips.size();++j){
  if(i==j)continue;auto a=clips[i].track,b=clips[j].track;a.phase=.37f;b.phase=.91f;
  for(float w:{.1f,.4f,.9f}){
   if(!Capture(snap,a,b,w)){std::printf("PAIR %s %s\n",kMovementNames[i],kMovementNames[j]);return 4;}
   Event ea{},eb{};TestEvent(&a,&ea);TestEvent(&b,&eb);
   for(int z=0;z<5;++z)if(std::abs(snap.events[0].v[z]-(ea.v[z]*(1-w)+eb.v[z]*w))>1e-5f)return 5;
   if(snap.events[0].mask||!ValidTrack(snap.Source()))return 6;
   ++pairs;
  }
 }
 if(!Capture(snap,clips[0].track,clips[1].track,.4f))return 7;
 for(int i=0;i<2000;++i){auto a=snap.Source(),b=clips[i%clips.size()].track;b.phase=(i%99)/100.f;
  Event prev=snap.events[0],next{};TestEvent(&b,&next);float w=i%2?1.f/10:1.f/15;
  if(!Capture(snap,a,b,w))return 8;
  for(int z=0;z<5;++z)if(std::abs(snap.events[0].v[z]-(prev.v[z]*(1-w)+next.v[z]*w))>1e-5f)return 9;
 }
 // Verify logical state tracking independent of the native animation pose.
 auto w=MixStates(OneState(1),7,.5f);
 if(std::abs(w[1]-.5f)>1e-6f||std::abs(w[7]-.5f)>1e-6f)return 11;
 if(AdaptiveTicks(15,w[1])!=8||AdaptiveTicks(15,w[5])!=15||AdaptiveTicks(10,w[1])!=5)return 12;
 w=MixStates(w,5,.5f);
 if(w[1]!=.25f||w[7]!=.25f||w[5]!=.5f||w[3]!=0)return 13;
 if(AdaptiveTicks(15,w[1])!=11||AdaptiveTicks(15,0)!=15||AdaptiveTicks(15,1)!=1)return 14;
 for(int duration:{10,15})for(int k=0;k<=100;++k){
  int adjusted=AdaptiveTicks(duration,k/100.f);
  if(adjusted<1||adjusted>duration)return 15;
  if(k&&adjusted>AdaptiveTicks(duration,(k-1)/100.f))return 16;
 }
 // Repeated W-A-S-D with actual alpha progression from each new duration.
 constexpr uint32_t ids[]={1,7,5,3};
 w=OneState(ids[0]);unsigned shortened=0;
 for(unsigned i=1;i<=2000;++i){
  uint32_t target=ids[i%4];
  int n=AdaptiveTicks(15,w[target]);
  if(n<15)++shortened;
  w=MixStates(w,target,std::min(1.f,4.f/n));
  float total=0;for(float v:w){if(v<0||v>1)return 17;total+=v;}
  if(std::abs(total-1)>1e-5f)return 18;
 }
 if(!shortened)return 19;
 std::printf("PASS: adaptive duration bounds, existing-state reversal, new state unchanged, 2000 W-A-S-D transitions (%u shortened).\n",shortened);
 // Validate configuration defaults, independent switches and dependencies.
 wchar_t tempDir[MAX_PATH]{},iniPath[MAX_PATH]{};
 if(!GetTempPathW(MAX_PATH,tempDir)||!GetTempFileNameW(tempDir,L"joc",0,iniPath))return 20;
 auto defaults=jo_config::Load(iniPath);
 if(!defaults.animationBlendInterruption||!defaults.Adaptive()||!defaults.animationBlendTelemetry||!defaults.onFootThirdPerson||!defaults.Zoom())return 21;
 if(!WritePrivateProfileStringW(L"Animation",L"AnimationBlendInterruption",L"0",iniPath)||
    !WritePrivateProfileStringW(L"Camera",L"ThirdPersonZoom",L"0",iniPath)||
    !WritePrivateProfileStringW(L"Diagnostics",L"AnimationBlendTelemetry",L"0",iniPath))return 22;
 auto disabled=jo_config::Load(iniPath);
 if(disabled.animationBlendInterruption||disabled.Adaptive()||disabled.animationBlendTelemetry||!disabled.onFootThirdPerson||disabled.Zoom())return 23;
 if(!WritePrivateProfileStringW(L"Animation",L"AnimationBlendInterruption",L"1",iniPath)||
    !WritePrivateProfileStringW(L"Animation",L"AdaptiveBlendDuration",L"0",iniPath)||
    !WritePrivateProfileStringW(L"Camera",L"OnFootThirdPerson",L"0",iniPath)||
    !WritePrivateProfileStringW(L"Camera",L"ThirdPersonZoom",L"1",iniPath))return 24;
 auto independent=jo_config::Load(iniPath);
 if(!independent.animationBlendInterruption||independent.Adaptive()||independent.onFootThirdPerson||independent.Zoom())return 25;
 if(!WritePrivateProfileStringW(L"Animation",L"AdaptiveBlendDuration",L"invalid",iniPath))return 26;
 if(!jo_config::Load(iniPath).Adaptive())return 27;
 DeleteFileW(iniPath);
 std::printf("PASS: INI defaults, independent toggles, dependencies and invalid-value fallback.\n");
 traceCount=2;
 traceRows[0].seq=0;traceRows[0].input=1;traceRows[0].hasRoot=true;traceRows[0].root[0]=42;
 traceRows[0].hasDelta=true;traceRows[0].nextDelta[0]=39;
 traceRows[1].seq=1;traceRows[1].input=2;traceRows[1].interrupted=true;traceRows[1].captured=true;traceRows[1].applied=true;traceRows[1].influenceKnown=true;traceRows[1].blendStarted=true;traceRows[1].nominalTicks=15;traceRows[1].adaptiveTicks=8;traceRows[1].existingTargetWeight=.5f;
 std::strcpy(traceRows[1].destName,"dt1runl.bad");
 if(!FlushTrace())return 10;
 std::printf("PASS: %zu BADs, %zu pose samples, %zu pair/weight captures, 2000 consecutive interruptions, CSV export.\n",clips.size(),samples,pairs);return 0;
}
