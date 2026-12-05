/*
 * Device gate: lets a deployment decide whether Metal devices are offered to the application.
 *
 * Built with -Ddevice_gate=optional or =required, winemetal.so loads wmtgate.dylib from its own folder the first
 * time the application enumerates devices and calls
 *
 *     int wmt_gate_check(char *message, size_t size);
 *
 * 0 offers the devices as usual. Any other value offers none (the application finds no adapter) and the
 * terminated text in `message` is shown to the user once, without waiting for it to be dismissed. With `optional` a missing library offers the devices;
 * with `required` it offers none. The default, `disabled`, never loads anything.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>

#define DEVICE_GATE_OPTIONAL 1
#define DEVICE_GATE_REQUIRED 2

typedef int (*wmt_gate_check_fn)(char *message, size_t size);

static int gate_open = 1;
static char gate_message[512];

// CFUserNotificationDisplayNotice returns only when the notice is dismissed, and a background process may never get a
// window for it. It runs on its own thread so that a refusal never holds up the thread that asked for the devices.
static void *
show_message(void *unused) {
  (void)unused;
  CFStringRef text = CFStringCreateWithCString(NULL, gate_message, kCFStringEncodingUTF8);
  if (!text)
    return NULL;
  CFUserNotificationDisplayNotice(0, kCFUserNotificationStopAlertLevel, NULL, NULL, NULL,
                                  CFSTR("The game cannot start"), text, NULL);
  CFRelease(text);
  return NULL;
}

static void
run_gate(void *unused) {
  (void)unused;
  void *lib = dlopen("@loader_path/wmtgate.dylib", RTLD_NOW | RTLD_LOCAL);
  wmt_gate_check_fn check = lib ? (wmt_gate_check_fn)dlsym(lib, "wmt_gate_check") : NULL;
  if (!check) {
    if (WMT_DEVICE_GATE == DEVICE_GATE_REQUIRED) {
      gate_open = 0;
      snprintf(gate_message, sizeof(gate_message), "A required graphics component is missing or damaged.");
    }
  } else if (check(gate_message, sizeof(gate_message)) != 0) {
    gate_open = 0;
    gate_message[sizeof(gate_message) - 1] = 0;
  }
  if (!gate_open) {
    fprintf(stderr, "winemetal: device gate closed: %s\n", gate_message);
    pthread_t thread;
    if (pthread_create(&thread, NULL, show_message, NULL) == 0)
      pthread_detach(thread);
  }
}

int
device_gate_allows(void) {
#if WMT_DEVICE_GATE
  static dispatch_once_t once;
  dispatch_once_f(&once, NULL, run_gate);
  return gate_open;
#else
  return 1;
#endif
}
