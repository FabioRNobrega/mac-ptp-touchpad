// ptp-touchpad: user-space driver for Bluetooth keyboards with a Windows
// Precision Touchpad (PTP) on macOS.
//
// macOS does not switch PTP touchpads into touchpad mode (Linux hid-multitouch
// and Windows do), so the touchpad stays silent. This program:
//   1. finds the keyboard through IOHIDManager,
//   2. writes Input Mode = 3 (feature report 0x0F) and enables the surface and
//      button (feature report 0x0C), as Linux does,
//   3. reads touch reports (input report 0x07) and posts macOS mouse events.
//
// Build:  make            Run:  ./ptp-touchpad [--probe|--check] [options]

#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/hidsystem/IOHIDEventSystemClient.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDServiceClient.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Report layout, decoded from this keyboard's HID report descriptor.
#define RID_TOUCH        0x07  // input: 4 x {flags, X16, Y16}, scan16, count8, button
#define RID_INPUT_MODE   0x0F  // feature: 0 = mouse, 3 = precision touchpad
#define RID_SELECTIVE    0x0C  // feature: bit0 surface on, bit1 button on
#define TOUCH_LEN        25    // including the report ID byte
#define SLOTS            4
#define X_MAX            1684  // logical maximum of X
#define Y_MAX            836   // logical maximum of Y

enum { MODE_RUN, MODE_PROBE, MODE_CHECK };

static int    g_mode    = MODE_RUN;
static long   g_vendor  = 0x0A5C;
static long   g_product = 0x0000;
static double g_speed   = 1.0;
static double g_scroll  = 1.0;
static int    g_tap     = 1;
static int    g_verbose = 0;
static int    g_natural = 1;
static int    g_need_conf = 1;
static int    g_force   = 0;     // drive touchpads with an unknown report layout
static int    g_swap_cmd_ctrl = 0; // swap Control and Command on this keyboard
static int    g_corner  = 1;     // bottom-right press = right click
static double g_area_h  = 0.20; // button strip height as a fraction of the pad
static uint8_t g_buf[128];
static IOHIDDeviceRef g_dev = NULL;

// ---------------------------------------------------------------- utilities

static double now_s(void) { return CFAbsoluteTimeGetCurrent(); }
static int le16(const uint8_t *p) { return p[0] | (p[1] << 8); }

static int has_touchpad_usage(IOHIDDeviceRef dev) {
    CFArrayRef pairs = IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDDeviceUsagePairsKey));
    if (!pairs || CFGetTypeID(pairs) != CFArrayGetTypeID()) return 0;
    for (CFIndex i = 0; i < CFArrayGetCount(pairs); i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(pairs, i);
        CFNumberRef pg = CFDictionaryGetValue(d, CFSTR(kIOHIDDeviceUsagePageKey));
        CFNumberRef us = CFDictionaryGetValue(d, CFSTR(kIOHIDDeviceUsageKey));
        int page = 0, usage = 0;
        if (pg) CFNumberGetValue(pg, kCFNumberIntType, &page);
        if (us) CFNumberGetValue(us, kCFNumberIntType, &usage);
        if (page == 0x0D && usage == 0x05) return 1;  // Digitizer / Touch Pad
    }
    return 0;
}

// The report layout below is hard-coded from one keyboard's descriptor. Make sure
// a matched device uses the same layout: touchpad collection with report 0x07,
// X max 1684 and Y max 836.
static int has_known_layout(IOHIDDeviceRef dev) {
    static const uint8_t sig[]  = {0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, 0x85, RID_TOUCH};
    static const uint8_t xmax[] = {0x26, X_MAX & 0xFF, X_MAX >> 8};
    static const uint8_t ymax[] = {0x26, Y_MAX & 0xFF, Y_MAX >> 8};
    CFDataRef d = IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDReportDescriptorKey));
    if (!d || CFGetTypeID(d) != CFDataGetTypeID()) return 0;
    const uint8_t *p = CFDataGetBytePtr(d);
    CFIndex n = CFDataGetLength(d);
    int found_sig = 0, found_x = 0, found_y = 0;
    for (CFIndex i = 0; i + (CFIndex)sizeof sig <= n; i++) {
        if (!memcmp(p + i, sig, sizeof sig)) found_sig = 1;
        if (!memcmp(p + i, xmax, sizeof xmax)) found_x = 1;
        if (!memcmp(p + i, ymax, sizeof ymax)) found_y = 1;
    }
    return found_sig && found_x && found_y;
}

