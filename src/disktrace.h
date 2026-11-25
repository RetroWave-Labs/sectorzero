#pragma once
#include "core.h"

#ifdef DISK_TRACE
struct transfer;
void trace_read(u8 fn, u64 lba, unsigned count, u32 dest);
void trace_result(const char *state, bool failed);
void trace_ehci(const char *state, const struct transfer *t, u32 token, bool failed,
                u16 first_frame, u32 overlay_token);
#else
#define trace_read(...) ((void)0)
#define trace_result(...) ((void)0)
#define trace_ehci(...) ((void)0)
#endif
