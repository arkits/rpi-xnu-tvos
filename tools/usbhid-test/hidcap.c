/* Print a USB HID device's raw input reports on macOS (the device must be plugged into the Mac). */
#include <IOKit/hid/IOHIDManager.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static uint8_t buf[64];
static void cb(void *ctx, IOReturn r, void *sender, IOHIDReportType type, uint32_t id, uint8_t *rep, CFIndex len) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    printf("%ld.%03ld len %ld:", ts.tv_sec % 1000, ts.tv_nsec / 1000000, (long)len);
    for (CFIndex i = 0; i < len; i++) printf(" %02x", rep[i]);
    printf("\n"); fflush(stdout);
}
int main(int argc, char **argv) {
    /* usage: hidcap [vendor-id-hex]   (default 1915: the Nordic air-mouse receiver) */
    IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, 0);
    int vid = argc > 1 ? (int)strtol(argv[1], NULL, 16) : 0x1915; CFNumberRef v = CFNumberCreate(0, kCFNumberIntType, &vid);
    const void *k[] = {CFSTR(kIOHIDVendorIDKey)}, *val[] = {v};
    CFDictionaryRef d = CFDictionaryCreate(0, k, val, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOHIDManagerSetDeviceMatching(m, d);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOReturn r = IOHIDManagerOpen(m, kIOHIDOptionsTypeNone);
    printf("open %x\n", r);
    CFSetRef set = IOHIDManagerCopyDevices(m);
    if (!set) { printf("no devices\n"); return 1; }
    CFIndex n = CFSetGetCount(set); const void *devs[16]; CFSetGetValues(set, devs);
    for (CFIndex i = 0; i < n && i < 16; i++) {
        IOHIDDeviceRef dev = (IOHIDDeviceRef)devs[i];
        printf("device %ld open %x\n", (long)i, IOHIDDeviceOpen(dev, 0));
        IOHIDDeviceRegisterInputReportCallback(dev, buf, sizeof(buf), cb, NULL);
    }
    fflush(stdout);
    CFRunLoopRun();
}
