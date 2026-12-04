#pragma once

// Layout headers are included by C++ and by their owning Slang module. Keep host
// initializers out of Slang and export the same fields to shader importers.
#ifdef __cplusplus
#define FND_GPU_PUBLIC
#define FND_GPU_DEFAULT(value) {value}
#define FND_GPU_CONST inline constexpr
#else
#define FND_GPU_PUBLIC public
#define FND_GPU_DEFAULT(value)
#define FND_GPU_CONST public static const
#endif
