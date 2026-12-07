/*
 * Darwin stand-in for the fixed-width types of <linux/types.h>, spelled as
 * drm-uapi/drm.h spells them on non-Linux, so both may be included.
 */
#pragma once

#include <stdint.h>

typedef int8_t   __s8;
typedef uint8_t  __u8;
typedef int16_t  __s16;
typedef uint16_t __u16;
typedef int32_t  __s32;
typedef uint32_t __u32;
typedef int64_t  __s64;
typedef uint64_t __u64;
