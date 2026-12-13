#pragma once

#ifdef AIMVAL_TRACY
#include <tracy/Tracy.hpp>
#define AV_TRACY_ZONE(name) ZoneScopedN(name)
#define AV_TRACY_FRAME_MARK() FrameMark
#define AV_TRACY_FRAME_MARK_NAMED(name) FrameMarkNamed(name)
#define AV_TRACY_SET_THREAD_NAME(name) tracy::SetThreadName(name)
#else
#define AV_TRACY_ZONE(name) ((void)0)
#define AV_TRACY_FRAME_MARK() ((void)0)
#define AV_TRACY_FRAME_MARK_NAMED(name) ((void)0)
#define AV_TRACY_SET_THREAD_NAME(name) ((void)0)
#endif
