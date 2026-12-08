// Must match the defines Jolt.lib was built with (jolt\build-ic, CROSS_PLATFORM_DETERMINISTIC=ON),
// otherwise struct layouts differ. Include this before any Jolt header.
#pragma once
#ifndef JPH_CROSS_PLATFORM_DETERMINISTIC
#define JPH_FLOATING_POINT_EXCEPTIONS_ENABLED
#define JPH_CROSS_PLATFORM_DETERMINISTIC
#define JPH_OBJECT_LAYER_BITS 16
#define JPH_USE_DX12
#define JPH_USE_CPU_COMPUTE
#define JPH_DEBUG_RENDERER
#define JPH_PROFILE_ENABLED
#define JPH_USE_AVX2
#define JPH_USE_AVX
#define JPH_USE_SSE4_1
#define JPH_USE_SSE4_2
#define JPH_USE_LZCNT
#define JPH_USE_TZCNT
#define JPH_USE_F16C
#endif
