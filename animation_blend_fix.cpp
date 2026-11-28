#include <windows.h>
#include "jo_config.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstddef>
#include <cstdio>
#include <limits>
namespace jo_blend {
namespace {
static_assert(sizeof(void*)==4);
constexpr uintptr_t kLocal=0x00b75fc8, kRoot=0x0040b5f0, kRootCall=0x0040b94e;
constexpr uintptr_t kPalette=0x00410da0, kPaletteCall=0x004b1388;
constexpr uintptr_t kEvent=0x0040b230,kSlerp=0x00615e20;
constexpr uintptr_t kBlendInit=0x00410640,kBlendInitCall=0x0040b761;
constexpr size_t kMaxBones=64;
struct Track { uintptr_t clip; float phase, step; uint32_t flags; };
struct State {
    uint32_t prefix;
    Track primary,secondary;
    int remaining;
    float weight,increment;
    uintptr_t bind,frameEvent;
    uint32_t unknown,id;
    uintptr_t targetClip,targetEntry,table;
    int32_t lastBottom;
    uintptr_t linkedState;
};
static_assert(sizeof(State)==0x54 && offsetof(State,primary)==4 && offsetof(State,remaining)==0x24 && offsetof(State,id)==0x3c && offsetof(State,table)==0x48);
struct Channel { uint16_t count,reserved; const uint16_t* lengths; const float* keys; };
struct Event {float v[5];uint32_t mask;};
using Quat=std::array<float,4>;
using Translation=std::array<float,3>;
constexpr uint32_t kTranslationFlag=2;
constexpr size_t kBoneRecordBytes=100;
constexpr size_t kFrozenTranslationFrames=3;
bool HasTranslation(const Track&t);
static_assert(sizeof(Channel)==12&&sizeof(Event)==24);
using Root=void(__cdecl*)(int32_t*,State*,uintptr_t);
using Palette=void(__cdecl*)(Track*,void*);
using Slerp=void(__cdecl*)(const float*,const float*,float,float*);
using SampleEvent=void(__cdecl*)(const Track*,Event*);
Slerp sampleSlerp=reinterpret_cast<Slerp>(kSlerp);
SampleEvent sampleEvent=reinterpret_cast<SampleEvent>(kEvent);
// Thread-local, fixed-size aggregates; no locks, allocation, or disk I/O
// while recording. All timings are inclusive wall-clock durations.
enum class PerfId:size_t {Root,NativeRoot,Palette,NativePalette,FrozenPalette,Capture,
 ValidTrack,Quat,Translation,Readable,VirtualQuery,Trace,Count};
constexpr const char* kPerfNames[]={"UpdateRoot","NativeRoot","BuildPalette","NativePalette",
 "FrozenPalette","Capture","ValidTrack","SampleQuat","SampleTranslation","Readable","VirtualQuery","TraceBegin"};
struct PerfStat {uint64_t calls=0,ticks=0,maximum=0;};
struct PerfData {
 bool active=false,keyDown=false;
 uint64_t start=0,frequency=0,success=0,failure=0,applied=0,regionHits=0;
 std::array<PerfStat,size_t(PerfId::Count)> stats{};
};
thread_local PerfData perf;
uint64_t PerfNow(){LARGE_INTEGER v{};QueryPerformanceCounter(&v);return uint64_t(v.QuadPart);}
struct PerfScope {
 PerfId id;uint64_t start;
 explicit PerfScope(PerfId i):id(i),start(perf.active?PerfNow():0){}
 ~PerfScope(){if(start){const auto elapsed=PerfNow()-start;auto& s=perf.stats[size_t(id)];
  ++s.calls;s.ticks+=elapsed;s.maximum=std::max(s.maximum,elapsed);}}
};
void StartPerf(){
 LARGE_INTEGER f{};if(!QueryPerformanceFrequency(&f)||f.QuadPart<=0)return;
 perf.stats={};perf.success=perf.failure=perf.applied=perf.regionHits=0;
 perf.frequency=uint64_t(f.QuadPart);perf.start=PerfNow();perf.active=true;
}
void WritePerf(FILE* f,uint64_t elapsed){
 const double scale=1000000.0/double(perf.frequency);
 std::fprintf(f,"elapsed_ms,%.3f\n",elapsed*scale/1000);
 std::fprintf(f,"captures_ok,%llu\ncaptures_failed,%llu\nsnapshot_ticks,%llu\n",
  (unsigned long long)perf.success,(unsigned long long)perf.failure,(unsigned long long)perf.applied);
 std::fprintf(f,"region_cache_hits,%llu\n",(unsigned long long)perf.regionHits);
 std::fputs("function,calls,total_us,mean_us,max_us\n",f);
 for(size_t i=0;i<perf.stats.size();++i){
  const auto& s=perf.stats[i];
  std::fprintf(f,"%s,%llu,%.3f,%.3f,%.3f\n",kPerfNames[i],(unsigned long long)s.calls,
   s.ticks*scale,s.calls?s.ticks*scale/s.calls:0,s.maximum*scale);
 }
}
void StopPerf(){
 const auto elapsed=PerfNow()-perf.start;perf.active=false;
 wchar_t path[MAX_PATH]{};DWORD n=GetModuleFileNameW(nullptr,path,MAX_PATH);
 if(!n||n>=MAX_PATH)return;auto* slash=wcsrchr(path,L'\\');
 constexpr wchar_t name[]=L"jo_animation_blend_profile.csv";
 if(!slash||size_t(slash+1-path)+std::size(name)>MAX_PATH)return;
 std::memcpy(slash+1,name,sizeof name);FILE* f=nullptr;
 if(!_wfopen_s(&f,path,L"wb")&&f){WritePerf(f,elapsed);std::fclose(f);MessageBeep(MB_OK);}
 else MessageBeep(MB_ICONHAND);
}
void PollPerf(){
 if(!jo_config::Get().animationBlendProfiler)return;
 DWORD pid=0;GetWindowThreadProcessId(GetForegroundWindow(),&pid);
 const bool key=pid==GetCurrentProcessId()&&(GetAsyncKeyState(VK_CONTROL)&0x8000)&&
  (GetAsyncKeyState(VK_SHIFT)&0x8000)&&(GetAsyncKeyState(VK_F11)&0x8000);
 if(key&&!perf.keyDown){if(perf.active)StopPerf();else{StartPerf();MessageBeep(MB_OK);}}
 perf.keyDown=key;
}
template<class T>T Read(uintptr_t p){T v;std::memcpy(&v,(const void*)p,sizeof v);return v;}
// Cache only committed readable regions within one synchronous hook/capture.
 // Never retain addresses across ticks, native state-changing calls or threads.
struct ReadRegion {uintptr_t base=0;size_t size=0;};
struct ReadRegionCache {
 std::array<ReadRegion,16> regions{};size_t count=0,next=0;
 void Clear(){count=next=0;}
 static bool Contains(const ReadRegion&r,uintptr_t p,size_t n){
  return p>=r.base&&n<=r.size&&p-r.base<=r.size-n;
 }
 bool Contains(uintptr_t p,size_t n)const{
  for(size_t i=0;i<count;++i)if(Contains(regions[i],p,n))return true;
  return false;
 }
 void Add(ReadRegion r){
  if(count<regions.size())regions[count++]=r;
  else{regions[next]=r;next=(next+1)%regions.size();}
 }
};
thread_local ReadRegionCache* activeRegions=nullptr;
struct ReadScope {
 ReadRegionCache cache{};ReadRegionCache* previous=activeRegions;
 ReadScope(){if(!previous)activeRegions=&cache;}
 ~ReadScope(){activeRegions=previous;}
};
struct NativeReadBarrier {
 ReadRegionCache* previous=activeRegions;
 NativeReadBarrier(){if(previous)previous->Clear();activeRegions=nullptr;}
 ~NativeReadBarrier(){activeRegions=previous;}
};
bool Readable(uintptr_t p,size_t n){
 PerfScope scope(PerfId::Readable);
 if(!p||!n||n-1>UINTPTR_MAX-p)return false;
 if(activeRegions&&activeRegions->Contains(p,n)){
  if(perf.active)++perf.regionHits;
  return true;
 }
 MEMORY_BASIC_INFORMATION m{};SIZE_T queried=0;
 {PerfScope q(PerfId::VirtualQuery);queried=VirtualQuery((void*)p,&m,sizeof m);}
 const ReadRegion r{(uintptr_t)m.BaseAddress,m.RegionSize};
 const bool readable=queried&&m.State==MEM_COMMIT&&
  !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD))&&ReadRegionCache::Contains(r,p,n);
 if(readable&&activeRegions)activeRegions->Add(r);
 return readable;
}
// Actual asset names are taken from the decoded us01.adm; never infer a
// supported movement merely from its animation ID (ADM aliases can differ).
constexpr const char* kMovementNames[] = {
#include "movement_bad_names.inc"
};
bool MovementEntry(uintptr_t entry){
 if(!Readable(entry,0x28))return false;
 char name[33]{};std::memcpy(name,(const void*)entry,32);
 for(auto* n:kMovementNames)if(_stricmp(name,n)==0)return true;
 return false;
}
bool LocalOnFoot(uintptr_t a,State*s){
 return a&&a==Read<uintptr_t>(kLocal)&&Readable(a,0x380)&&s&&Readable((uintptr_t)s,sizeof(State))&&
 Read<uintptr_t>(a+0x188)==(uintptr_t)s&&Read<int16_t>(a+0x11e)>0&&
 !Read<uintptr_t>(a+0x16c)&&!(Read<uint32_t>(a+0x24)&0x0003);
}
size_t Bones(const Track&t){return Readable(t.clip,0x50)?Read<uint32_t>(t.clip+0x14):0;}
bool HasTranslation(const Track&t){return (Read<uint32_t>(t.clip+0x10)&kTranslationFlag)!=0;}
// Native 0x4102d0: translations follow the 100-byte bone records,
// densely packed by frame then bone. At phase zero the native sampler
// selects frame 1, not frame 0; a synthetic clip needs a third sample.
bool TranslationSampleRange(const Track&t,uintptr_t&start,size_t&frame,float&alpha){
 const auto frames=Read<uint32_t>(t.clip+0xc);const auto bones=Bones(t);
 float f=t.phase*float(frames);if(f==0.f)f=1.f;
 if(!std::isfinite(f)||f<0||f>float(frames))return false;
 frame=size_t(f);alpha=f-float(frame);
 const auto base=Read<uintptr_t>(t.clip+0x18);
 const size_t bytes=bones*kBoneRecordBytes;
 if(!Readable(base,bytes)||base>UINTPTR_MAX-bytes)return false;
 start=base+bytes;
 if(frame>65535||bones>kMaxBones)return false;
 const size_t offset=frame*bones*sizeof(Translation);
 if(start>UINTPTR_MAX-offset)return false;
 return Readable(start+offset,2*bones*sizeof(Translation));
}
struct TranslationWindow {
 uintptr_t first=0,second=0;size_t bones=0;float alpha=0;bool translated=false;
};
bool PrepareTranslation(const Track&t,TranslationWindow&window){
 window={};if(!Readable(t.clip,0x50))return false;
 window.bones=Bones(t);window.translated=HasTranslation(t);
 if(!window.translated)return true;
 uintptr_t start=0;size_t frame=0;
 if(!TranslationSampleRange(t,start,frame,window.alpha))return false;
 window.first=start+frame*window.bones*sizeof(Translation);
 window.second=window.first+window.bones*sizeof(Translation);
 return true;
}
bool SampleTranslation(const TranslationWindow&window,size_t bone,Translation&out){
 PerfScope scope(PerfId::Translation);
 out={};if(!window.translated)return true;
 if(bone>=window.bones)return false;
 const auto a=Read<Translation>(window.first+bone*sizeof(Translation));
 const auto b=Read<Translation>(window.second+bone*sizeof(Translation));
 const float alpha=window.alpha;
 for(size_t i=0;i<3;++i){
  out[i]=a[i]*(1-alpha)+b[i]*alpha;
  if(!std::isfinite(out[i]))return false;
 }
 return true;
}
bool SampleTranslation(const Track&t,size_t bone,Translation&out){
 ReadScope reads;
 TranslationWindow window{};
 return PrepareTranslation(t,window)&&SampleTranslation(window,bone,out);
}
// Native 0x410740 has four paths: the single translated clip contributes
// its full translation; only the two-translated case interpolates by w.
Translation BlendTranslation(const Translation&a,const Translation&b,bool hasA,bool hasB,float w){
 if(!hasA)return hasB?b:Translation{};
 if(!hasB)return a;
 Translation out{};for(size_t i=0;i<3;++i)out[i]=a[i]*(1-w)+b[i]*w;
 return out;
}
bool ValidTrack(const Track&t){
 PerfScope scope(PerfId::ValidTrack);
 if(!Readable(t.clip,0x50)||!std::isfinite(t.phase)||t.phase<0||t.phase>=1)return false;
 auto frames=Read<uint32_t>(t.clip+0xc),div=Read<uint32_t>(t.clip+0x38);auto bones=Bones(t);
 if(!frames||frames>65535||!div||div>frames||bones!=19)return false;
 if(HasTranslation(t)){uintptr_t start=0;size_t frame=0;float alpha=0;if(!TranslationSampleRange(t,start,frame,alpha))return false;}
 if(!Readable(Read<uintptr_t>(t.clip+0x1c),bones*sizeof(Channel)))return false;
 auto event=Read<uintptr_t>(t.clip+0x40);auto i=size_t(t.phase*frames/div);
 return Readable(event+i*sizeof(Event),2*sizeof(Event));
}
bool SampleQuat(const Track&t,size_t bone,Quat&out){
 PerfScope scope(PerfId::Quat);
 auto frames=Read<uint32_t>(t.clip+0xc);
 auto ch=Read<Channel>(Read<uintptr_t>(t.clip+0x1c)+bone*sizeof(Channel));
 if(ch.count<2||uint32_t(ch.count)>frames+1||!Readable((uintptr_t)ch.lengths,ch.count*2)||!Readable((uintptr_t)ch.keys,size_t(ch.count)*16))return false;
 double f=double(t.phase)*frames;unsigned start=0;
 for(unsigned j=0;j+1<ch.count;++j){unsigned len=ch.lengths[j];if(len&&f<start+len){
  sampleSlerp(ch.keys+4*j,ch.keys+4*j+4,float((f-start)/len),out.data());
  float norm=0;for(float v:out){if(!std::isfinite(v))return false;norm+=v*v;}return norm>.9f&&norm<1.1f;
 }start+=len;}return false;
}
uintptr_t Destination(State*s,uint32_t id){
 if(id>=256||!Readable(s->table+id*4,4))return 0;
 auto entry=Read<uintptr_t>(s->table+id*4);if(!MovementEntry(entry))return 0;
 auto clip=Read<uintptr_t>(entry+0x20);
 return ValidTrack({clip,0,0,1})?clip:0;
}
uint32_t ActualRequest(uintptr_t a,State*s,uint32_t id){
 if(Read<uint32_t>(a+0x2b8))return id;
 uint32_t intermediate=0;
 if(s->id==0x95||s->id==1||s->id==9||s->id==10){if(id==0x13)intermediate=0xac;else if(id==0xb)intermediate=0xa9;}
 else if(s->id==2&&id==0xc)intermediate=0xab;
 else if(s->id==8&&id==0x12)intermediate=0xaa;
 if(intermediate&&Readable(s->table,4)&&Readable(s->table+intermediate*4,4)&&
    Read<uintptr_t>(s->table+intermediate*4)!=Read<uintptr_t>(s->table))return intermediate;
 return id;
}
struct Frozen {
 alignas(4) std::array<unsigned char,0x50> header{};
 std::array<Channel,kMaxBones> channels{};
 std::array<std::array<Quat,2>,kMaxBones> keys{};
 // Packed native bone records followed immediately by three XYZ frames.
 alignas(4) std::array<unsigned char,kMaxBones*(kBoneRecordBytes+kFrozenTranslationFrames*sizeof(Translation))> boneData{};
 std::array<Event,2> events{};
 std::array<uint32_t,4> frameEvents{};
 std::array<uint16_t,2> lengths{1,1};
 template<class T>void Put(size_t offset,T v){std::memcpy(header.data()+offset,&v,sizeof v);}
 Track Source()const{return{(uintptr_t)header.data(),0,0,1};}
 void Prepare(uintptr_t original,size_t n,const std::array<Quat,kMaxBones>&pose,const Event&e,
              bool translated,const std::array<Translation,kMaxBones>&positions){
  std::memcpy(header.data(),(const void*)original,header.size());
  auto flags=Read<uint32_t>((uintptr_t)header.data()+0x10);
  Put(0x10,(flags&~kTranslationFlag)|(translated?kTranslationFlag:0));
  if(translated){
   const size_t boneBytes=n*kBoneRecordBytes;
   std::memcpy(boneData.data(),(const void*)Read<uintptr_t>(original+0x18),boneBytes);
   for(size_t f=0;f<kFrozenTranslationFrames;++f)
    std::memcpy(boneData.data()+boneBytes+f*n*sizeof(Translation),positions.data(),n*sizeof(Translation));
   Put(0x18,boneData.data());
  }
  for(size_t i=0;i<n;++i){keys[i]={pose[i],pose[i]};channels[i]={2,0,lengths.data(),keys[i][0].data()};}
  events={e,e};Put(0xc,uint32_t{1});Put(0x1c,channels.data());Put(0x20,frameEvents.data());Put(0x38,uint32_t{1});Put(0x40,events.data());Put(0x44,uint32_t{1});
 }
};
struct Snapshot {
 Frozen frozen;uintptr_t actor=0,definition=0,rig=0;State* state=nullptr;
 uintptr_t primary=0,secondary=0,table=0;uint32_t id=0;int remaining=0;bool valid=false;
 bool Matches(uintptr_t a,State*s)const{
  return valid&&a==actor&&s==state&&s->primary.clip==primary&&s->secondary.clip==secondary&&s->id==id&&s->remaining==remaining&&remaining>0&&s->table==table&&Read<uintptr_t>(a+0x20)==definition&&Read<uintptr_t>(a+0x30)==rig;
 }
 void Remember(uintptr_t a,State*s){
  actor=a;state=s;definition=Read<uintptr_t>(a+0x20);rig=Read<uintptr_t>(a+0x30);primary=s->primary.clip;secondary=s->secondary.clip;table=s->table;id=s->id;remaining=s->remaining;valid=remaining>0&&secondary!=0;
 }
};
Snapshot snap;
// Keep logical state weights separately from the frozen synthetic BAD.
// The frozen source represents a weighted mixture, not a new logical state.
using StateWeights=std::array<float,256>;
StateWeights OneState(uint32_t id){
 StateWeights result{};if(id<result.size())result[id]=1;return result;
}
StateWeights MixStates(const StateWeights& source,uint32_t target,float alpha){
 StateWeights result{};
 alpha=std::clamp(alpha,0.f,1.f);
 for(size_t i=0;i<result.size();++i)result[i]=source[i]*(1-alpha);
 if(target<result.size())result[target]+=alpha;
 return result;
}
int AdaptiveTicks(int nominal,float existing){
 if(nominal<=1||!std::isfinite(existing)||existing<=0)return nominal;
 return std::clamp(int(std::lround(nominal*(1.f-std::clamp(existing,0.f,1.f)))),1,nominal);
}
struct InfluenceHistory {
 StateWeights source{};
 uintptr_t actor=0,definition=0,rig=0,table=0,primary=0,secondary=0;
 State* state=nullptr;uint32_t target=0;int remaining=0;
 bool valid=false,requiresSnapshot=false;
 bool Matches(uintptr_t a,State*s)const{
  return valid&&actor==a&&state==s&&target==s->id&&table==s->table&&
    primary==s->primary.clip&&secondary==s->secondary.clip&&remaining==s->remaining&&
    definition==Read<uintptr_t>(a+0x20)&&rig==Read<uintptr_t>(a+0x30)&&
    (!requiresSnapshot||snap.Matches(a,s));
 }
 void Remember(uintptr_t a,State*s,const StateWeights&base,bool frozen){
  source=base;actor=a;state=s;target=s->id;table=s->table;primary=s->primary.clip;
  secondary=s->secondary.clip;remaining=s->remaining;definition=Read<uintptr_t>(a+0x20);
  rig=Read<uintptr_t>(a+0x30);requiresSnapshot=frozen;valid=true;
 }
};
InfluenceHistory influence;
struct PendingBlend {
 uintptr_t actor=0;State* state=nullptr;StateWeights before{},source{};
 bool known=false,hadBlend=false,captured=false,started=false;
 uint32_t target=0;float targetWeight=0;int nominal=0,adjusted=0;
};
thread_local PendingBlend* pendingBlend=nullptr;


