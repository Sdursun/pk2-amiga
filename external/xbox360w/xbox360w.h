/* xbox360w.h - binary ABI for full pad state published by xbox360w
 *
 * Published identically by both the Poseidon (xbox360w.class) and Neptune
 * (xbox360w.usbclass) drivers via a public Exec SignalSemaphore named
 * "xbox360w.state". Applications only need standard exec.library headers
 * and do NOT need Poseidon or Neptune SDK headers.
 *
 * For most programs, include "xbox360w_sdk.h" and link "xbox360w_sdk.c"
 * instead of handling the semaphore protocol manually.
 *
 * Manual read protocol:
 *
 *   struct XB360WState *st;
 *   Forbid();
 *   if ((st = (struct XB360WState *)FindSemaphore((STRPTR)XB360W_SEMNAME)))
 *       ObtainSemaphoreShared(&st->sem);
 *   Permit();
 *   if (st) {
 *       if (st->version >= XB360W_VERSION) {
 *           ... copy st->pad[0..min(st->numpads, XB360W_NUMPADS)-1] ...
 *       }
 *       ReleaseSemaphore(&st->sem);
 *   }
 *
 * IMPORTANT: Never cache the struct XB360WState pointer across calls.
 * The class removes and frees the semaphore when expunged.
 */
#ifndef XBOX360W_H
#define XBOX360W_H

#include <exec/types.h>
#include <exec/semaphores.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XB360W_SEMNAME       "xbox360w.state"
#define XB360W_VERSION       1
#define XB360W_NUMPADS       4
#define XB360W_PORT_UNMAPPED 0xff

/* Stick, trigger and rumble value bounds */
#define XB360W_AXIS_MIN      (-32768)
#define XB360W_AXIS_MAX      32767
#define XB360W_TRIGGER_MAX   255
#define XB360W_RUMBLE_MAX    255

/* Button bitmasks (XB360WPad.buttons), matching the XInput report layout */
#define XB360W_UP            0x0001
#define XB360W_DOWN          0x0002
#define XB360W_LEFT          0x0004
#define XB360W_RIGHT         0x0008
#define XB360W_START         0x0010  /* Xbox One: Menu */
#define XB360W_BACK          0x0020  /* Xbox One: View */
#define XB360W_LS            0x0040  /* left stick click (L3) */
#define XB360W_RS            0x0080  /* right stick click (R3) */
#define XB360W_LB            0x0100  /* left bumper */
#define XB360W_RB            0x0200  /* right bumper */
#define XB360W_GUIDE         0x0400  /* Xbox Guide / Home button */
#define XB360W_A             0x1000
#define XB360W_B             0x2000
#define XB360W_X             0x4000
#define XB360W_Y             0x8000

/* Per-pad state snapshot (20 bytes on m68k, no internal padding) */
struct XB360WPad {
    UBYTE connected;            /* non-zero when a pad occupies this slot */
    UBYTE port;                 /* lowlevel.library port 0..3, or XB360W_PORT_UNMAPPED */
    UWORD buttons;              /* bitmask of XB360W_* */
    UBYTE lt, rt;               /* analog triggers 0..255 */
    UBYTE rumble_l, rumble_r;   /* motor strength 0..255 (written under exclusive lock) */
    WORD  lx, ly;               /* left stick, -32768..32767, up is positive */
    WORD  rx, ry;               /* right stick, -32768..32767, up is positive */
    ULONG packets;              /* input reports received */
};

/* Shared state published as an Exec SignalSemaphore.
 * On m68k AmigaOS: sizeof(struct XB360WPad) == 20,
 * offsetof(struct XB360WState, pad) == 82.
 */
struct XB360WState {
    struct SignalSemaphore sem; /* sem.ss_Link.ln_Name = XB360W_SEMNAME */
    UWORD version;              /* ABI version (>= XB360W_VERSION) */
    UWORD numpads;              /* number of entries in pad[] (currently 4) */
    char  name[32];             /* NUL-terminated name, e.g. "Xbox 360 Controller" */
    struct XB360WPad pad[XB360W_NUMPADS];
};

#ifdef __cplusplus
}
#endif

#endif /* XBOX360W_H */
