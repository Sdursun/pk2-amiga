// PInput for AmigaOS 3: keyboard and mouse through IDCMP, joystick /
// CD32 pad through lowlevel.library, Xbox pads with analog stick and rumble
// through the xbox360w USB class (https://github.com/mariuszk911/x360w-class).
#include "engine/PInput.hpp"
#include "engine/PLog.hpp"
#include "engine/PDraw.hpp"
#include "amiga/amiga.hpp"

#include <SDL.h>

#include <cstring>
#include <cstdlib>

#include <exec/types.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <devices/inputevent.h>
#include <libraries/lowlevel.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/keymap.h>
#include <proto/lowlevel.h>

#include "xbox360w.h"

struct Library* LowLevelBase = NULL;
struct Library* KeymapBase = NULL;

namespace Amiga {
unsigned long joy_state = 0;
}

namespace PInput {

std::vector<touch_t> touchlist;

float mouse_x = 0, mouse_y = 0;

static bool raw_down[128];
static bool raw_seen_down[128];     // went down during the current pump
static bool raw_release_late[128];  // released in the same pump: release next frame
static bool mouse_l = false, mouse_r = false;

static struct XB360WPad pad;        // copy of the Xbox pad's state
static bool pad_ok = false;         // an Xbox pad is connected
static int  pad_slot = -1;
static float axis_x = 0, axis_y = 0;    // left stick, dead zone removed, down = +
static u16  vibration = 0;
static bool rumbling = false;
static u32  rumble_end = 0;

static int  mouse_px = 0, mouse_py = 0;   // pointer position on the screen

// Amiga raw key codes for PInput::KEY (0xFF = none)
static const u8 keylist[END_KEYBOARD] = {

	0xFF,                                   // UNKNOWN

	0x50, 0x51, 0x52,                       // F1  F2  F3
	0x53, 0x54, 0x55,                       // F4  F5  F6
	0x56, 0x57, 0x58,                       // F7  F8  F9
	0x59, 0x5F, 0xFF,                       // F10 F11(=Help) F12

	0x45, 0x44,                             // ESCAPE RETURN
	0x41, 0x40,                             // BACK SPACE
	0x46, 0xFF,                             // DEL END
	0x42,                                   // TAB

	0x64, 0x65,                             // LALT RALT
	0x63, 0x67,                             // LCONTROL RCONTROL(=Right Amiga)
	0x60, 0x61,                             // LSHIFT RSHIFT

	0x4F, 0x4E,                             // LEFT RIGHT
	0x4C, 0x4D,                             // UP DOWN

	0x20, 0x35, 0x33, 0x22,                 // A B C D
	0x12, 0x23, 0x24, 0x25,                 // E F G H
	0x17, 0x26, 0x27, 0x28,                 // I J K L
	0x37, 0x36, 0x18, 0x19,                 // M N O P
	0x10, 0x13, 0x21, 0x14,                 // Q R S T
	0x16, 0x34, 0x11, 0x32,                 // U V W X
	0x15, 0x31,                             // Y Z

	0x01, 0x02, 0x03, 0x04,                 // 1 2 3 4
	0x05, 0x06, 0x07, 0x08,                 // 5 6 7 8
	0x09, 0x0A,                             // 9 0
};

const char keynames[][20] = {

	"unknown key",

	"f1","f2","f3",
	"f4","f5","f6",
	"f7","f8","f9",
	"f10","help","f12",

	"escape","return",
	"backspace","space",
	"delete","end",
	"tab",

	"left alt","right alt",
	"ctrl","right amiga",
	"left shift","right shift",

	"arrow left","arrow right",
	"arrow up","arrow down",

	"a","b","c","d",
	"e","f","g","h",
	"i","j","k","l",
	"m","n","o","p",
	"q","r","s","t",
	"u","v","w","x",
	"y","z",

	"1","2","3","4",
	"5","6","7","8",
	"9","0",

	"unknown joy key",

	"fire", "fire 2", "green", "yellow",
	"joy back", "joy guide", "play",
	"joy left stick", "joy right stick",
	"reverse", "forward",
	"joy up", "joy down", "joy left", "joy right",

	"joy max"

};

const char* KeyName(u8 key) {

	if (key >= sizeof(keynames) / sizeof(keynames[0]))
		return keynames[UNKNOWN];

	return keynames[key];

}

static const float STICK_DIGITAL = 0.95f;  // full tilt also counts as left/right
static const float STICK_UP_DOWN = 0.6f;

static bool pad_down(u32 key) {

	UWORD b = pad.buttons;

	switch (key) {
		case JOY_UP:    return (b & XB360W_UP)    || axis_y < -STICK_UP_DOWN;
		case JOY_DOWN:  return (b & XB360W_DOWN)  || axis_y >  STICK_UP_DOWN;
		case JOY_LEFT:  return (b & XB360W_LEFT)  || axis_x < -STICK_DIGITAL;
		case JOY_RIGHT: return (b & XB360W_RIGHT) || axis_x >  STICK_DIGITAL;
		case JOY_A:     return b & XB360W_A;
		case JOY_B:     return b & XB360W_B;
		case JOY_X:     return b & XB360W_X;
		case JOY_Y:     return b & XB360W_Y;
		case JOY_START: return b & XB360W_START;
		case JOY_BACK:  return b & XB360W_BACK;
		case JOY_LEFTSTICK:     return b & XB360W_LS;
		case JOY_RIGHTSTICK:    return b & XB360W_RS;
		case JOY_LEFTSHOULDER:  return (b & XB360W_LB) || pad.lt > 100;
		case JOY_RIGHTSHOULDER: return (b & XB360W_RB) || pad.rt > 100;
		default: return false;
	}

}

static bool joy_down(u32 key) {

	if (pad_ok) return pad_down(key);

	ULONG s = Amiga::joy_state;
	ULONG type = s & JP_TYPE_MASK;
	if (type != JP_TYPE_GAMECTLR && type != JP_TYPE_JOYSTK)
		return false;

	switch (key) {
		case JOY_UP:    return s & JPF_JOY_UP;
		case JOY_DOWN:  return s & JPF_JOY_DOWN;
		case JOY_LEFT:  return s & JPF_JOY_LEFT;
		case JOY_RIGHT: return s & JPF_JOY_RIGHT;
		case JOY_A:     return s & JPF_BUTTON_RED;
		case JOY_B:     return s & JPF_BUTTON_BLUE;
		case JOY_X:     return s & JPF_BUTTON_GREEN;
		case JOY_Y:     return s & JPF_BUTTON_YELLOW;
		case JOY_START: return s & JPF_BUTTON_PLAY;
		case JOY_LEFTSHOULDER:  return s & JPF_BUTTON_REVERSE;
		case JOY_RIGHTSHOULDER: return s & JPF_BUTTON_FORWARD;
		default: return false;
	}

}

u8 GetKeyKeyboard() {

	for (int key = 0; key < END_KEYBOARD; key++)
		if (Keydown(key))
			return key;

	return UNKNOWN;

}

u8 GetKeyController() {

	for (int key = END_KEYBOARD; key < JOY_MAX; key++)
		if (Keydown(key))
			return key;

	return UNKNOWN;

}

bool Keydown(u32 key) {

	if (key < END_KEYBOARD) {
		u8 raw = keylist[key];
		if (raw == 0xFF) return false;
		if (raw == 0x44 && raw_down[0x43]) return true;  // numpad Enter = Return
		return raw_down[raw];
	}

	if (key >= JOY_MAX) {
		PLog::Write(PLog::ERR, "PInput", "Unknown key %u", key);
		return false;
	}

	return joy_down(key);

}

/* ---------------- text input ---------------- */

static bool text_editing = false;
static char keyboard_text[32];
static int  keyboard_key = 0;

void StartKeyboard() {
	text_editing = true;
	keyboard_text[0] = '\0';
}

void EndKeyboard() {
	text_editing = false;
	keyboard_text[0] = '\0';
}

bool Is_Editing() { return text_editing; }

void InjectText(const char* text) {
	strncpy(keyboard_text, text, sizeof(keyboard_text) - 1);
	keyboard_text[sizeof(keyboard_text) - 1] = '\0';
}

void InjectKey(int key) { keyboard_key = key; }

static bool accept_char(char c) {
	const char* chars = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.!? ";
	return c != '\0' && strchr(chars, c);
}

int ReadKeyboard(char* c) {

	*c = accept_char(keyboard_text[0]) ? keyboard_text[0] : '\0';
	keyboard_text[0] = '\0';

	int key = keyboard_key;
	keyboard_key = 0;
	return key;

}

/* ---------------- misc ---------------- */

// The semaphore must be looked up every time: the class may be unloaded
static struct XB360WState* lock_pads(bool exclusive) {

