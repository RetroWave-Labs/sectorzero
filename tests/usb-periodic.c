/* Complete a real EHCI periodic qTD on either side of the poll deadline. */
#include "../src/ehci.c"

static struct host controller;
static bool late;
static u32 completion;

bool __real_reg_wait(struct host *, unsigned, u32, u32, unsigned);
bool __wrap_reg_wait(struct host *h, unsigned off, u32 mask, u32 value, unsigned ms)
{
    if (h != &controller)
        return __real_reg_wait(h, off, mask, value, ms);
    if (off == STATUS && mask == (ASYNC_ENABLE << 10)) {
        wr(h, off, value);
        return true;
    }
    if (off != STATUS || mask != (PERIODIC_ENABLE << 10))
        return false;
    if ((value == 0) == late) {
        u8 *report = (void *)periodic_td.page[0];
        report[2] = 4;
        periodic_td.token = completion;
    }
    wr(h, off, value);
    return true;
}

bool check_periodic(void)
{
    static u32 registers[32] = {RUN};
    controller = (struct host){.type = EHCI, .base = phys(registers), .root = phys(schedules), .ready = true};
    struct device d = {.h = &controller, .speed = HIGH, .addr = 1, .key = {.ep = 1, .packet = 8}};
    u8 report[8] = {0};
    struct transfer t = {.d = &d, .p = &d.key, .buf = report, .len = sizeof report, .token = IN, .periodic = true};
    if (ehci_transfer(&t) != 8 || report[2] != 4)
        return false;
    late = true;
    report[2] = 0;
    if (ehci_transfer(&t) != 8 || report[2] != 4)
        return false;
    completion = TD_ACTIVE;
    if (ehci_transfer(&t) != -1)
        return false;
    completion = TD_HALTED | (3 << 10) | (3 << 16);
    if (ehci_transfer(&t) != USB_STALL || t.actual != 5)
        return false;
    completion = TD_HALTED | (1 << 3); /* Transaction retries exhausted. */
    return ehci_transfer(&t) == -1;
}

bool check_split_recovery(void)
{
    struct device hub = {.h = &controller, .speed = HIGH, .addr = 5, .ctrl = {.packet = 64}};
    struct device branch = {.h = &controller, .speed = FULL, .addr = 6, .parent = &hub, .hub_port = 3};
    struct device d = {.h = &controller,
                       .speed = FULL,
                       .addr = 7,
                       .parent = &branch,
                       .hub_port = 2,
                       .in = {.ep = 1, .packet = 64},
                       .ctrl = {.packet = 8}};
    u8 buf[8];
    /* No async qTD completes. When the TD is safely unlinked, the controller
       driver asks the high-speed hub to discard the interrupted transaction. */
    struct transfer t = {.d = &d, .p = &d.in, .buf = buf, .len = sizeof buf, .token = IN};
    if (ehci_transfer(&t) != -1)
        return false;
    t.p = &d.ctrl;
    t.token = SETUP;
    return ehci_transfer(&t) == -1;
}