// ------------------------------------------------------------ key remapping
//
// Swap Control and Command on this keyboard only, so a Windows-layout keyboard
// gets Ctrl+C / Ctrl+V. This sets the same per-device "UserKeyMapping" property
// as `hidutil property --set`. macOS drops it when the keyboard disconnects, so
// it is applied again every time the keyboard is matched.

static int number_prop(IOHIDServiceClientRef s, CFStringRef key, long *out) {
    CFTypeRef v = IOHIDServiceClientCopyProperty(s, key);
    int ok = v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, kCFNumberLongType, out);
    if (v) CFRelease(v);
    return ok;
}

static CFDictionaryRef key_pair(uint64_t src, uint64_t dst) {
    CFNumberRef s = CFNumberCreate(NULL, kCFNumberSInt64Type, &src);
    CFNumberRef d = CFNumberCreate(NULL, kCFNumberSInt64Type, &dst);
    const void *k[] = {CFSTR("HIDKeyboardModifierMappingSrc"), CFSTR("HIDKeyboardModifierMappingDst")};
    const void *v[] = {s, d};
    CFDictionaryRef dict = CFDictionaryCreate(NULL, k, v, 2, &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    CFRelease(s); CFRelease(d);
    return dict;
}

// Returns the number of keyboard services the mapping was applied to.
static int apply_key_mapping(void) {
    // HID keyboard page (7) usages: Left Ctrl E0, Left GUI/Command E3,
    // Right Ctrl E4, Right GUI/Command E7.
    const uint64_t P = 0x700000000ULL;
    CFDictionaryRef pairs[] = {
        key_pair(P | 0xE0, P | 0xE3), key_pair(P | 0xE3, P | 0xE0),
        key_pair(P | 0xE4, P | 0xE7), key_pair(P | 0xE7, P | 0xE4),
    };
    CFArrayRef map = CFArrayCreate(NULL, (const void **)pairs, 4, &kCFTypeArrayCallBacks);
    for (int i = 0; i < 4; i++) CFRelease(pairs[i]);

    int applied = 0;
    IOHIDEventSystemClientRef client = IOHIDEventSystemClientCreateSimpleClient(NULL);
    CFArrayRef services = client ? IOHIDEventSystemClientCopyServices(client) : NULL;
    for (CFIndex i = 0; services && i < CFArrayGetCount(services); i++) {
        IOHIDServiceClientRef s = (IOHIDServiceClientRef)CFArrayGetValueAtIndex(services, i);
        long vid = -1, pid = -1;
        if (!number_prop(s, CFSTR(kIOHIDVendorIDKey), &vid) || vid != g_vendor) continue;
        if (!number_prop(s, CFSTR(kIOHIDProductIDKey), &pid) || pid != g_product) continue;
        if (!IOHIDServiceClientConformsTo(s, kHIDPage_GenericDesktop, kHIDUsage_GD_Keyboard)) continue;
        if (IOHIDServiceClientSetProperty(s, CFSTR("UserKeyMapping"), map)) applied++;
    }
    if (services) CFRelease(services);
    if (client) CFRelease(client);
    CFRelease(map);
    return applied;
}

static int g_map_tries = 0;

static void key_mapping_retry(CFRunLoopTimerRef timer, void *info) {
    (void)info;
    int n = apply_key_mapping();
    if (n > 0 || ++g_map_tries >= 10) {
        printf(n > 0 ? "Control and Command swapped on this keyboard.\n"
                     : "Could not swap Control and Command: keyboard service not found.\n");
        fflush(stdout);
        CFRunLoopTimerInvalidate(timer);
    }
}

// The keyboard's event service can appear a moment after the device itself,
// so try now and then once a second for up to 10 seconds.
static void schedule_key_mapping(void) {
    g_map_tries = 0;
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 1.0, 0, 0,
                                               key_mapping_retry, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopDefaultMode);
    CFRelease(t);
}

