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
 *
 * With -Ddevice_gate_signer=<Team ID> the library must carry a valid signature by that team before it is loaded; one
 * signed by anyone else, or not signed, counts as missing. The file checked is the file loaded: its device and inode
 * are compared before the check and after loading.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef WMT_DEVICE_GATE_SIGNER
#define WMT_DEVICE_GATE_SIGNER ""
#endif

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

// wmtgate.dylib in the folder of this library (winemetal.so), as @loader_path would find it.
static int
gate_path(char *path, size_t size) {
  Dl_info info;
  if (!dladdr((const void *)&gate_path, &info) || !info.dli_fname)
    return 0;
  const char *slash = strrchr(info.dli_fname, '/');
  if (!slash)
    return 0;
  int n = snprintf(path, size, "%.*s/wmtgate.dylib", (int)(slash - info.dli_fname), info.dli_fname);
  return n > 0 && (size_t)n < size;
}

// A valid signature by `signer` on the file at `path`. Checked on disk, before anything in it runs.
static int
signed_by(const char *path, const char *signer) {
  char text[256];
  if (snprintf(text, sizeof(text), "anchor apple generic and certificate leaf[subject.OU] = \"%s\"", signer) >=
      (int)sizeof(text))
    return 0;
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), false);
  CFStringRef requirement_text = CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
  SecStaticCodeRef code = NULL;
  SecRequirementRef requirement = NULL;
  OSStatus status = errSecParam;
  if (url && requirement_text && SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess &&
      SecRequirementCreateWithString(requirement_text, kSecCSDefaultFlags, &requirement) == errSecSuccess)
    status = SecStaticCodeCheckValidity(code, kSecCSStrictValidate | kSecCSCheckAllArchitectures, requirement);
  if (requirement)
    CFRelease(requirement);
  if (code)
    CFRelease(code);
  if (requirement_text)
    CFRelease(requirement_text);
  if (url)
    CFRelease(url);
  return status == errSecSuccess;
}

static int
same_file(const struct stat *a, const struct stat *b) {
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
         a->st_mtimespec.tv_sec == b->st_mtimespec.tv_sec && a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec;
}

// The gate library, or NULL when it is missing or, with a signer set, not signed by it.
static void *
load_gate(void) {
  const char *signer = WMT_DEVICE_GATE_SIGNER;
  char path[PATH_MAX];
  if (!gate_path(path, sizeof(path)))
    return NULL;
  if (!signer[0])
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
  struct stat before, after;
  if (stat(path, &before) != 0)
    return NULL;
  if (!signed_by(path, signer)) {
    fprintf(stderr, "winemetal: device gate library is not signed as expected\n");
    return NULL;
  }
  void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (lib && (stat(path, &after) != 0 || !same_file(&before, &after))) {
    fprintf(stderr, "winemetal: device gate library changed while loading\n");
    return NULL; // left loaded on purpose: a library that ran its initialisers cannot be trusted to unload cleanly
  }
  return lib;
}

static void
run_gate(void *unused) {
  (void)unused;
  void *lib = load_gate();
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
