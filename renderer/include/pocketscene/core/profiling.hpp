#pragma once
#ifdef TRACY_ENABLE
#include <tracy/Tracy.hpp>
#define PS_PROFILE_FRAME() FrameMark
#define PS_PROFILE_SCOPE(name) ZoneScopedN(name)
#define PS_PROFILE_ALLOC(ptr, size) TracyAlloc(ptr, size)
#define PS_PROFILE_FREE(ptr) TracyFree(ptr)
#else
#define PS_PROFILE_FRAME()
#define PS_PROFILE_SCOPE(name)
#define PS_PROFILE_ALLOC(ptr, size)
#define PS_PROFILE_FREE(ptr)
#endif