static int get_feature(IOHIDDeviceRef dev, uint8_t rid) {
    uint8_t b[8] = {rid};
    CFIndex len = sizeof b;
    IOReturn r = IOHIDDeviceGetReport(dev, kIOHIDReportTypeFeature, rid, b, &len);
    if (r != kIOReturnSuccess) return -(int)(r & 0xFFFF) - 1;
    return len >= 2 ? b[1] : b[0];
}

static IOReturn set_feature(IOHIDDeviceRef dev, uint8_t rid, uint8_t val) {
    uint8_t b[2] = {rid, val};
    return IOHIDDeviceSetReport(dev, kIOHIDReportTypeFeature, rid, b, sizeof b);
}

static void enable_touchpad(IOHIDDeviceRef dev) {
    int before = get_feature(dev, RID_INPUT_MODE);
    IOReturn r1 = set_feature(dev, RID_INPUT_MODE, 3);
    IOReturn r2 = set_feature(dev, RID_SELECTIVE, 0x03);
    int after = get_feature(dev, RID_INPUT_MODE);
    printf("Input mode: before=%d  set(3)=0x%08x  surface/button set=0x%08x  after=%d\n",
           before, r1, r2, after);
    fflush(stdout);
}

// ---------------------------------------------------------- event posting

static CGPoint cursor_pos(void) {
    CGEventRef e = CGEventCreate(NULL);
    CGPoint p = CGEventGetLocation(e);
    CFRelease(e);
    return p;
}

static CGPoint clamp_to_displays(CGPoint np, CGPoint old) {
    CGDirectDisplayID d;
    uint32_t n = 0;
    if (CGGetDisplaysWithPoint(np, 1, &d, &n) == kCGErrorSuccess && n > 0) return np;
    if (CGGetDisplaysWithPoint(old, 1, &d, &n) != kCGErrorSuccess || n == 0) d = CGMainDisplayID();
    CGRect b = CGDisplayBounds(d);
    if (np.x < b.origin.x) np.x = b.origin.x;
    if (np.y < b.origin.y) np.y = b.origin.y;
    if (np.x > b.origin.x + b.size.width - 1) np.x = b.origin.x + b.size.width - 1;
    if (np.y > b.origin.y + b.size.height - 1) np.y = b.origin.y + b.size.height - 1;
    return np;
}

static int           g_btn_down = 0;
static CGMouseButton g_btn_which = kCGMouseButtonLeft;
static double        g_last_click_t = 0;
static CGPoint       g_last_click_p;
static int           g_click_state = 0;

static void post_move(double dx, double dy) {
    CGPoint old = cursor_pos();
    CGPoint np = clamp_to_displays(CGPointMake(old.x + dx, old.y + dy), old);
    CGEventType t = kCGEventMouseMoved;
    if (g_btn_down) t = g_btn_which == kCGMouseButtonRight ? kCGEventRightMouseDragged
                                                           : kCGEventLeftMouseDragged;
    CGEventRef e = CGEventCreateMouseEvent(NULL, t, np, g_btn_which);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, (int64_t)lround(dx));
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, (int64_t)lround(dy));
    if (g_btn_down) CGEventSetIntegerValueField(e, kCGMouseEventClickState, g_click_state);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void post_button(CGMouseButton which, int down) {
    CGPoint p = cursor_pos();
    double t = now_s();
    if (down) {
        int same = which == g_btn_which && t - g_last_click_t < 0.5 &&
                   fabs(p.x - g_last_click_p.x) < 5 && fabs(p.y - g_last_click_p.y) < 5;
        g_click_state = same ? g_click_state + 1 : 1;
        g_last_click_t = t;
        g_last_click_p = p;
    }
    CGEventType et;
    if (which == kCGMouseButtonRight) et = down ? kCGEventRightMouseDown : kCGEventRightMouseUp;
    else                              et = down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
    CGEventRef e = CGEventCreateMouseEvent(NULL, et, p, which);
    CGEventSetIntegerValueField(e, kCGMouseEventClickState, g_click_state);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
    g_btn_down = down;
    g_btn_which = which;
}