// Diagnostic only: no replacement simulation or changes to animation decisions.
struct TraceRow {
 uint32_t seq=0, ms=0, input=0, flags=0, requested=0, queued=0, actual=0;
 uintptr_t actor=0, state=0, dest=0;
 uint32_t beforeId=0,afterId=0,afterRequest=0,afterQueued=0;
 Track beforePrimary{},beforeSecondary{},afterPrimary{},afterSecondary{};
 int beforeRemaining=0,afterRemaining=0;
 float beforeWeight=0,afterWeight=0;
 int bottomBefore=0,bottomAfter=0;
 int32_t pos[3]{},nextDelta[3]{},root[5]{};
 uint32_t bodyYaw=0,viewYaw=0,cameraMode=0;
 bool hasDelta=false,hasRoot=false,eligible=false,oldSnapshot=false,matched=false,
      interrupted=false,captured=false,applied=false,newSnapshot=false;
 bool currentAllowed=false,destinationAllowed=false,hadSecondary=false,bonesMatch=false;
 unsigned failure=0,paletteCalls=0,paletteFrozenCalls=0;
 bool influenceKnown=false,blendStarted=false;
 uint32_t adaptiveTarget=0;
 int nominalTicks=0,adaptiveTicks=0;
 float existingTargetWeight=0,weightW=0,weightA=0,weightS=0,weightD=0;
 char currentName[33]{},destName[33]{},afterName[33]{};
 float originalPrimary[5]{},originalSecondary[5]{},nativeBlend[5]{},effectiveBlend[5]{},frozenSample[5]{};
 bool primarySample=false,secondarySample=false,nativeSample=false,effectiveSample=false,frozenValid=false;
};
constexpr size_t kTraceCapacity=16384;
TraceRow traceRows[kTraceCapacity]{};
size_t traceCount=0;
bool tracing=false,traceKeyWasDown=false;
TraceRow* traceRow=nullptr;
void ReadName(uintptr_t entry,char (&name)[33]){
 if(Readable(entry,32)){std::memcpy(name,(void*)entry,32);name[32]=0;
  for(char& c:name){if(!c)break;if(c<32||c>126||c==','||c=='"')c='_';}}
}
bool TraceSample(const Track& t,float* dest){
 if(!ValidTrack(t))return false;
 Event e{};sampleEvent(&t,&e);
 for(size_t i=0;i<5;++i){if(!std::isfinite(e.v[i]))return false;dest[i]=e.v[i];}
 return true;
}
bool TraceBlend(const Track& a,const Track& b,float w,float* dest){
 float x[5]{},y[5]{};if(!TraceSample(a,x))return false;
 if(!b.clip){std::memcpy(dest,x,sizeof x);return true;}
 if(!TraceSample(b,y)||!std::isfinite(w))return false;
 for(size_t i=0;i<5;++i)dest[i]=x[i]*(1-w)+y[i]*w;
 return true;
}
bool FlushTrace(){
 wchar_t path[MAX_PATH]{};
 DWORD n=GetModuleFileNameW(nullptr,path,MAX_PATH);
 if(!n||n>=MAX_PATH)return false;
 wchar_t* slash=wcsrchr(path,L'\\');if(!slash)return false;
 constexpr wchar_t name[]=L"jo_animation_blend_trace_adaptive.csv";
 if(size_t(slash+1-path)+std::size(name)>MAX_PATH)return false;
 std::memcpy(slash+1,name,sizeof name);
 FILE* f=nullptr;if(_wfopen_s(&f,path,L"wb")||!f)return false;
 std::fputs("tick,ms,wasd_mask,actor,state,flags,requested,queued,actual,id_before,id_after,request_after,queued_after,primary_before,secondary_before,primary_phase_before,secondary_phase_before,primary_step_before,secondary_step_before,primary_flags_before,secondary_flags_before,remaining_before,weight_before,primary_after,secondary_after,primary_phase_after,secondary_phase_after,primary_flags_after,secondary_flags_after,remaining_after,weight_after,current_name,dest_name,after_name,eligible,old_snapshot,matched,interrupted,current_allowed,destination_allowed,had_secondary,bones_match,captured,applied,new_snapshot,failure,palette_calls,palette_frozen_calls,pos_x,pos_y,pos_z,delta_valid,world_dx,world_dy,world_dz,body_yaw,view_yaw,camera_mode,bottom_before,bottom_after,root_valid,root_x,root_y,root_z,root_bottom,root_bound,primary_sample_valid,secondary_sample_valid,native_sample_valid,effective_sample_valid,frozen_sample_valid",f);
 std::fputs(",influence_known,blend_started,adaptive_target,nominal_ticks,adaptive_ticks,existing_target_weight,weight_w,weight_a,weight_s,weight_d",f);
 for(const char* prefix:{"primary","secondary","native_blend_pre","effective_blend_pre","frozen_source"})
  for(unsigned j=0;j<5;++j)std::fprintf(f,",%s_%u",prefix,j);
 std::fputc('\n',f);
 for(size_t i=0;i<traceCount;++i){
  const auto&r=traceRows[i];
  std::fprintf(f,"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",r.seq,r.ms,r.input,(unsigned)r.actor,(unsigned)r.state,r.flags,r.requested,r.queued,r.actual,r.beforeId,r.afterId,r.afterRequest,r.afterQueued);
  std::fprintf(f,",%u,%u,%.9g,%.9g,%.9g,%.9g,%u,%u,%d,%.9g",(unsigned)r.beforePrimary.clip,(unsigned)r.beforeSecondary.clip,r.beforePrimary.phase,r.beforeSecondary.phase,r.beforePrimary.step,r.beforeSecondary.step,r.beforePrimary.flags,r.beforeSecondary.flags,r.beforeRemaining,r.beforeWeight);
  std::fprintf(f,",%u,%u,%.9g,%.9g,%u,%u,%d,%.9g",(unsigned)r.afterPrimary.clip,(unsigned)r.afterSecondary.clip,r.afterPrimary.phase,r.afterSecondary.phase,r.afterPrimary.flags,r.afterSecondary.flags,r.afterRemaining,r.afterWeight);
  std::fprintf(f,",%s,%s,%s",r.currentName,r.destName,r.afterName);
  for(unsigned v:{unsigned(r.eligible),unsigned(r.oldSnapshot),unsigned(r.matched),unsigned(r.interrupted),unsigned(r.currentAllowed),unsigned(r.destinationAllowed),unsigned(r.hadSecondary),unsigned(r.bonesMatch),unsigned(r.captured),unsigned(r.applied),unsigned(r.newSnapshot),r.failure,r.paletteCalls,r.paletteFrozenCalls})std::fprintf(f,",%u",v);
  for(int32_t v:r.pos)std::fprintf(f,",%d",v);
  std::fprintf(f,",%u",unsigned(r.hasDelta));for(int32_t v:r.nextDelta)std::fprintf(f,",%d",v);
  std::fprintf(f,",%u,%u,%u,%d,%d,%u",r.bodyYaw,r.viewYaw,r.cameraMode,r.bottomBefore,r.bottomAfter,unsigned(r.hasRoot));
  for(int32_t v:r.root)std::fprintf(f,",%d",v);
  for(unsigned v:{unsigned(r.primarySample),unsigned(r.secondarySample),unsigned(r.nativeSample),unsigned(r.effectiveSample),unsigned(r.frozenValid)})std::fprintf(f,",%u",v);
  std::fprintf(f,",%u,%u,%u,%d,%d,%.9g,%.9g,%.9g,%.9g,%.9g",unsigned(r.influenceKnown),unsigned(r.blendStarted),r.adaptiveTarget,r.nominalTicks,r.adaptiveTicks,r.existingTargetWeight,r.weightW,r.weightA,r.weightS,r.weightD);
  for(const float* a:{r.originalPrimary,r.originalSecondary,r.nativeBlend,r.effectiveBlend,r.frozenSample})
   for(unsigned j=0;j<5;++j)std::fprintf(f,",%.9g",a[j]);
  std::fputc('\n',f);
 }
 bool ok=!std::ferror(f);return std::fclose(f)==0&&ok;
}
void StopTrace(){
 tracing=false;traceRow=nullptr;
 bool ok=FlushTrace();OutputDebugStringA(ok?"JO blend trace saved\n":"JO blend trace write failed\n");
 MessageBeep(ok?MB_OK:MB_ICONHAND);
}
void TraceFailure(unsigned code){if(traceRow)traceRow->failure=code;}
void TraceBegin(int32_t*out,State*s,uintptr_t a){
 PerfScope scope(PerfId::Trace);
 traceRow=nullptr;
 if(!a||!Readable(a,0x380)||!s||!Readable((uintptr_t)s,sizeof(State)))return;
 DWORD pid=0;GetWindowThreadProcessId(GetForegroundWindow(),&pid);
 bool key=pid==GetCurrentProcessId()&&(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_SHIFT)&0x8000)&&(GetAsyncKeyState(VK_F12)&0x8000);
 if(tracing&&traceCount){
  auto& prev=traceRows[traceCount-1];
  if(prev.actor==a&&prev.state==(uintptr_t)s){
   for(unsigned j=0;j<3;++j)prev.nextDelta[j]=int32_t(uint32_t(Read<int32_t>(a+4+4*j))-uint32_t(prev.pos[j]));
   prev.hasDelta=true;
  }
 }
 if(key&&!traceKeyWasDown){
  if(tracing)StopTrace();
  else{traceCount=0;tracing=true;OutputDebugStringA("JO blend trace started\n");MessageBeep(MB_OK);}
 }
 traceKeyWasDown=key;
 if(!tracing)return;
 if(traceCount==kTraceCapacity){StopTrace();return;}
 auto&r=traceRows[traceCount];r=TraceRow{};r.seq=unsigned(traceCount++);traceRow=&r;
 r.ms=GetTickCount();r.actor=a;r.state=(uintptr_t)s;r.flags=Read<uint32_t>(a+0x24);
 for(unsigned i=0;i<4;++i)if(Read<unsigned char>(0x03342a3c+"WASD"[i]))r.input|=1u<<i;
 r.requested=Read<uint32_t>(a+0x2bc);r.queued=Read<uint32_t>(a+0x2b8);r.actual=r.requested;
 r.beforeId=s->id;r.beforePrimary=s->primary;r.beforeSecondary=s->secondary;
 r.beforeRemaining=s->remaining;r.beforeWeight=s->weight;r.bottomBefore=s->lastBottom;
 r.bodyYaw=Read<uint32_t>(a+0x8c);r.viewYaw=Read<uint32_t>(a+0x10);r.cameraMode=Read<uint32_t>(0x00a890c8);
 for(unsigned j=0;j<3;++j)r.pos[j]=Read<int32_t>(a+4+4*j);
 r.oldSnapshot=snap.valid;r.matched=snap.Matches(a,s);r.eligible=LocalOnFoot(a,s);
 ReadName(s->targetEntry,r.currentName);
 if(r.eligible){
  r.primarySample=TraceSample(s->primary,r.originalPrimary);
  r.secondarySample=TraceSample(s->secondary,r.originalSecondary);
  r.nativeSample=TraceBlend(s->primary,s->secondary,s->weight,r.nativeBlend);
  r.effectiveSample=TraceBlend(r.matched?snap.frozen.Source():s->primary,s->secondary,s->weight,r.effectiveBlend);
 }
}
void TraceEnd(int32_t*out,State*s,uintptr_t a){
 if(!traceRow)return;auto&r=*traceRow;
 r.afterId=s->id;r.afterPrimary=s->primary;r.afterSecondary=s->secondary;
 r.afterRemaining=s->remaining;r.afterWeight=s->weight;r.bottomAfter=s->lastBottom;
 r.afterRequest=Read<uint32_t>(a+0x2bc);r.afterQueued=Read<uint32_t>(a+0x2b8);r.newSnapshot=snap.valid;
 ReadName(s->targetEntry,r.afterName);
 if(out){std::memcpy(r.root,out,sizeof r.root);r.hasRoot=true;}
 traceRow=nullptr;
}
bool Capture(Frozen&dst,const Track&a,const Track&b,float w){
 PerfScope scope(PerfId::Capture);
 ReadScope reads;
 if(!ValidTrack(a)||!ValidTrack(b)||Bones(a)!=Bones(b)||!std::isfinite(w)||w<0||w>1){TraceFailure(5);return false;}
 auto n=Bones(a);std::array<Quat,kMaxBones>pose{};
 const bool hasA=HasTranslation(a),hasB=HasTranslation(b),translated=hasA||hasB;
 std::array<Translation,kMaxBones>positions{};
 TranslationWindow transA{},transB{};
 if(translated&&(!PrepareTranslation(a,transA)||!PrepareTranslation(b,transB))){TraceFailure(9);return false;}
 const auto original=a.clip==(uintptr_t)dst.header.data()?b.clip:a.clip;
 if(translated&&!Readable(Read<uintptr_t>(original+0x18),n*kBoneRecordBytes)){TraceFailure(9);return false;}
 for(size_t i=0;i<n;++i){Quat p{},q{};if(!SampleQuat(a,i,p)||!SampleQuat(b,i,q)){TraceFailure(6);return false;}
  sampleSlerp(p.data(),q.data(),w,pose[i].data());
  for(float v:pose[i])if(!std::isfinite(v)){TraceFailure(7);return false;}
  if(translated){
   Translation x{},y{};
   if(!SampleTranslation(transA,i,x)||!SampleTranslation(transB,i,y)){TraceFailure(9);return false;}
   positions[i]=BlendTranslation(x,y,hasA,hasB,w);
   for(float v:positions[i])if(!std::isfinite(v)){TraceFailure(9);return false;}
  }
 }
 Event e{},f{},result{};sampleEvent(&a,&e);sampleEvent(&b,&f);
 for(size_t i=0;i<5;++i){result.v[i]=e.v[i]*(1-w)+f.v[i]*w;if(!std::isfinite(result.v[i])||std::abs(result.v[i])>100){TraceFailure(8);return false;}}
 dst.Prepare(original,n,pose,result,translated,positions);return true;
}
using BlendInit=void(__cdecl*)(Track*,uintptr_t,int,uint32_t,uint32_t);
void __cdecl BeginBlend(Track* track,uintptr_t clip,int duration,uint32_t phase,uint32_t flags){
 auto* p=pendingBlend;
 int adjusted=duration;
 if(p&&p->state&&track==&p->state->primary&&p->actor==Read<uintptr_t>(kLocal)){
  p->started=true;
  p->target=Read<uint32_t>(p->actor+0x2bc); // Native remaps have already occurred.
  p->nominal=duration;
  if(p->known&&p->target<p->before.size()){
   p->targetWeight=p->before[p->target];
   // Only shorten successful interruption captures. Ordinary transitions
   // and unsupported/mismatched states retain the original duration.
   if(jo_config::Get().Adaptive()&&p->captured&&p->hadBlend)adjusted=AdaptiveTicks(duration,p->targetWeight);
  }
  p->adjusted=adjusted;
 }
 reinterpret_cast<BlendInit>(kBlendInit)(track,clip,adjusted,phase,flags);
}
void __cdecl UpdateRootImpl(int32_t*out,State*s,uintptr_t a){
 auto original=[](int32_t* o,State* st,uintptr_t actor){
  NativeReadBarrier barrier;
  PerfScope scope(PerfId::NativeRoot);reinterpret_cast<Root>(kRoot)(o,st,actor);
 };
 if(a!=Read<uintptr_t>(kLocal)){original(out,s,a);return;}
 if(!LocalOnFoot(a,s)){TraceFailure(1);snap.valid=false;original(out,s,a);return;}
 const bool fixEnabled=jo_config::Get().animationBlendInterruption;
 bool frozen=fixEnabled&&snap.Matches(a,s);if(!frozen){if(snap.valid)TraceFailure(2);snap.valid=false;}
 uint32_t request=Read<uint32_t>(a+0x2bc);
 if(request!=s->id){
  // The destination only matters for an interrupted blend or diagnostics.
  const bool interrupted=s->secondary.clip&&s->remaining>0;
  const bool inspect=traceRow||(fixEnabled&&interrupted);
  const uint32_t actual=inspect?ActualRequest(a,s,request):request;
  const auto dest=inspect?Destination(s,actual):0;
  if(traceRow){auto&r=*traceRow;r.interrupted=s->secondary.clip&&s->remaining>0;r.actual=actual;r.dest=dest;
   r.hadSecondary=s->secondary.clip&&s->remaining>0;r.currentAllowed=MovementEntry(s->targetEntry);
   r.destinationAllowed=dest!=0;r.bonesMatch=dest&&Bones(s->secondary)==Bones({dest,0,0,1});
   if(actual<256&&Readable(s->table+actual*4,4))ReadName(Read<uintptr_t>(s->table+actual*4),r.destName);
  }
  if(!fixEnabled){frozen=false;}
  else if(s->secondary.clip&&s->remaining>0&&MovementEntry(s->targetEntry)&&dest&&Bones(s->secondary)==Bones({dest,0,0,1})){
   frozen=Capture(snap.frozen,frozen?snap.frozen.Source():s->primary,s->secondary,s->weight);
   if(perf.active){if(frozen)++perf.success;else ++perf.failure;}
   if(traceRow)traceRow->captured=frozen;
   if(pendingBlend&&pendingBlend->state==s)pendingBlend->captured=frozen;
  }else {if(traceRow&&traceRow->interrupted)TraceFailure(3);frozen=false;}
 }
 if(!frozen){snap.valid=false;original(out,s,a);return;}
 if(traceRow){traceRow->applied=true;traceRow->frozenValid=true;std::memcpy(traceRow->frozenSample,snap.frozen.events[0].v,sizeof traceRow->frozenSample);}
 if(perf.active)++perf.applied;
 Track saved=s->primary,source=snap.frozen.Source();s->primary=source;
 original(out,s,a);
 if(s->primary.clip==source.clip)s->primary=saved;
 const auto syntheticEvents=(uintptr_t)snap.frozen.frameEvents.data();
 if(s->frameEvent>=syntheticEvents&&s->frameEvent<syntheticEvents+sizeof(snap.frozen.frameEvents)){
   const Track& active=s->secondary.clip?s->secondary:s->primary;
   using FrameEvent=uintptr_t(__cdecl*)(const Track*);
   s->frameEvent=reinterpret_cast<FrameEvent>(0x00410ee0)(&active);
 }
 if(s->secondary.clip&&s->remaining>0)snap.Remember(a,s);else snap.valid=false;
}
void __cdecl UpdateRoot(int32_t*out,State*s,uintptr_t a){
 const bool local=a==Read<uintptr_t>(kLocal)&&a;
 if(local)PollPerf();
 PerfScope scope(PerfId::Root);
 if(!local){UpdateRootImpl(out,s,a);return;}
 ReadScope reads;
 if(jo_config::Get().animationBlendTelemetry)TraceBegin(out,s,a);
 if(!LocalOnFoot(a,s)){
  influence.valid=false;
  UpdateRootImpl(out,s,a);TraceEnd(out,s,a);return;
 }
 PendingBlend p{};p.actor=a;p.state=s;
 p.hadBlend=s->secondary.clip&&s->remaining>0;
 if(s->id<256){
  if(!p.hadBlend){p.source=OneState(s->id);p.before=p.source;p.known=true;}
  else if(influence.Matches(a,s)&&std::isfinite(s->weight)&&s->weight>=0&&s->weight<=1.00001f){
   p.source=influence.source;p.before=MixStates(p.source,s->id,s->weight);p.known=true;
  }
 }
 auto* prior=pendingBlend;pendingBlend=&p;
 UpdateRootImpl(out,s,a);
 pendingBlend=prior;
 // The native timer advances in the same tick as initialization. Retain the
 // source mixture; recompute effective weights next tick from the real alpha.
 if(!LocalOnFoot(a,s)||s->id>=256)influence.valid=false;
 else if(!s->secondary.clip||s->remaining<=0)influence.valid=false; // next tick seeds one state
 else if(p.started){
  if(p.known&&p.target==s->id&&(!p.hadBlend||p.captured))
   influence.Remember(a,s,p.before,p.captured);
  else influence.valid=false;
 }else if(p.known&&p.hadBlend)
  influence.Remember(a,s,p.source,snap.valid);
 else influence.valid=false;
 if(traceRow){
  auto&r=*traceRow;r.influenceKnown=p.known;r.blendStarted=p.started;r.adaptiveTarget=p.target;
  r.nominalTicks=p.nominal;r.adaptiveTicks=p.adjusted;r.existingTargetWeight=p.targetWeight;
  if(p.known){r.weightW=p.before[1];r.weightA=p.before[7];r.weightS=p.before[5];r.weightD=p.before[3];}
 }
 TraceEnd(out,s,a);
}
void __cdecl BuildPalette(Track*t,void*out){
 PerfScope scope(PerfId::Palette);
 auto original=[](Track* track,void* dest){
  NativeReadBarrier barrier;
  PerfScope native(PerfId::NativePalette);reinterpret_cast<Palette>(kPalette)(track,dest);
 };
 auto a=Read<uintptr_t>(kLocal);
 auto s=reinterpret_cast<State*>((uintptr_t)t-4);
 TraceRow* row=tracing&&traceCount&&a&&traceRows[traceCount-1].actor==a&&traceRows[traceCount-1].state==(uintptr_t)s?&traceRows[traceCount-1]:nullptr;
 if(row)++row->paletteCalls;
 // Do not query memory for unrelated player models or when no snapshot exists.
 if(!jo_config::Get().animationBlendInterruption||!snap.valid||!a||
    a!=snap.actor||s!=snap.state){original(t,out);return;}
 ReadScope reads;
 if(!LocalOnFoot(a,s)||!snap.Matches(a,s)){original(t,out);return;}
 if(row)++row->paletteFrozenCalls;
 State copy=*s;copy.primary=snap.frozen.Source();
 // 0x410da0 uses bind (or the real primary if no bind) to select the
 // matrix output path. A synthetic header must not change that selection.
 if(!copy.bind)copy.bind=s->primary.clip;
 {PerfScope frozen(PerfId::FrozenPalette);original(&copy.primary,out);}
}
std::array<unsigned char,5> Call(uintptr_t site,uintptr_t target){std::array<unsigned char,5>b{0xe8};uint32_t rel=uint32_t(target-site-5);std::memcpy(b.data()+1,&rel,4);return b;}
bool Match(uintptr_t p,const unsigned char*b,size_t n){return Readable(p,n)&&std::memcmp((void*)p,b,n)==0;}
bool Write(uintptr_t p,const unsigned char*b,size_t n){DWORD old=0;if(!VirtualProtect((void*)p,n,PAGE_EXECUTE_READWRITE,&old))return false;std::memcpy((void*)p,b,n);FlushInstructionCache(GetCurrentProcess(),(void*)p,n);DWORD ignored;VirtualProtect((void*)p,n,old,&ignored);return true;}
bool Install(){
 const auto& cfg=jo_config::Get();
 const bool paletteEnabled=cfg.animationBlendInterruption||cfg.animationBlendTelemetry||cfg.animationBlendProfiler;
 const bool blendEnabled=cfg.Adaptive()||cfg.animationBlendTelemetry;
 auto base=(uintptr_t)GetModuleHandleW(nullptr);if(base!=0x400000)return false;
 auto dos=(IMAGE_DOS_HEADER*)base;auto nt=(IMAGE_NT_HEADERS32*)(base+dos->e_lfanew);
 if(nt->Signature!=IMAGE_NT_SIGNATURE||nt->FileHeader.TimeDateStamp!=0x4a692d23||nt->OptionalHeader.SizeOfImage!=0x2f55000)return false;
 auto rootOld=Call(kRootCall,kRoot),palOld=Call(kPaletteCall,kPalette),blendOld=Call(kBlendInitCall,kBlendInit);
 const unsigned char root[]={0x83,0xec,0x18,0x53,0x55,0x56,0x8b,0x74,0x24,0x2c,0x57,0x8b,0x7c,0x24,0x34};
 const unsigned char palette[]={0x83,0xec,0x4c,0x53,0x55,0x56,0x8b,0x74,0x24,0x5c,0x83,0x7e,0x10,0x00};
 const unsigned char event[]={0x8b,0x54,0x24,0x04,0x8b,0x0a,0x8b,0x41,0x0c,0xdb,0x41,0x0c};
 const unsigned char slerp[]={0x8b,0x4c,0x24,0x08,0xd9,0x41,0x0c,0x83,0xec,0x10,0x56};
 const unsigned char blend[]={0x56,0x8b,0x74,0x24,0x08,0x85,0xf6,0x74,0x63,0x8b,0x44,0x24,0x0c,0x85,0xc0};
 if(!Match(kRootCall,rootOld.data(),5)||!Match(kRoot,root,sizeof root))return false;
 if(paletteEnabled&&(!Match(kPaletteCall,palOld.data(),5)||!Match(kPalette,palette,sizeof palette)))return false;
 if(blendEnabled&&(!Match(kBlendInitCall,blendOld.data(),5)||!Match(kBlendInit,blend,sizeof blend)))return false;
 if((cfg.animationBlendInterruption||cfg.animationBlendTelemetry)&&!Match(kEvent,event,sizeof event))return false;
 if(cfg.animationBlendInterruption&&!Match(kSlerp,slerp,sizeof slerp))return false;
 auto a=Call(kRootCall,(uintptr_t)&UpdateRoot),b=Call(kPaletteCall,(uintptr_t)&BuildPalette);
 if(!Write(kRootCall,a.data(),5))return false;
 if(paletteEnabled&&!Write(kPaletteCall,b.data(),5)){Write(kRootCall,rootOld.data(),5);return false;}
 auto c=Call(kBlendInitCall,(uintptr_t)&BeginBlend);
 if(blendEnabled&&!Write(kBlendInitCall,c.data(),5)){if(paletteEnabled)Write(kPaletteCall,palOld.data(),5);Write(kRootCall,rootOld.data(),5);return false;}
 return true;
}
INIT_ONCE once=INIT_ONCE_STATIC_INIT;
BOOL CALLBACK Once(PINIT_ONCE,PVOID,PVOID*){
 const auto& cfg=jo_config::Get();
 if(!cfg.animationBlendInterruption&&!cfg.animationBlendTelemetry&&!cfg.animationBlendProfiler){
  OutputDebugStringA("JO animation features disabled by winmm.ini\n");return TRUE;
 }
 OutputDebugStringA(Install()?"JO animation hooks installed\n":"JO animation hooks not installed (version/signature mismatch)\n");return TRUE;
}
}
void Initialize(){InitOnceExecuteOnce(&once,Once,nullptr,nullptr);}
}
