#pragma once
// SE_API marks data the engine shares with programs through its headers. It matters only when the
// engine is a DLL (SE_ENGINE_SHARED in CMake): functions are exported without it, data is not.
// State belongs in a .cpp: a static in an inline function, or an inline static member, gets one
// copy in the DLL and another in each program.
#if defined(_WIN32) && defined(SE_SHARED)
#ifdef SE_ENGINE_BUILD
#define SE_API __declspec(dllexport)
#else
#define SE_API __declspec(dllimport)
#endif
#else
#define SE_API
#endif