static void post_click(CGMouseButton which) {
    post_button(which, 1);
    post_button(which, 0);
}

static int    g_scroll_phase = 0;  // 0 none, 1 began, 2 changed
static double g_sacc_x = 0, g_sacc_y = 0;

static void post_scroll(double dx, double dy, int ending) {
    CGEventRef e;
    if (ending) {
        if (!g_scroll_phase) return;
        e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, 0, 0);
        CGEventSetIntegerValueField(e, kCGScrollWheelEventScrollPhase, kCGScrollPhaseEnded);
        g_scroll_phase = 0;
        g_sacc_x = g_sacc_y = 0;
    } else {
        double k = 0.7 * g_scroll * (g_natural ? 1 : -1);
        g_sacc_y += dy * k;
        g_sacc_x += dx * k;
        int32_t sy = (int32_t)g_sacc_y, sx = (int32_t)g_sacc_x;
        if (sy == 0 && sx == 0) return;
        g_sacc_y -= sy;
        g_sacc_x -= sx;
        e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, sy, sx);
        int phase = g_scroll_phase ? kCGScrollPhaseChanged : kCGScrollPhaseBegan;
        CGEventSetIntegerValueField(e, kCGScrollWheelEventScrollPhase, phase);
        g_scroll_phase = 2;
    }
    CGEventSetIntegerValueField(e, kCGScrollWheelEventIsContinuous, 1);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

// ------------------------------------------------------- touch processing
//
// Behaviour follows Linux libinput / Windows precision touchpads:
//  * The bottom strip of the pad is a button area: pressing with a finger in its
//    left half is a left click, in its right half a right click.
//  * A finger that lands in the button area (a thumb resting on the "button")
//    does not move the pointer or count towards scrolling until it leaves it,
//    so thumb-press + index-finger-move drags / selects.
//  * Pressing with two fingers on the main surface is a right click.
//  * One-finger tap = left click, two-finger tap = right click.
//  * Tap-and-drag: tap, then touch again quickly and move = drag until lift.
//    Tap twice quickly = double click.

typedef struct { int id, x, y, active; } Contact;

enum { TAP_IDLE, TAP_PENDING_UP, TAP_DRAGGING };

static Contact g_prev[SLOTS];
static int     g_prev_n = 0, g_prev_act = 0;
static int     g_started_in_area[8];
static double  g_sess_t0 = 0, g_sess_move = 0;
static int     g_sess_max = 0, g_sess_button = 0;
static double  g_macc_x = 0, g_macc_y = 0;
static int     g_phys = 0;              // physical button currently pressed
static int     g_tap_state = TAP_IDLE;
static CFRunLoopTimerRef g_tap_timer = NULL;

#define TAP_MAX_TIME      0.22   // s, one-finger tap
#define TAP2_MAX_TIME     0.30   // s, two-finger tap
#define TAP_MAX_MOVE      60     // pad counts (~4 mm)
#define TAP_DRAG_WINDOW   0.18   // s to touch again after a tap to start a drag

static int in_button_area(const Contact *c) { return c->y >= Y_MAX * (1.0 - g_area_h); }

