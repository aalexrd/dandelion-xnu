/* Darwin stand-in for the two macros drm-uapi/pvr_drm.h takes from Linux. */
#pragma once

#define _BITUL(x)  (1UL << (x))
#define _BITULL(x) (1ULL << (x))
