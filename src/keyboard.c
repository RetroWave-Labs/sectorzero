#include "usb.h"

/* USB HID keyboard usages to PC BIOS scan codes and US-layout characters.
   Syslinux can apply its own KBDMAP to the resulting BIOS key. */
struct key {
    u8 scan, plain, shifted;
};
static const struct key typing[] = {
    [0x04] = {0x1e, 'a', 'A'},
    {0x30, 'b', 'B'},
    {0x2e, 'c', 'C'},
    {0x20, 'd', 'D'},
    {0x12, 'e', 'E'},
    {0x21, 'f', 'F'},
    {0x22, 'g', 'G'},
    {0x23, 'h', 'H'},
    {0x17, 'i', 'I'},
    {0x24, 'j', 'J'},
    {0x25, 'k', 'K'},
    {0x26, 'l', 'L'},
    {0x32, 'm', 'M'},
    {0x31, 'n', 'N'},
    {0x18, 'o', 'O'},
    {0x19, 'p', 'P'},
    {0x10, 'q', 'Q'},
    {0x13, 'r', 'R'},
    {0x1f, 's', 'S'},
    {0x14, 't', 'T'},
    {0x16, 'u', 'U'},
    {0x2f, 'v', 'V'},
    {0x11, 'w', 'W'},
    {0x2d, 'x', 'X'},
    {0x15, 'y', 'Y'},
    {0x2c, 'z', 'Z'},
    [0x1e] = {0x02, '1', '!'},
    {0x03, '2', '@'},
    {0x04, '3', '#'},
    {0x05, '4', '$'},
    {0x06, '5', '%'},
    {0x07, '6', '^'},
    {0x08, '7', '&'},
    {0x09, '8', '*'},
    {0x0a, '9', '('},
    {0x0b, '0', ')'},
    [0x28] = {0x1c, '\r', '\r'},
    {0x01, 27, 27},
    {0x0e, '\b', '\b'},
    {0x0f, '\t', 0},
    {0x39, ' ', ' '},
    {0x0c, '-', '_'},
    {0x0d, '=', '+'},
    {0x1a, '[', '{'},
    {0x1b, ']', '}'},
    {0x2b, '\\', '|'},
    {0x2b, '#', '~'},
    {0x27, ';', ':'},
    {0x28, '\'', '"'},
    {0x29, '`', '~'},
    {0x33, ',', '<'},
    {0x34, '.', '>'},
    {0x35, '/', '?'},
    [0x54] = {0xe0, '/', '/'},
    {0x37, '*', '*'},
    {0x4a, '-', '-'},
    {0x4e, '+', '+'},
    {0xe0, '\r', '\r'},
    [0x64] = {0x56, '\\', '|'},
};
static const u8 navigation[] = {0x52, 0x47, 0x49, 0x53, 0x4f, 0x51, 0x4d, 0x4b, 0x50, 0x48};
static const u8 keypad[] = {0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d, 0x47, 0x48, 0x49, 0x52, 0x53};
/* BIOS F1 through F10 form one range, F11 and F12 another. */
static const u8 function_scans[][2] = {
    {0x3b, 0x85}, /* plain */
    {0x54, 0x87}, /* Shift */
    {0x5e, 0x89}, /* Ctrl */
    {0x68, 0x8b}, /* Alt */
};

u16 hid_bios_key(u8 usage, u8 mods, u8 locks)
{
    bool shift = mods & 0x22, ctrl = mods & 0x11, alt = mods & 0x44;
    if (usage >= 0x3a && usage <= 0x45) {
        unsigned index = usage - 0x3a;
        unsigned mod = alt ? 3 : ctrl ? 2 : shift ? 1 : 0;
        return (function_scans[mod][index >= 10] + index % 10) << 8;
    }
    if (usage >= 0x49 && usage <= 0x52)
        return (navigation[usage - 0x49] << 8) | 0xe0;
    if (usage >= 0x59 && usage <= 0x63) {
        unsigned index = usage - 0x59;
        bool numeric = (bool)(locks & 0x20) != shift;
        return (keypad[index] << 8) | (numeric ? "1234567890."[index] : 0);
    }
    if (usage >= COUNT(typing) || !typing[usage].scan)
        return 0;
    const struct key *k = &typing[usage];
    bool letter = usage >= 0x04 && usage <= 0x1d;
    u8 c = (shift != (letter && (locks & 0x40))) ? k->shifted : k->plain;
    if (alt)
        c = 0;
    else if (ctrl) {
        if (letter || (c >= '@' && c <= '_'))
            c &= 31;
        else if (c == '\b')
            c = 127;
        else if (c == '\r')
            c = '\n';
    }
    return (k->scan << 8) | c;
}
