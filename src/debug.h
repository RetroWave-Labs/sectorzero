#pragma once
#include "core.h"

#ifdef SECTORZERO_DEBUG
struct device;
void trace_menu_scan(unsigned keyboards);
void trace_hid_poll(const struct device *d, const u8 *report, int size);
#else
#define trace_hid_poll(...) ((void)0)
#endif

#ifdef SECTORZERO_FULL_TRACE
extern bool trace_usb_scan;
void usb_report_read_error(void);
#define debug_puts(s) say(s)
static inline void debug_field(const char *label, u32 value)
{
    say(label);
    hex(value, 8);
}
struct transfer;
void trace_hid_event(char kind, u8 usage);
void trace_typematic(unsigned queued);
void trace_key_queued(void);
void trace_hid_result(bool completed_late, u32 error);
void trace_keyboard_call(u16 key, unsigned queued);
void trace_read(u8 fn, u64 lba, unsigned count, u32 dest);
void trace_result(const char *state, bool failed);
void trace_ehci(const char *state, const struct transfer *t, u32 token, bool failed, u16 first_frame,
                u32 overlay_token);
#else
#define trace_hid_event(...) ((void)0)
#define trace_typematic(...) ((void)0)
#define trace_key_queued() ((void)0)
#define trace_hid_result(...) ((void)0)
#define trace_keyboard_call(...) ((void)0)
#define trace_usb_scan false
#define usb_report_read_error() ((void)0)
#define debug_puts(s) ((void)0)
/* Type-check register samples without reading hardware in a normal build. */
#define debug_field(label, value) ((void)sizeof(value))
#define trace_read(...) ((void)0)
#define trace_result(...) ((void)0)
#define trace_ehci(...) ((void)0)
#endif
