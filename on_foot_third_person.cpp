#include <windows.h>
#include "jo_config.h"
#include <array>
#include <cstdint>
#include <cstring>
namespace jo_camera {
namespace {
static_assert(sizeof(void*)==4);
constexpr uintptr_t kGate=0x005ca1e2,kF4=0x0049c106,kToggle=0x0049c0ce;
// Stock request byte: 0=first-person, 1=default vehicle chase.
// Explicit chase command becomes 2; vehicle modes already accept any nonzero value.
constexpr unsigned char kGateOriginal[]={0x8b,0x82,0x68,0x01,0x00,0x00,0x83,0xf8,0x02,0x74,0x05,0x83,0xf8,0x05,0x75,0x02};
constexpr unsigned char kF4Original[]={0xc6,0x05,0xdf,0x60,0xa8,0x00,0x01};
constexpr unsigned char kToggleOriginal[]={0xc6,0x05,0xdf,0x60,0xa8,0x00,0x01};
constexpr unsigned char kRequest=2,kDefault=1;
// Entered only if request != 0. EDX is the local actor and ECX is zero.
// Reproduce native vehicle checks, then allow explicit chase on unattached infantry.
// Continue at original MOV ECX,EDI (mode 1), or skip it (mode 0).
__declspec(naked) void Gate(){
 __asm {
  mov eax, [edx+168h]
  cmp eax, 2
  je allow_chase
  cmp eax, 5
  je allow_chase
  test eax, eax
  jne deny_chase
  cmp dword ptr [edx+16ch], 0
  jne deny_chase
  cmp byte ptr ds:[00a860dfh], 2
  jne deny_chase
 allow_chase:
  push 005ca1f2h
  ret
 deny_chase:
  push 005ca1f4h
  ret
 }
}

constexpr uintptr_t kInputCall=0x0049d58b;
constexpr unsigned char kInputOriginal[]={0xe8,0x30,0xff,0xff,0xff};
template<class T>T& At(uintptr_t p){return *reinterpret_cast<T*>(p);}
bool Reserved(uint16_t k){return k==VK_NEXT||k==VK_END;}
void ClearPair(uint16_t& key,uint16_t& modifier){
 if(Reserved(key)||Reserved(modifier)){key=0;modifier=0;}
}
void ClearBindings(){
 // Native command records, plus the sorted help copy and editable controls table.
 for(uintptr_t base:{uintptr_t(0x008159a8),uintptr_t(0x00b23520)}){
  for(unsigned i=0;i<0x300;++i){
   const uintptr_t r=base+i*0x6c;
   ClearPair(At<uint16_t>(r+0x14),At<uint16_t>(r+0x1c));
   ClearPair(At<uint16_t>(r+0x16),At<uint16_t>(r+0x1e));
   if(Reserved(At<uint16_t>(r+0x20))){At<uint16_t>(r+0x20)=0;At<uint16_t>(r+0x18)=0;}
  }
 }
 const unsigned count=At<unsigned>(0x02550190);
 if(count<=0x3570/0x48){
  for(unsigned i=0;i<count;++i){
   const uintptr_t r=0x0254cc20+i*0x48;
   ClearPair(At<uint16_t>(r+0x18),At<uint16_t>(r+0x1c));
   ClearPair(At<uint16_t>(r+0x1a),At<uint16_t>(r+0x1e));
   if(Reserved(At<uint16_t>(r+0x22))){At<uint16_t>(r+0x22)=0;At<uint16_t>(r+0x20)=0;}
  }
 }
}
void __cdecl CameraKeys(){
 ClearBindings();
 const uintptr_t actor=At<uintptr_t>(0x00b75fc8);
 if(!actor||At<int>(0x00a890c8)!=1||At<uintptr_t>(0x00a890cc)!=actor||
    At<unsigned char>(0x00a860df)!=2||At<unsigned char>(0x00a860ec)||
    At<unsigned>(0x024c1928)||At<unsigned>(0x024c1880)||
    At<unsigned>(0x024c18d4)||At<unsigned>(0x024c18d8)||
    At<unsigned>(0x024c18e0)||At<unsigned>(0x00b3e308)||
    At<unsigned>(0x00a895a0)||At<unsigned char>(0x00a860dc)||
    At<unsigned>(actor+0x168)||At<uintptr_t>(actor+0x16c)||
    (At<unsigned>(actor+0x24)&2))return;
 DWORD pid=0;GetWindowThreadProcessId(GetForegroundWindow(),&pid);
 if(pid!=GetCurrentProcessId())return;
 const bool closer=At<unsigned char>(0x03342a3c+VK_NEXT)!=0;
 const bool farther=At<unsigned char>(0x03342a3c+VK_END)!=0;
 if(closer==farther)return;
 // Call the game's original action dispatcher, at native input cadence.
 using Action=void(__cdecl*)(int,int,int,int,int);
 reinterpret_cast<Action>(0x0049ad40)(closer?0x199:0x19a,0,0,0,0);
}
__declspec(naked) void InputHook(){
 __asm {
  pushfd
  pushad
  call CameraKeys
  popad
  popfd
  push 0049d4c0h
  ret
 }
}

bool Match(uintptr_t p,const void* b,size_t n){return std::memcmp((const void*)p,b,n)==0;}
bool Write(uintptr_t p,const void* b,size_t n){
 DWORD old=0;if(!VirtualProtect((void*)p,n,PAGE_EXECUTE_READWRITE,&old))return false;
 std::memcpy((void*)p,b,n);FlushInstructionCache(GetCurrentProcess(),(void*)p,n);
 DWORD ignored;VirtualProtect((void*)p,n,old,&ignored);return true;
}
bool Install(){
 const bool zoom=jo_config::Get().Zoom();
 auto base=(uintptr_t)GetModuleHandleW(nullptr);if(base!=0x400000)return false;
 auto dos=(IMAGE_DOS_HEADER*)base;auto nt=(IMAGE_NT_HEADERS32*)(base+dos->e_lfanew);
 if(nt->Signature!=IMAGE_NT_SIGNATURE||nt->FileHeader.TimeDateStamp!=0x4a692d23||nt->OptionalHeader.SizeOfImage!=0x2f55000)return false;
 constexpr unsigned char before[]={0x33,0xc9,0x38,0x0d,0xdf,0x60,0xa8,0x00,0x74,0x12};
 constexpr unsigned char after[]={0x8b,0xcf,0x80,0x3d,0xec,0x60,0xa8,0x00,0x00};
 constexpr unsigned char reset[]={0xc6,0x05,0xdf,0x60,0xa8,0x00,0x01};
 constexpr unsigned char first[]={0xc6,0x05,0xdf,0x60,0xa8,0x00,0x00};
 if((zoom&&!Match(kInputCall,kInputOriginal,sizeof kInputOriginal))||!Match(kGate-10,before,sizeof before)||!Match(kGate,kGateOriginal,sizeof kGateOriginal)||
 !Match(kGate+sizeof kGateOriginal,after,sizeof after)||!Match(kF4-6,kF4Original,sizeof kF4Original)||
 !Match(kToggle-6,kToggleOriginal,sizeof kToggleOriginal)||!Match(0x0042ca3c,reset,sizeof reset)||
 !Match(0x0049c084,first,sizeof first)||!Match(0x0049c0ea,first,sizeof first)||!Match(0x0049c0ad,first,sizeof first))return false;
 std::array<unsigned char,sizeof kGateOriginal> jump{};jump.fill(0x90);jump[0]=0xe9;
 uint32_t rel=uint32_t((uintptr_t)&Gate-kGate-5);std::memcpy(jump.data()+1,&rel,4);
 std::array<unsigned char,5> input{0xe8};
 uint32_t inputRel=uint32_t((uintptr_t)&InputHook-kInputCall-5);
 std::memcpy(input.data()+1,&inputRel,4);
 if(!Write(kF4,&kRequest,1))return false;
 if(!Write(kToggle,&kRequest,1)){Write(kF4,&kDefault,1);return false;}
 if(!Write(kGate,jump.data(),jump.size())){Write(kToggle,&kDefault,1);Write(kF4,&kDefault,1);return false;}
 if(zoom&&!Write(kInputCall,input.data(),input.size())){
  Write(kGate,kGateOriginal,sizeof kGateOriginal);
  Write(kToggle,&kDefault,1);Write(kF4,&kDefault,1);return false;
 }
 if(zoom)ClearBindings();
 return true;
}
INIT_ONCE once=INIT_ONCE_STATIC_INIT;
BOOL CALLBACK Once(PINIT_ONCE,PVOID,PVOID*){
 if(!jo_config::Get().onFootThirdPerson){OutputDebugStringA("JO camera features disabled by winmm.ini\n");return TRUE;}
 OutputDebugStringA(Install()?"JO On-Foot Third Person View installed\n":"JO On-Foot Third Person View not installed (version/signature mismatch)\n");return TRUE;
}
}
void Initialize(){InitOnceExecuteOnce(&once,Once,nullptr,nullptr);}
}
