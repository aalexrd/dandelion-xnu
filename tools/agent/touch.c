/*
 * Synthetic fingers, so that a test can drive the screen over the test agent.
 * Coordinates are in thousandths of the screen's width and height.
 *
 *   touch tap X Y [hold ms]
 *   touch swipe X1 Y1 X2 Y2 [ms] [hold at the end, ms]
 *   touch home          (the Home button; unlocks a phone without a passcode)
 *   (several of these in one run, with "wait MS" between them)
 */
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreate(CFAllocatorRef);
extern void IOHIDEventSystemClientDispatchEvent(IOHIDEventSystemClientRef, IOHIDEventRef);
extern IOHIDEventRef IOHIDEventCreateDigitizerEvent(CFAllocatorRef, uint64_t time, uint32_t transducer,
    uint32_t index, uint32_t identity, uint32_t mask, uint32_t buttons, double x, double y, double z,
    double pressure, double barrel, Boolean range, Boolean touch, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateDigitizerFingerEvent(CFAllocatorRef, uint64_t time, uint32_t index,
    uint32_t identity, uint32_t mask, double x, double y, double z, double pressure, double twist,
    Boolean range, Boolean touch, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateKeyboardEvent(CFAllocatorRef, uint64_t time, uint32_t page,
    uint32_t usage, Boolean down, uint32_t options);
extern void IOHIDEventAppendEvent(IOHIDEventRef, IOHIDEventRef, uint32_t);
extern void IOHIDEventSetIntegerValue(IOHIDEventRef, uint32_t field, long value);
extern void IOHIDEventSetSenderID(IOHIDEventRef, uint64_t);

#define HAND		3		/* kIOHIDDigitizerTransducerTypeHand */
#define RANGE		0x1
#define TOUCH		0x2
#define POSITION	0x4
#define INTEGRATED	0xb0019		/* kIOHIDEventFieldDigitizerIsDisplayIntegrated */

static IOHIDEventSystemClientRef client;

static void
finger(double x, double y, uint32_t mask, int down)
{
	uint64_t now = mach_absolute_time();
	IOHIDEventRef hand = IOHIDEventCreateDigitizerEvent(NULL, now, HAND, 0, 0, mask, 0, 0, 0, 0, 0, 0,
	    down, down, 0);
	IOHIDEventRef one = IOHIDEventCreateDigitizerFingerEvent(NULL, now, 1, 2, mask, x / 1000, y / 1000, 0,
	    0, 0, down, down, 0);

	IOHIDEventSetIntegerValue(hand, INTEGRATED, 1);
	IOHIDEventSetIntegerValue(one, INTEGRATED, 1);
	IOHIDEventAppendEvent(hand, one, 0);
	IOHIDEventSetSenderID(hand, 0x8000000817319375ULL);
	IOHIDEventSystemClientDispatchEvent(client, hand);
	CFRelease(one);
	CFRelease(hand);
}

static void
swipe(double x1, double y1, double x2, double y2, int ms, int hold)
{
	int steps = ms / 8 > 0 ? ms / 8 : 1;

	finger(x1, y1, RANGE | TOUCH, 1);
	for (int i = 1; i <= steps; i++) {
		usleep(8000);
		finger(x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps, POSITION, 1);
	}
	for (int t = 0; t < hold; t += 16) {
		usleep(16000);
		finger(x2, y2, POSITION, 1);
	}
	finger(x2, y2, RANGE | TOUCH, 0);
}

static void
button(uint32_t page, uint32_t usage)
{
	for (int down = 1; down >= 0; down--) {
		IOHIDEventRef event = IOHIDEventCreateKeyboardEvent(NULL, mach_absolute_time(), page, usage, down, 0);

		IOHIDEventSetSenderID(event, 0x8000000817319375ULL);
		IOHIDEventSystemClientDispatchEvent(client, event);
		CFRelease(event);
		usleep(60000);
	}
}

int
main(int argc, char **argv)
{
	client = IOHIDEventSystemClientCreate(NULL);
	if (client == NULL) {
		puts("no HID event system client");
		return 1;
	}
	usleep(200000);		/* the first events are lost before the client is connected */
	for (int a = 1; a < argc;) {
		const char *what = argv[a++];
		double v[6];
		int n = 0;

		while (a < argc && n < 6 && (argv[a][0] == '-' || (argv[a][0] >= '0' && argv[a][0] <= '9'))) {
			v[n++] = atof(argv[a++]);
		}
		if (strcmp(what, "tap") == 0 && n >= 2) {
			swipe(v[0], v[1], v[0], v[1], 40, n > 2 ? (int)v[2] : 0);
		} else if (strcmp(what, "swipe") == 0 && n >= 4) {
			swipe(v[0], v[1], v[2], v[3], n > 4 ? (int)v[4] : 250, n > 5 ? (int)v[5] : 0);
		} else if (strcmp(what, "home") == 0) {
			button(0x0c, 0x40);	/* consumer page, Menu */
		} else if (strcmp(what, "wait") == 0 && n == 1) {
			usleep((useconds_t)v[0] * 1000);
		} else {
			printf("bad command: %s\n", what);
			return 1;
		}
		printf("%s done\n", what);
		usleep(50000);
	}
	usleep(200000);
	return 0;
}