	Forbid();
	struct XB360WState* st = (struct XB360WState*)FindSemaphore((STRPTR)XB360W_SEMNAME);
	if (st) {
		if (exclusive) ObtainSemaphore(&st->sem);
		else ObtainSemaphoreShared(&st->sem);
	}
	Permit();

	if (st && st->version < XB360W_VERSION) {
		ReleaseSemaphore(&st->sem);
		st = NULL;
	}
	return st;

}

static float stick_value(WORD v) {

	const float DEAD = 0.2f;

	float f = v / 32767.f;
	if (f > -DEAD && f < DEAD) return 0.f;
	f = f > 0 ? (f - DEAD) / (1 - DEAD) : (f + DEAD) / (1 - DEAD);
	if (f > 1.f) f = 1.f;
	if (f < -1.f) f = -1.f;
	return f;

}

static bool set_rumble(UBYTE strength) {

	if (pad_slot < 0) return false;

	struct XB360WState* st = lock_pads(true);
	if (!st) return false;

	bool ok = pad_slot < st->numpads && (strength == 0 || st->pad[pad_slot].connected);
	if (ok) {
		st->pad[pad_slot].rumble_l = strength;
		st->pad[pad_slot].rumble_r = strength;
	}
	ReleaseSemaphore(&st->sem);
	return ok;

}

static void stop_rumble() {

	if (rumbling) set_rumble(0);
	rumbling = false;

}

// Uses the pad on lowlevel.library's port 1, otherwise the first one
static void read_pad() {

	int slot = -1;

	struct XB360WState* st = lock_pads(false);
	if (st) {
		int n = st->numpads < XB360W_NUMPADS ? st->numpads : XB360W_NUMPADS;
		for (int i = 0; i < n; i++) {
			if (!st->pad[i].connected) continue;
			if (slot == -1) slot = i;
			if (st->pad[i].port == 1) { slot = i; break; }
		}
		if (slot != -1) pad = st->pad[slot];
		ReleaseSemaphore(&st->sem);
	}

	if (rumbling && (slot != pad_slot || (s32)(SDL_GetTicks() - rumble_end) >= 0))
		stop_rumble();

	pad_slot = slot;
	pad_ok = slot != -1;
	axis_x = pad_ok ?  stick_value(pad.lx) : 0.f;
	axis_y = pad_ok ? -stick_value(pad.ly) : 0.f;

}

void SetVibration(u16 vib) {
	vibration = vib;
	if (!vib) stop_rumble();
}

bool ControllerFound() {
	return pad_ok ||
	       (Amiga::joy_state & JP_TYPE_MASK) == JP_TYPE_GAMECTLR ||
	       (Amiga::joy_state & JP_TYPE_MASK) == JP_TYPE_JOYSTK;
}

int Vibrate(int length) {

	if (!pad_ok || !vibration) return -1;
	if (!set_rumble(vibration >> 8)) return -1;

	rumbling = true;
	rumble_end = SDL_GetTicks() + length;
	return 0;

}

void SetMousePosition(int, int) {}

std::vector<touch_t> GetTouch() { return touchlist; }
int GetTouchPos(float&, float&) { return -1; }

float GetAxis(int axis) {

	if (axis == 0) return axis_x;
	if (axis == 1) return axis_y;
	return 0.f;

}

void UpdateMouse(bool keyMove, bool relative) {

	static int last_x = -1, last_y = -1;
	static bool ignore_mouse = false;

	int bw, bh;
	PDraw::get_buffer_size(&bw, &bh);

	int off_x, off_y;
	PDraw::get_offset(&off_x, &off_y);

	(void)relative;

	int tmpx = mouse_px - off_x;
	int tmpy = mouse_py - off_y;

	if (tmpx != last_x || tmpy != last_y)
		ignore_mouse = false;

	last_x = tmpx;
	last_y = tmpy;

	if (!ignore_mouse) {
		mouse_x = float(tmpx);
		mouse_y = float(tmpy);
	}

	if (keyMove) {

		float delta_x = 0, delta_y = 0;

		if (axis_x != 0 || axis_y != 0) {
			delta_x += axis_x * 3;
			delta_y += axis_y * 3;
		} else {
			if (Keydown(JOY_LEFT))  delta_x += -3;
			if (Keydown(JOY_RIGHT)) delta_x += 3;
			if (Keydown(JOY_UP))    delta_y += -3;
			if (Keydown(JOY_DOWN))  delta_y += 3;
		}

		if (Keydown(LEFT))  delta_x += -3;
		if (Keydown(RIGHT)) delta_x += 3;
		if (Keydown(UP))    delta_y += -3;
		if (Keydown(DOWN))  delta_y += 3;

		if (delta_x != 0 || delta_y != 0)
			ignore_mouse = true;

		mouse_x += delta_x;
		mouse_y += delta_y;

	}

	if (mouse_x < -off_x) mouse_x = -off_x;
	if (mouse_x > bw - off_x - 19) mouse_x = bw - off_x - 19;
	if (mouse_y < -off_y) mouse_y = -off_y;
	if (mouse_y > bh - off_y - 19) mouse_y = bh - off_y - 19;

}

bool MouseLeft()  { return mouse_l; }
bool MouseRight() { return mouse_r; }

int init() {

	memset(raw_down, 0, sizeof(raw_down));

	KeymapBase = OpenLibrary((CONST_STRPTR)"keymap.library", 37);

	LowLevelBase = OpenLibrary((CONST_STRPTR)"lowlevel.library", 40);
	if (LowLevelBase) {
		Amiga::joy_state = ReadJoyPort(1);
		PLog::Write(PLog::DEBUG, "PInput", "lowlevel.library ok, port 2 type 0x%08lx",
		            (unsigned long)(Amiga::joy_state & JP_TYPE_MASK));
	} else {
		PLog::Write(PLog::INFO, "PInput", "No lowlevel.library, joystick disabled");
	}

	read_pad();
	if (pad_ok)
		PLog::Write(PLog::DEBUG, "PInput", "Xbox pad %i found (analog stick, rumble)", pad_slot + 1);

	return 0;
}

int update() {

	touchlist.clear();
	if (mouse_l) {
		int w, h;
		PDraw::get_buffer_size(&w, &h);
		touch_t t;
		t.id = -1;
		t.pos_x = mouse_x / w;
		t.pos_y = mouse_y / h;
		touchlist.push_back(t);
	}

	return 0;
}

int terminate() {

	stop_rumble();

	if (LowLevelBase) { CloseLibrary(LowLevelBase); LowLevelBase = NULL; }
	if (KeymapBase)   { CloseLibrary(KeymapBase);   KeymapBase = NULL; }
	return 0;

}

/* ---------------- IDCMP ---------------- */

static void handle_rawkey(UWORD code, UWORD qual, APTR iaddress) {

	bool up = code & IECODE_UP_PREFIX;
	UWORD raw = code & 0x7F;

	if (raw >= 0x68) return;   // not a key (mouse button codes etc.)

	if (up) {
		// A tap shorter than a frame must still be seen once by the game
		if (raw_seen_down[raw]) raw_release_late[raw] = true;
		else raw_down[raw] = false;
	} else {
		raw_down[raw] = true;
		raw_seen_down[raw] = true;
		raw_release_late[raw] = false;
	}

	if (up || !text_editing) return;

	switch (raw) {
		case 0x46: keyboard_key = DEL;    return;
		case 0x41: keyboard_key = BACK;   return;
		case 0x44:
		case 0x43: keyboard_key = RETURN; return;
		case 0x4F: keyboard_key = LEFT;   return;
		case 0x4E: keyboard_key = RIGHT;  return;
	}

	if (KeymapBase) {
		struct InputEvent ie;
		memset(&ie, 0, sizeof(ie));
		ie.ie_Class = IECLASS_RAWKEY;
		ie.ie_Code = raw;
		ie.ie_Qualifier = qual;
		ie.ie_EventAddress = iaddress ? *(APTR*)iaddress : NULL;
		char buf[8];
		LONG n = MapRawKey(&ie, (STRPTR)buf, sizeof(buf) - 1, NULL);
		if (n > 0) {
			buf[n] = '\0';
			InjectText(buf);
		}
	}

}

}