static void tap_timer_cancel(void) {
    if (g_tap_timer) {
        CFRunLoopTimerInvalidate(g_tap_timer);
        CFRelease(g_tap_timer);
        g_tap_timer = NULL;
    }
}

static void tap_timer_fired(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    tap_timer_cancel();
    if (g_tap_state == TAP_PENDING_UP) {
        if (g_btn_down) post_button(g_btn_which, 0);
        g_tap_state = TAP_IDLE;
    }
}

static void tap_timer_start(double secs) {
    tap_timer_cancel();
    g_tap_timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + secs, 0, 0, 0,
                                       tap_timer_fired, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), g_tap_timer, kCFRunLoopDefaultMode);
}

// End any tap gesture in progress and release the button it holds.
static void tap_reset(void) {
    tap_timer_cancel();
    if (g_tap_state != TAP_IDLE && g_btn_down) post_button(g_btn_which, 0);
    g_tap_state = TAP_IDLE;
}

static void pointer_motion(double dx, double dy) {
    double v = sqrt(dx * dx + dy * dy);
    double gain = 0.45 * g_speed * (1.0 + fmin(v / 12.0, 2.5));  // ~143 counts per cm
    g_macc_x += dx * gain;
    g_macc_y += dy * gain;
    double mx = trunc(g_macc_x), my = trunc(g_macc_y);
    if (mx != 0 || my != 0) {
        g_macc_x -= mx; g_macc_y -= my;
        post_move(mx, my);
    }
}

