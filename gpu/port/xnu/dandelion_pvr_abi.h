/*
 * The IOKit interface between the "DandelionPVR" kernel service and userspace.
 * It replaces what img-pvr gets from /dev/dri/renderD*, mmap and sync files on
 * Linux. Include from both sides.
 */
#ifndef DANDELION_PVR_ABI_H
#define DANDELION_PVR_ABI_H

#include <stdint.h>

#define DANDELION_PVR_SERVICE	"DandelionPVR"
#define DANDELION_PVR_ABI	1

/*
 * Fences and timelines are numbers in ranges that no real file descriptor
 * reaches, so userspace can hand them around where Linux code expects fds
 * (including inside the job kick structures) and still tell them apart.
 */
#define DANDELION_PVR_FENCE_BASE	0x40000000
#define DANDELION_PVR_TIMELINE_BASE	0x41000000

enum {
	/* struct in: dandelion_pvr_bridge. scalar out: [0] PVRSRV_ERROR of dispatch */
	kDandelionPVRBridge = 0,
	/* scalar in: [0] PMR handle. scalar out: [0] address, [1] size */
	kDandelionPVRMap,
	/* scalar in: [0] address returned by Map */
	kDandelionPVRUnmap,
	/* scalar out: [0] timeline */
	kDandelionPVRTimelineCreate,
	/* scalar in: [0] timeline */
	kDandelionPVRTimelineDestroy,
	/* scalar in: [0] fence, [1] timeout ms. scalar out: [0] 0 done, 1 timeout, 2 error */
	kDandelionPVRFenceWait,
	/* scalar in: [0] fence, [1] fence. scalar out: [0] merged fence */
	kDandelionPVRFenceMerge,
	/* scalar in: [0] fence. scalar out: [0] new fence */
	kDandelionPVRFenceDup,
	/* scalar in: [0] fence */
	kDandelionPVRFenceClose,
	/* scalar out: [0] DANDELION_PVR_ABI, [1] GPU page shift */
	kDandelionPVRInfo,
	kDandelionPVRMethodCount
};

struct dandelion_pvr_bridge {
	uint32_t bridge_id;
	uint32_t func_id;
	uint64_t in_ptr;
	uint64_t out_ptr;
	uint32_t in_size;
	uint32_t out_size;
};

#endif
