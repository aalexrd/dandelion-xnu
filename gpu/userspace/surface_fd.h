/*
 * Contents of an anonymous temporary file used to carry an IOSurface ID through
 * the OpenGL and Vulkan external-memory APIs. Ordinary file descriptors can be
 * duplicated and closed by Mesa without losing the surface identity.
 */
#ifndef DANDELION_SURFACE_FD_H
#define DANDELION_SURFACE_FD_H

#include <stdint.h>

#define DANDELION_SURFACE_FD_MAGIC UINT64_C(0x44504d5253555246)
#define DANDELION_SURFACE_FD_BASE UINT32_C(0x42000000)
#define DANDELION_SURFACE_ID_LIMIT 4096u

struct dandelion_surface_fd {
	uint64_t magic;
	uint32_t surface_id;
	uint32_t reserved;
};

#endif