static void handle_touch(const uint8_t *r) {
    int count = r[23];
    int button = r[24] & 1;

    Contact cur[SLOTS];
    int n = 0, any_tip = 0;
    for (int i = 0; i < SLOTS; i++) {
        const uint8_t *s = r + 1 + 5 * i;
        int tip = s[0] & 1, conf = (s[0] >> 1) & 1;
        if (tip) any_tip = 1;
        if (tip && (conf || !g_need_conf)) {
            cur[n].id = (s[0] >> 2) & 7;
            cur[n].x = le16(s + 1);
            cur[n].y = le16(s + 3);
            n++;
        }
    }
    if (count == 0 && any_tip) return;  // continuation report for >4 fingers: ignore

    // A contact that lands in the button area stays inactive (a resting thumb)
    // until it moves out of the area.
    int n_act = 0;
    for (int i = 0; i < n; i++) {
        int is_new = 1;
        for (int j = 0; j < g_prev_n; j++)
            if (g_prev[j].id == cur[i].id) is_new = 0;
        int id = cur[i].id;
        if (is_new) g_started_in_area[id] = in_button_area(&cur[i]);
        else if (g_started_in_area[id] && !in_button_area(&cur[i])) g_started_in_area[id] = 0;
        cur[i].active = !g_started_in_area[id];
        n_act += cur[i].active;
    }

    double t = now_s();
    if (n > 0 && g_prev_n == 0) {  // first finger down: a new touch sequence
        g_sess_t0 = t; g_sess_max = 0; g_sess_move = 0; g_sess_button = 0;
        g_macc_x = g_macc_y = 0;
        if (g_tap_state == TAP_PENDING_UP) {  // touched again right after a tap: drag
            tap_timer_cancel();
            g_tap_state = TAP_DRAGGING;
        }
    }
    if (n > g_sess_max) g_sess_max = n;

    // Deltas for active contacts present in both frames (matched by contact ID).
    int matched = 0;
    double sum_dx = 0, sum_dy = 0, best = -1, bdx = 0, bdy = 0;
    for (int i = 0; i < n; i++) {
        if (!cur[i].active) continue;
        for (int j = 0; j < g_prev_n; j++)
            if (cur[i].id == g_prev[j].id && g_prev[j].active) {
                double dx = cur[i].x - g_prev[j].x, dy = cur[i].y - g_prev[j].y;
                matched++; sum_dx += dx; sum_dy += dy;
                double m = fabs(dx) + fabs(dy);
                if (m > best) { best = m; bdx = dx; bdy = dy; }
            }
    }
    if (best > 0) g_sess_move += best;

    // Physical click.
    if (button && !g_phys) {
        g_phys = 1;
        g_sess_button = 1;
        tap_reset();
        int left_area = 0, right_area = 0;
        for (int i = 0; i < n; i++)
            if (in_button_area(&cur[i])) {
                if (g_corner && cur[i].x >= X_MAX / 2) right_area = 1;
                else left_area = 1;
            }
        CGMouseButton which;
        if (left_area || right_area) which = right_area && !left_area ? kCGMouseButtonRight
                                                                       : kCGMouseButtonLeft;
        else which = n_act >= 2 ? kCGMouseButtonRight : kCGMouseButtonLeft;
        post_button(which, 1);
    } else if (!button && g_phys) {
        g_phys = 0;
        if (g_btn_down) post_button(g_btn_which, 0);
    }

    // Motion: one active finger (or any finger while a button is held) moves the
    // pointer; two active fingers scroll.
    if (n_act == g_prev_act && matched > 0) {
        if (g_btn_down || n_act == 1) pointer_motion(bdx, bdy);
        else if (n_act == 2 && matched == 2) post_scroll(sum_dx / 2, sum_dy / 2, 0);
    }
    if ((n_act != 2 || g_btn_down) && g_scroll_phase) post_scroll(0, 0, 1);

    // All fingers lifted: finish taps and tap-drags.
    if (n == 0 && g_prev_n > 0) {
        double dur = t - g_sess_t0;
        int quick_still = !g_sess_button && g_sess_move < TAP_MAX_MOVE;
        if (g_tap_state == TAP_DRAGGING) {
            int double_tap = quick_still && g_sess_max == 1 && dur < TAP_MAX_TIME;
            tap_reset();
            if (double_tap) post_click(kCGMouseButtonLeft);  // second click of a double click
        } else if (g_tap && quick_still) {
            if (g_sess_max == 1 && dur < TAP_MAX_TIME) {
                // Press now, release shortly unless the finger comes back (tap-and-drag).
                post_button(kCGMouseButtonLeft, 1);
                g_tap_state = TAP_PENDING_UP;
                tap_timer_start(TAP_DRAG_WINDOW);
            } else if (g_sess_max == 2 && dur < TAP2_MAX_TIME) {
                post_click(kCGMouseButtonRight);
            }
        }
    }

    memcpy(g_prev, cur, sizeof cur);
    g_prev_n = n;
    g_prev_act = n_act;
}

// ------------------------------------------------------------ HID plumbing

static void print_hex(const char *tag, uint32_t rid, const uint8_t *r, CFIndex len) {
    printf("%s id=0x%02x len=%2ld:", tag, rid, (long)len);
    for (CFIndex i = 0; i < len; i++) printf(" %02x", r[i]);
    printf("\n");
}

static void on_report(void *ctx, IOReturn res, void *sender, IOHIDReportType type,
                      uint32_t rid, uint8_t *report, CFIndex len) {
    (void)ctx; (void)res; (void)sender; (void)type;
    uint8_t tmp[TOUCH_LEN];
    const uint8_t *r = report;
    if (rid == RID_TOUCH && len == TOUCH_LEN - 1) {  // report delivered without its ID byte
        tmp[0] = RID_TOUCH;
        memcpy(tmp + 1, report, TOUCH_LEN - 1);
        r = tmp; len = TOUCH_LEN;
    }
    if (g_mode == MODE_PROBE || g_verbose) {
        print_hex("report", rid, r, len);
        if (rid == RID_TOUCH && len >= TOUCH_LEN) {
            printf("        count=%d button=%d", r[23], r[24] & 1);
            for (int i = 0; i < SLOTS; i++) {
                const uint8_t *s = r + 1 + 5 * i;
                if (s[0] & 1)
                    printf("  [id%d conf%d x=%d y=%d]", (s[0] >> 2) & 7, (s[0] >> 1) & 1,
                           le16(s + 1), le16(s + 3));
            }
            printf("\n");
        }
        fflush(stdout);
    }
    if (g_mode == MODE_RUN && rid == RID_TOUCH && len >= TOUCH_LEN && r[0] == RID_TOUCH)
        handle_touch(r);
}

