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
  const auto frames=Read<uint32_t>(base+0xc),bones=Read<uint32_t>(base+0x14);
  const auto flags=Read<uint32_t>(base+0x10),boneOffset=Read<uint32_t>(base+0x18);
  if(bones!=19||boneOffset>data.size()||size_t(bones)*100>data.size()-boneOffset)return false;
  if((flags&2)&&size_t(frames+1)*bones*12>data.size()-boneOffset-bones*100)return false;
  if(!fix(0x18)||!fix(0x1c)||!fix(0x40))return false;
  auto off=Read<uintptr_t>(base+0x1c)-base;
  for(size_t i=0;i<19;++i)if(!fix(off+i*12+4)||!fix(off+i*12+8))return false;
  track={base,0,0,Read<uint32_t>(base+0x10)&0xffff};return ValidTrack(track);
 }
};
// Independent dense-frame oracle and native four-way blend semantics.
static Translation ReferenceTranslation(const Track&t,size_t bone){
 if(!(Read<uint32_t>(t.clip+0x10)&2))return {};
 const auto n=Bones(t);float f=t.phase*Read<uint32_t>(t.clip+0xc);
 if(f==0)f=1;const auto frame=size_t(f);
 const auto* xyz=(const float*)(Read<uintptr_t>(t.clip+0x18)+n*100);
 Translation v{};for(size_t k=0;k<3;++k){
  const auto i=(frame*n+bone)*3+k;
  v[k]=xyz[i]+(xyz[i+n*3]-xyz[i])*(f-frame);
 }
 return v;
}
static bool SameTranslation(const Translation&a,const Translation&b){
 for(size_t k=0;k<3;++k)if(std::abs(a[k]-b[k])>1e-5f)return false;return true;
}
static bool CheckFrozenTranslation(const Frozen&snap,const Track&a,const Track&b,float w){
 if(HasTranslation(snap.Source())!=(HasTranslation(a)||HasTranslation(b)))return false;
 for(size_t i=0;i<Bones(a);++i){
  auto x=ReferenceTranslation(a,i),y=ReferenceTranslation(b,i);
  Translation expected=HasTranslation(a)?x:y,actual{};
  if(HasTranslation(a)&&HasTranslation(b))for(size_t k=0;k<3;++k)expected[k]=x[k]+(y[k]-x[k])*w;
  if(!SampleTranslation(snap.Source(),i,actual)||!SameTranslation(expected,actual))return false;
 }
 return true;
}
int main(int argc,char**argv){
 if(argc!=2)return 1;sampleSlerp=TestSlerp;sampleEvent=TestEvent;
 // Verify that region reuse is scoped, never extends across protection
 // boundaries, and is invalidated before invoking state-changing native code.
 SYSTEM_INFO sys{};GetSystemInfo(&sys);const size_t page=sys.dwPageSize;
 auto mem=(uintptr_t)VirtualAlloc(nullptr,2*page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
 if(!mem)return 46;
 DWORD old=0;bool safe=true;
 if(!VirtualProtect((void*)(mem+page),page,PAGE_NOACCESS,&old))return 47;
 {
  ReadScope reads;
  safe=Readable(mem,1)&&Readable(mem+page-4,4)&&!Readable(mem+page-4,8)&&
   !Readable(mem+page,1)&&!Readable(0,1)&&!Readable(UINTPTR_MAX,2);
  if(safe){
   NativeReadBarrier barrier;
   safe=VirtualProtect((void*)mem,page,PAGE_NOACCESS,&old)!=0;
  }
  safe=safe&&!Readable(mem,1);
 }
 if(!VirtualProtect((void*)mem,page,PAGE_READWRITE,&old))return 48;
 {ReadScope reads;safe=safe&&Readable(mem,1);}
 if(!VirtualProtect((void*)mem,page,PAGE_NOACCESS,&old))return 49;
 {ReadScope reads;safe=safe&&!Readable(mem,1);}
 VirtualFree((void*)mem,0,MEM_RELEASE);
 if(!safe)return 50;
 std::printf("PASS: scoped region cache, protection boundaries, native barrier, no stale entries across scopes.\n");
 std::vector<Clip> clips;
 const auto inputDir=std::filesystem::path(argv[1]);
 const bool jotac=std::filesystem::exists(inputDir/"dhead1.bad");
 std::vector<const char*> loadedNames;
 for(const auto* name:kMovementNames){
  if(!jotac&&(_stricmp(name,"c4_runlw.bad")==0||_stricmp(name,"dive2k.bad")==0||
              _stricmp(name,"dive2kl.bad")==0||_stricmp(name,"dive2kr.bad")==0))continue;
  clips.emplace_back();loadedNames.push_back(name);
 }
 size_t samples=0,pairs=0;
 for(size_t i=0;i<clips.size();++i){
  if(!clips[i].Load(inputDir/loadedNames[i])){std::printf("LOAD %s\n",loadedNames[i]);return 2;}
  for(int k=0;k<100;++k){auto t=clips[i].track;t.phase=k/100.f;
   for(size_t j=0;j<19;++j){Quat q{};Translation xyz{};
    if(!SampleQuat(t,j,q)){std::printf("SAMPLE %s %d %zu\n",loadedNames[i],k,j);return 3;}
    if(!SampleTranslation(t,j,xyz)||!SameTranslation(xyz,ReferenceTranslation(t,j)))return 28;
    ++samples;}}
 }
 Frozen snap;
 for(size_t i=0;i<clips.size();++i)for(size_t j=0;j<clips.size();++j){
  if(i==j)continue;auto a=clips[i].track,b=clips[j].track;a.phase=.37f;b.phase=.91f;
  for(float w:{.1f,.4f,.9f}){
   if(!Capture(snap,a,b,w)){std::printf("PAIR %s %s\n",loadedNames[i],kMovementNames[j]);return 4;}
   if(!CheckFrozenTranslation(snap,a,b,w))return 29;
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
 // Nonzero flag-2/3 assets exercise translations beyond roundoff noise.
 const auto dir=std::filesystem::path(argv[1]);
 if(std::filesystem::exists(dir/"dhead1.bad")){
  Clip two,three;if(!two.Load(dir/"dhead1.bad")||!three.Load(dir/"tpos1.bad"))return 30;
  if(Read<uint32_t>(two.track.clip+0x10)!=2||Read<uint32_t>(three.track.clip+0x10)!=3)return 31;
  std::array<Track,3> inputs{clips[0].track,two.track,three.track};
  for(auto a:inputs)for(auto b:inputs)for(float w:{0.f,.25f,.75f,1.f}){
   a.phase=.21f;b.phase=.67f;
   if(!Capture(snap,a,b,w)||!CheckFrozenTranslation(snap,a,b,w))return 32;
  }
  // Repeated nonzero captures with the prior source aliasing the destination.
  if(!Capture(snap,two.track,three.track,.3f))return 33;
  for(int j=0;j<1000;++j){
   const auto a=snap.Source();auto b=inputs[j%3];b.phase=.37f;
   std::array<Translation,kMaxBones> expected{};
   for(size_t k=0;k<19;++k){
    auto x=ReferenceTranslation(a,k),y=ReferenceTranslation(b,k);
    expected[k]=HasTranslation(b)?Translation{x[0]+(y[0]-x[0])*.2f,x[1]+(y[1]-x[1])*.2f,x[2]+(y[2]-x[2])*.2f}:x;
   }
   if(!Capture(snap,a,b,.2f))return 34;
   for(size_t k=0;k<19;++k){Translation actual{};if(!SampleTranslation(snap.Source(),k,actual)||!SameTranslation(expected[k],actual))return 35;}
  }
  std::printf("PASS: flag 2/3 nonzero translation combinations and 1000 consecutive translated captures.\n");
  // Exercise each ordered flag pair, including endpoints and near-frame boundaries.
  const uint32_t flagsToTest[]={0,1,2,3,9};
  std::array<Track,5> representatives{};
  for(size_t i=0;i<5;++i){
   for(const auto& c:clips)if(Read<uint32_t>(c.track.clip+0x10)==flagsToTest[i]){
    representatives[i]=c.track;break;
   }
  }
  representatives[2]=two.track;representatives[3]=three.track;
  const float phases[]={0.f,0.000001f,.013f,.25f,.5f,.999f,std::nextafter(1.f,0.f)};
  const float weights[]={0.f,.01f,.25f,.5f,.75f,.99f,1.f};
  size_t matrixCount=0;
  for(size_t i=0;i<5;++i)for(size_t j=0;j<5;++j){
   size_t count=0;
   for(float pa:phases)for(float pb:phases)for(float w:weights){
    auto a=representatives[i],b=representatives[j];a.phase=pa;b.phase=pb;
    if(!a.clip||!b.clip||!Capture(snap,a,b,w)||!CheckFrozenTranslation(snap,a,b,w)){
     std::printf("MATRIX FAIL flags %u/%u phases %.9g/%.9g w %.9g\n",flagsToTest[i],flagsToTest[j],pa,pb,w);return 36;
    }
    Event ea{},eb{};TestEvent(&a,&ea);TestEvent(&b,&eb);
    for(size_t k=0;k<5;++k)if(std::abs(snap.events[0].v[k]-(ea.v[k]*(1-w)+eb.v[k]*w))>1e-5f)return 37;
    for(size_t k=0;k<19;++k){
     Quat qa{},qb{},expected{},actual{};
     if(!SampleQuat(a,k,qa)||!SampleQuat(b,k,qb)||!SampleQuat(snap.Source(),k,actual))return 38;
     TestSlerp(qa.data(),qb.data(),w,expected.data());
     for(size_t q=0;q<4;++q)if(std::abs(expected[q]-actual[q])>1e-5f)return 39;
    }
    ++count;++matrixCount;
   }
   std::printf("PASS: flag %u -> %u: %zu cases.\n",flagsToTest[i],flagsToTest[j],count);
  }
  std::printf("PASS: all 25 ordered flag pairs, %zu phase/weight cases.\n",matrixCount);
  auto invalid=representatives[3];
  for(float ph:{-1.f,1.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
   invalid.phase=ph;if(ValidTrack(invalid))return 40;
  }
  invalid.phase=.25f;
  if(Capture(snap,invalid,representatives[1],-1.f)||Capture(snap,invalid,representatives[1],1.1f))return 41;
  std::printf("PASS: invalid phase and blend weight rejected.\n");
 }
 // Profile a controlled capture-heavy sequence on real directional clips.
 if(jotac){
  Track left{},right{};
  for(size_t i=0;i<loadedNames.size();++i){
   if(_stricmp(loadedNames[i],"dt1runl.bad")==0)left=clips[i].track;
   if(_stricmp(loadedNames[i],"dt1runr.bad")==0)right=clips[i].track;
  }
  if(!left.clip||!right.clip)return 42;
  auto bench=[&](bool recording){
   Frozen frozen;
   if(!Capture(frozen,left,right,.4f))return uint64_t(0);
   if(recording)StartPerf();
   const auto start=PerfNow();
   for(unsigned i=0;i<2000;++i){
    auto next=i%2?left:right;next.phase=float(i%99)/100;
    if(!Capture(frozen,frozen.Source(),next,.15f)){perf.active=false;return uint64_t(0);}
   }
   const auto elapsed=PerfNow()-start;
   if(recording){perf.active=false;WritePerf(stdout,elapsed);}
   return elapsed;
  };
  LARGE_INTEGER freq{};QueryPerformanceFrequency(&freq);
  const auto plain=bench(false),recorded=bench(true);
  if(!plain||!recorded||perf.stats[size_t(PerfId::Capture)].calls!=2000||
   !perf.stats[size_t(PerfId::VirtualQuery)].calls||
   perf.stats[size_t(PerfId::VirtualQuery)].calls>2000*20||!perf.regionHits)return 43;
  std::printf("BENCH: 2000 A/D captures: profiler off %.3f ms, on %.3f ms.\n",
   plain*1000.0/freq.QuadPart,recorded*1000.0/freq.QuadPart);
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
 if(defaults.animationBlendProfiler)return 44;
 if(!WritePrivateProfileStringW(L"Diagnostics",L"AnimationBlendProfiler",L"1",iniPath)||!jo_config::Load(iniPath).animationBlendProfiler)return 45;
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
