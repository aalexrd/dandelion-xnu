/* The panel, half size, as raw BGRA on stdout after a "SHOT w h" line (topng.py makes a PNG of it).
 * Build: iphoneos clang -framework CoreFoundation -framework IOSurface; sign with gpu/userspace/zink/ent.plist */
#include <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>

int main(void)
{
	for (uint32_t id = 1; id < 64; id++) {
		IOSurfaceRef s = IOSurfaceLookup(id);

		if (!s)
			continue;
		if (IOSurfaceGetWidth(s) != 720 || IOSurfaceGetHeight(s) != 1600) {
			CFRelease(s);
			continue;
		}
		const uint8_t *base = IOSurfaceGetBaseAddress(s);
		size_t row = IOSurfaceGetBytesPerRow(s);
		uint32_t *half = malloc(360 * 800 * 4);

		for (int y = 0; y < 800; y++)
			for (int x = 0; x < 360; x++)
				half[y * 360 + x] = *(const volatile uint32_t *)(base + (size_t)y * 2 * row + x * 8);
		printf("SHOT 360 800\n");
		fflush(stdout);
		for (size_t at = 0; at < 360 * 800 * 4;) {
			ssize_t n = write(1, (char *)half + at, 360 * 800 * 4 - at);
			if (n <= 0)
				return 1;
			at += (size_t)n;
		}
		return 0;
	}
	printf("no panel surface\n");
	return 1;
}
