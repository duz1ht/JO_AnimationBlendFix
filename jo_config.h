#pragma once
#include <windows.h>
#include <cwchar>
#include <cstring>
#include <cstddef>
namespace jo_config {
struct Settings {
 bool animationBlendInterruption=true;
 bool adaptiveBlendDuration=true;
 bool animationBlendTelemetry=true;
 bool animationBlendProfiler=false;
 bool onFootThirdPerson=true;
 bool thirdPersonZoom=true;
 bool Adaptive()const{return animationBlendInterruption&&adaptiveBlendDuration;}
 bool Zoom()const{return onFootThirdPerson&&thirdPersonZoom;}
};
inline bool ReadFlag(const wchar_t* path,const wchar_t* section,const wchar_t* key,bool fallback){
 wchar_t value[16]{};
 GetPrivateProfileStringW(section,key,fallback?L"1":L"0",value,16,path);
 if(wcscmp(value,L"0")==0)return false;
 if(wcscmp(value,L"1")==0)return true;
 return fallback;
}
inline Settings Load(const wchar_t* path){
 Settings s;
 s.animationBlendInterruption=ReadFlag(path,L"Animation",L"AnimationBlendInterruption",s.animationBlendInterruption);
 s.adaptiveBlendDuration=ReadFlag(path,L"Animation",L"AdaptiveBlendDuration",s.adaptiveBlendDuration);
 s.animationBlendTelemetry=ReadFlag(path,L"Diagnostics",L"AnimationBlendTelemetry",s.animationBlendTelemetry);
 s.animationBlendProfiler=ReadFlag(path,L"Diagnostics",L"AnimationBlendProfiler",s.animationBlendProfiler);
 s.onFootThirdPerson=ReadFlag(path,L"Camera",L"OnFootThirdPerson",s.onFootThirdPerson);
 s.thirdPersonZoom=ReadFlag(path,L"Camera",L"ThirdPersonZoom",s.thirdPersonZoom);
 return s;
}
inline const Settings& Get(){
 static const Settings settings=[]{
  HMODULE module=nullptr;wchar_t path[MAX_PATH]{};
  if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
       reinterpret_cast<LPCWSTR>(&Load),&module))return Settings{};
  DWORD n=GetModuleFileNameW(module,path,MAX_PATH);
  if(!n||n>=MAX_PATH)return Settings{};
  wchar_t* slash=wcsrchr(path,L'\\');
  constexpr wchar_t name[]=L"winmm.ini";
  if(!slash||size_t(slash+1-path)+sizeof(name)/sizeof(name[0])>MAX_PATH)return Settings{};
  memcpy(slash+1,name,sizeof name);
  return Load(path);
 }();
 return settings;
}
}
