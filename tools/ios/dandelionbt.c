/*
 * libdandelionbt.dylib: inserted into iOS's BlueTool (kernel patch 0143,
 * boot-arg dbt=1). BlueTool brings up a Broadcom chip before bluetoothd opens
 * it; this phone's controller is MediaTek's and the kernel has already started
 * it, so BlueTool's service is answered here with "done" and BlueTool's own
 * main never runs.
 *
 * Adapted from bluetool_serves() in userland/src/inject.c of
 * github.com/Yousef13710/IOS-for-Merlinx (MIT License, Copyright (c) 2026
 * Yousef13710 & HakiOS Contributors).
 *
 * Built by CI with the iPhoneOS SDK. Lines go to /dev/console, and so into the
 * kernel's on-disk log.
 */
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The iOS SDK marks the Mach service API unavailable, so declare it here. */
typedef void *xpc_object_t;
typedef const struct _xpc_type_s *xpc_type_t;
extern const struct _xpc_type_s _xpc_type_connection, _xpc_type_dictionary;
extern xpc_object_t xpc_connection_create_mach_service(const char *name, dispatch_queue_t queue, uint64_t flags);
extern void xpc_connection_set_event_handler(xpc_object_t connection, void (^handler)(xpc_object_t));
extern void xpc_connection_resume(xpc_object_t connection);
extern void xpc_connection_send_message(xpc_object_t connection, xpc_object_t message);
extern xpc_type_t xpc_get_type(xpc_object_t object);
extern xpc_object_t xpc_dictionary_create_reply(xpc_object_t original);
extern void xpc_dictionary_set_int64(xpc_object_t dictionary, const char *key, int64_t value);
extern void xpc_dictionary_set_string(xpc_object_t dictionary, const char *key, const char *value);
extern char *xpc_copy_description(xpc_object_t object);
extern void xpc_release(xpc_object_t object);

#define XPC_LISTENER 1

static void
say(const char *what, const char *detail)
{
	char line[400];
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	int n = snprintf(line, sizeof(line), "DANDELION BT: BlueTool: %s %s\n", what, detail);

	if (fd >= 0) {
		if (n > 0) {
			(void)write(fd, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
		}
		close(fd);
	}
}

static void
serve(void)
{
	xpc_object_t listener = xpc_connection_create_mach_service("com.apple.BlueTool", NULL, XPC_LISTENER);

	say("com.apple.BlueTool is ours", "");
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != &_xpc_type_connection) {
			return;
		}
		xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
			if (xpc_get_type(message) != &_xpc_type_dictionary) {
				return;
			}
			char *text = xpc_copy_description(message);

			say("asked", text != NULL ? text : "(?)");
			free(text);
			xpc_object_t reply = xpc_dictionary_create_reply(message);

			if (reply != NULL) {
				xpc_dictionary_set_int64(reply, "result", 0);
				xpc_dictionary_set_int64(reply, "manufacturer", 15);
				xpc_dictionary_set_string(reply, "firmware", "MT6631");
				xpc_dictionary_set_string(reply, "output", "");
				xpc_connection_send_message(peer, reply);
				xpc_release(reply);
			}
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	dispatch_main();
}

__attribute__((constructor)) static void
dandelionbt_init(void)
{
	if (strcmp(getprogname(), "BlueTool") == 0) {
		serve();
	}
}