namespace Amiga {

bool pump_events() {

	bool running = true;

	if (!window) return true;

	for (int i = 0; i < 128; i++) {
		if (PInput::raw_release_late[i]) {
			PInput::raw_down[i] = false;
			PInput::raw_release_late[i] = false;
		}
		PInput::raw_seen_down[i] = false;
	}

	static bool l_seen = false, l_late = false, r_seen = false, r_late = false;
	if (l_late) { PInput::mouse_l = false; l_late = false; }
	if (r_late) { PInput::mouse_r = false; r_late = false; }
	l_seen = r_seen = false;

	struct IntuiMessage* msg;
	while ((msg = (struct IntuiMessage*)GetMsg(window->UserPort)) != NULL) {

		ULONG cls = msg->Class;
		UWORD code = msg->Code;
		UWORD qual = msg->Qualifier;
		APTR  iaddr = msg->IAddress;
		WORD  mx = msg->MouseX, my = msg->MouseY;

		switch (cls) {

			case IDCMP_RAWKEY:
				PInput::handle_rawkey(code, qual, iaddr);
				break;

			case IDCMP_MOUSEMOVE:
				PInput::mouse_px = mx;
				PInput::mouse_py = my;
				break;

			case IDCMP_MOUSEBUTTONS:
				PInput::mouse_px = mx;
				PInput::mouse_py = my;
				// like the keys: a click shorter than a frame is seen once
				if (code == SELECTDOWN) { PInput::mouse_l = true; l_seen = true; l_late = false; }
				else if (code == SELECTUP) { if (l_seen) l_late = true; else PInput::mouse_l = false; }
				else if (code == MENUDOWN) { PInput::mouse_r = true; r_seen = true; r_late = false; }
				else if (code == MENUUP) { if (r_seen) r_late = true; else PInput::mouse_r = false; }
				break;

			case IDCMP_INACTIVEWINDOW:
				// keys released while another window had the focus
				memset(PInput::raw_down, 0, sizeof(PInput::raw_down));
				memset(PInput::raw_release_late, 0, sizeof(PInput::raw_release_late));
				PInput::mouse_l = PInput::mouse_r = false;
				l_late = r_late = false;
				PInput::stop_rumble();
				break;

		}

		ReplyMsg((struct Message*)msg);

	}

	// Ctrl-C from the shell quits
	if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
		running = false;

	if (LowLevelBase)
		joy_state = ReadJoyPort(1);
	PInput::read_pad();

	return running;

}

}