static void on_match(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)ctx; (void)res; (void)sender;
    CFStringRef name = IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDProductKey));
    char nm[128] = "?";
    if (name) CFStringGetCString(name, nm, sizeof nm, kCFStringEncodingUTF8);
    if (!has_touchpad_usage(dev)) {
        if (g_verbose) printf("Skipping \"%s\": no precision touchpad interface\n", nm);
        return;
    }
    printf("Found \"%s\" with a precision touchpad\n", nm);
    if (!has_known_layout(dev)) {
        printf("This touchpad's report layout differs from the one this driver was written for,\n"
               "so its touches would be misread. %s\n",
               g_force ? "Continuing because of --force." :
               "Skipping it (use --force to try anyway, or open an issue with the output of\n"
               "  ioreg -r -c IOHIDDevice -l | grep -E '\"Product\"|ReportDescriptor').");
        fflush(stdout);
        if (!g_force) return;
    }

    IOReturn r = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
    if (r != kIOReturnSuccess) {
        printf("Could not open the device (0x%08x).\n", r);
        if (r == (IOReturn)0xe00002e2) {
            printf("Permission denied: allow this program (or the terminal app running it) in\n"
                   "System Settings > Privacy & Security > Input Monitoring, then run it again.\n");
            fflush(stdout);
            // Exit so a launchd agent restarts us and picks up the permission once granted.
            if (g_mode == MODE_RUN) exit(1);
        }
        fflush(stdout);
        if (g_mode == MODE_CHECK) CFRunLoopStop(CFRunLoopGetMain());
        return;
    }
    g_dev = dev;
    enable_touchpad(dev);
    if (g_swap_cmd_ctrl) {
        if (g_mode == MODE_CHECK) {
            int n = apply_key_mapping();
            printf(n > 0 ? "Control and Command swapped on this keyboard.\n"
                         : "Could not swap Control and Command: keyboard service not found.\n");
        } else {
            schedule_key_mapping();
        }
    }
    if (g_mode == MODE_CHECK) { CFRunLoopStop(CFRunLoopGetMain()); return; }

    IOHIDDeviceRegisterInputReportCallback(dev, g_buf, sizeof g_buf, on_report, NULL);
    printf(g_mode == MODE_PROBE ? "Probing: touch the touchpad, Ctrl+C to stop.\n"
                                : "Touchpad driver running. Ctrl+C to stop.\n");
    fflush(stdout);
}

static void on_remove(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)ctx; (void)res; (void)sender;
    if (dev != g_dev) return;
    printf("Keyboard disconnected; waiting for it to come back.\n");
    fflush(stdout);
    tap_reset();
    if (g_btn_down) post_button(g_btn_which, 0);
    g_phys = 0;
    g_dev = NULL;
    g_prev_n = g_prev_act = 0;
}

static void on_signal(int sig) {
    (void)sig;
    if (g_btn_down) post_button(g_btn_which, 0);
    _exit(0);
}

static void usage(const char *p) {
    printf("Usage: %s [--probe | --check] [options]\n"
           "  --probe            enable touchpad mode and print raw reports (no cursor control)\n"
           "  --check            enable touchpad mode, print the result and exit\n"
           "  --speed X          pointer speed multiplier (default 1.0)\n"
           "  --scroll X         scroll speed multiplier (default 1.0)\n"
           "  --no-tap           disable tap to click\n"
           "  --no-natural       traditional scroll direction (default follows macOS setting)\n"
           "  --ignore-confidence  accept contacts the pad marks as palms\n"
           "  --no-corner-click  pressing the bottom-right of the pad is a normal left click\n"
           "  --button-area F    height of the bottom button strip, 0-1 of the pad (default 0.2)\n"
           "  --swap-cmd-ctrl    swap Control and Command on this keyboard (Ctrl+C / Ctrl+V)\n"
           "  --force            drive a touchpad whose report layout is not the known one\n"
           "  --vendor 0xVID     USB/BT vendor ID to match (default 0x0A5C)\n"
           "  --product 0xPID    product ID to match (default 0x0000)\n"
           "  -v                 verbose: also print raw reports while driving\n", p);
}

int main(int argc, char **argv) {
    CFPropertyListRef nat = CFPreferencesCopyAppValue(CFSTR("com.apple.swipescrolldirection"),
                                                      kCFPreferencesAnyApplication);
    if (nat) { g_natural = CFBooleanGetValue(nat); CFRelease(nat); }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--probe")) g_mode = MODE_PROBE;
        else if (!strcmp(a, "--check")) g_mode = MODE_CHECK;
        else if (!strcmp(a, "--no-tap")) g_tap = 0;
        else if (!strcmp(a, "--no-natural")) g_natural = 0;
        else if (!strcmp(a, "--ignore-confidence")) g_need_conf = 0;
        else if (!strcmp(a, "--no-corner-click")) g_corner = 0;
        else if (!strcmp(a, "--force")) g_force = 1;
        else if (!strcmp(a, "--swap-cmd-ctrl")) g_swap_cmd_ctrl = 1;
        else if ((!strcmp(a, "--button-area") || !strcmp(a, "--corner-height")) && i + 1 < argc)
            g_area_h = atof(argv[++i]);
        else if (!strcmp(a, "-v")) g_verbose = 1;
        else if (!strcmp(a, "--speed") && i + 1 < argc) g_speed = atof(argv[++i]);
        else if (!strcmp(a, "--scroll") && i + 1 < argc) g_scroll = atof(argv[++i]);
        else if (!strcmp(a, "--vendor") && i + 1 < argc) g_vendor = strtol(argv[++i], NULL, 0);
        else if (!strcmp(a, "--product") && i + 1 < argc) g_product = strtol(argv[++i], NULL, 0);
        else { usage(argv[0]); return a[0] == '-' && a[1] == 'h' ? 0 : 2; }
    }

    if (IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted) {
        printf("Input Monitoring permission is needed; requesting it.\n");
        IOHIDRequestAccess(kIOHIDRequestTypeListenEvent);
    }
    if (g_mode == MODE_RUN) {
        const void *k[] = {kAXTrustedCheckOptionPrompt};
        const void *v[] = {kCFBooleanTrue};
        CFDictionaryRef opt = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
        if (!AXIsProcessTrustedWithOptions(opt))
            printf("Accessibility permission is needed to move the cursor: allow this program\n"
                   "(or the terminal app running it) in System Settings > Privacy & Security >\n"
                   "Accessibility, then run it again.\n");
        CFRelease(opt);
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    CFNumberRef vid = CFNumberCreate(NULL, kCFNumberLongType, &g_vendor);
    CFNumberRef pid = CFNumberCreate(NULL, kCFNumberLongType, &g_product);
    const void *mk[] = {CFSTR(kIOHIDVendorIDKey), CFSTR(kIOHIDProductIDKey)};
    const void *mv[] = {vid, pid};
    CFDictionaryRef match = CFDictionaryCreate(NULL, mk, mv, 2, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    IOHIDManagerSetDeviceMatching(mgr, match);
    IOHIDManagerRegisterDeviceMatchingCallback(mgr, on_match, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(mgr, on_remove, NULL);
    IOHIDManagerScheduleWithRunLoop(mgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);

    printf("Waiting for keyboard (vendor 0x%04lx, product 0x%04lx)...\n", g_vendor, g_product);
    fflush(stdout);
    CFRunLoopRun();
    return 0;
}
