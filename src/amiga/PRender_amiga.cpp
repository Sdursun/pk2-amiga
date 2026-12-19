// PRender for AmigaOS 3: an 8-bit custom screen (RTG through
// cybergraphics/Picasso96, or AGA through graphics.library V40).
#include "engine/PRender.hpp"
#include "engine/PDraw.hpp"
#include "engine/PLog.hpp"
#include "amiga/amiga.hpp"

#include <SDL.h>

#include <cstdlib>

#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/modeid.h>
#include <graphics/displayinfo.h>
#include <cybergraphx/cybergraphics.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>

struct Library* CyberGfxBase = NULL;

namespace Amiga {
struct Screen* screen = NULL;
struct Window* window = NULL;
bool display_sync = false;
}

namespace PRender {

static int scr_w = 640, scr_h = 480;
static bool use_cgx = false;
static bool vsync_set = false;
static Uint32 palette_version = 0;
static UWORD* blank_pointer = NULL;
static ULONG* rgb_table = NULL;   // LoadRGB32 table

// Fast scrolling tears when the display is updated while it is drawn. RTG
// cards copy the picture within the vertical blank, so wait for that. (Real
// double buffering with ChangeScreenBuffer() is no option: it takes 50 ms with
// the PiStorm's driver.)
static u64 vbl_period = 0;       // EClock ticks
static u64 last_vbl = 0;

static void init_sync() {

	Amiga::display_sync = false;
	if (!use_cgx || getenv("PK2_NOVSYNC")) return;

	// Measure the display: the delay gets us out of the blank just waited for
	const int N = 30;
	WaitBOVP(&Amiga::screen->ViewPort);
	u64 t0 = SDL_GetPerformanceCounter();
	for (int i = 0; i < N; i++) {
		SDL_Delay(4);
		WaitBOVP(&Amiga::screen->ViewPort);
	}
	last_vbl = SDL_GetPerformanceCounter();
	vbl_period = (last_vbl - t0) / N;
	if (!vbl_period) vbl_period = 1;

	unsigned long hz10 = (unsigned long)(SDL_GetPerformanceFrequency() * 10 / vbl_period);
	Amiga::display_sync = hz10 >= 570 && hz10 <= 630;
	PLog::Write(PLog::DEBUG, "PRender", "Display %lu.%lu Hz%s", hz10 / 10, hz10 % 10,
	            Amiga::display_sync ? ", synchronized" : "");

}

static void wait_blank() {

	u64 gone = SDL_GetPerformanceCounter() - last_vbl;

	// When running late don't wait, that would halve the frame rate
	if (gone < vbl_period * 5 / 4) {
		// Not twice in the same vertical blank
		if (gone < vbl_period / 2)
			SDL_Delay((u32)((vbl_period / 2 - gone) * 1000 / SDL_GetPerformanceFrequency()) + 1);
		WaitBOVP(&Amiga::screen->ViewPort);
	}
	last_vbl = SDL_GetPerformanceCounter();

}

static void load_palette(SDL_Palette* pal) {
	if (!rgb_table || !Amiga::screen) return;
	ULONG* t = rgb_table;
	*t++ = (256UL << 16) | 0;
	for (int i = 0; i < 256; i++) {
		*t++ = (ULONG)pal->colors[i].r * 0x01010101UL;
		*t++ = (ULONG)pal->colors[i].g * 0x01010101UL;
		*t++ = (ULONG)pal->colors[i].b * 0x01010101UL;
	}
	*t = 0;
	LoadRGB32(&Amiga::screen->ViewPort, rgb_table);
}

void load_ui_texture(PFile::Path) {}
void render_ui(FRECT, FRECT, float) {}

int set_shader(int) { return 0; }
void set_screen_fill(bool) {}
void adjust_screen() {}
void set_fullscreen(bool) {}

void set_window_size(int w, int h) {
	if (w != scr_w || h != scr_h)
		PLog::Write(PLog::WARN, "PRender", "Screen size change to %ix%i not supported", w, h);
}

void get_window_size(int* w, int* h) { *w = scr_w; *h = scr_h; }
void get_cover_size(int* w, int* h)  { *w = scr_w; *h = scr_h; }
void get_window_position(int* x, int* y) { *x = 0; *y = 0; }

int set_vsync(bool set) {
	// Native vblank (WaitTOF) is 50 Hz on PAL and not synced with the RTG
	// display, so frame pacing is done with timer.device instead.
	if (set) return -1;
	vsync_set = false;
	return 0;
}

bool is_vsync() { return vsync_set; }

static ULONG find_mode(int w, int h) {
	ULONG id = INVALID_ID;
	if (use_cgx) {
		id = BestCModeIDTags(CYBRBIDTG_NominalWidth, w,
		                     CYBRBIDTG_NominalHeight, h,
		                     CYBRBIDTG_Depth, 8,
		                     TAG_DONE);
		if (id != INVALID_ID && !IsCyberModeID(id))
			id = INVALID_ID;
	}
	if (id == INVALID_ID) {
		id = BestModeID(BIDTAG_NominalWidth, w,
		                BIDTAG_NominalHeight, h,
		                BIDTAG_Depth, 8,
		                TAG_DONE);
	}
	return id;
}

int init(int width, int height, const char* name, const char*, int) {

	scr_w = width;
	scr_h = height;

	CyberGfxBase = OpenLibrary((CONST_STRPTR)"cybergraphics.library", 41);
	use_cgx = CyberGfxBase != NULL;

	ULONG mode = find_mode(width, height);
	if (mode == INVALID_ID) {
		PLog::Write(PLog::FATAL, "PRender", "No %ix%i 8-bit screen mode", width, height);
		return -1;
	}

	if (use_cgx && !IsCyberModeID(mode))
		use_cgx = false;   // AGA mode: use WriteChunkyPixels

	PLog::Write(PLog::DEBUG, "PRender", "Screen mode 0x%08lx (%s)", mode, use_cgx ? "RTG" : "native");

	Amiga::screen = OpenScreenTags(NULL,
		SA_DisplayID, mode,
		SA_Width, width,
		SA_Height, height,
		SA_Depth, 8,
		SA_Quiet, TRUE,
		SA_ShowTitle, FALSE,
		SA_Type, CUSTOMSCREEN,
		SA_Title, (ULONG)name,
		SA_Draggable, FALSE,
		SA_Exclusive, TRUE,
		SA_Interleaved, TRUE,
		TAG_DONE);

	if (!Amiga::screen) {
		PLog::Write(PLog::FATAL, "PRender", "Couldn't open screen");
		return -2;
	}

	Amiga::window = OpenWindowTags(NULL,
		WA_CustomScreen, (ULONG)Amiga::screen,
		WA_Left, 0, WA_Top, 0,
		WA_Width, width, WA_Height, height,
		WA_Backdrop, TRUE,
		WA_Borderless, TRUE,
		WA_Activate, TRUE,
		WA_RMBTrap, TRUE,
		WA_ReportMouse, TRUE,
		WA_SimpleRefresh, TRUE,
		WA_NoCareRefresh, TRUE,
		WA_IDCMP, IDCMP_RAWKEY | IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE |
		          IDCMP_ACTIVEWINDOW | IDCMP_INACTIVEWINDOW,
		TAG_DONE);

	if (!Amiga::window) {
		PLog::Write(PLog::FATAL, "PRender", "Couldn't open window");
		CloseScreen(Amiga::screen);
		Amiga::screen = NULL;
		return -3;
	}

	// The game draws its own mouse pointer
	blank_pointer = (UWORD*)AllocMem(6 * sizeof(UWORD), MEMF_CHIP | MEMF_CLEAR);
	if (blank_pointer)
		SetPointer(Amiga::window, blank_pointer, 1, 16, 0, 0);

	rgb_table = (ULONG*)AllocMem((1 + 256 * 3 + 1) * sizeof(ULONG), MEMF_ANY | MEMF_CLEAR);

	SetRast(Amiga::window->RPort, 0);
	palette_version = 0;

	init_sync();

	return 0;
}

void terminate() {

	if (Amiga::window) {
		ClearPointer(Amiga::window);
		CloseWindow(Amiga::window);
		Amiga::window = NULL;
	}
	if (Amiga::screen) {
		CloseScreen(Amiga::screen);
		Amiga::screen = NULL;
	}
	if (blank_pointer) {
		FreeMem(blank_pointer, 6 * sizeof(UWORD));
		blank_pointer = NULL;
	}
	if (rgb_table) {
		FreeMem(rgb_table, (1 + 256 * 3 + 1) * sizeof(ULONG));
		rgb_table = NULL;
	}
	if (CyberGfxBase) {
		CloseLibrary(CyberGfxBase);
		CyberGfxBase = NULL;
	}
}

void update(void* _buffer8) {

	SDL_Surface* fb = (SDL_Surface*)_buffer8;
	if (!fb || !Amiga::window) return;

	SDL_Palette* pal = fb->format->palette;
	if (pal && pal->version != palette_version) {
		load_palette(pal);
		palette_version = pal->version;
	}

	int w = fb->w < scr_w ? fb->w : scr_w;
	int h = fb->h < scr_h ? fb->h : scr_h;

	if (Amiga::display_sync)
		wait_blank();

	if (use_cgx) {
		WritePixelArray(fb->pixels, 0, 0, fb->pitch, Amiga::window->RPort,
		                0, 0, w, h, RECTFMT_LUT8);
	} else {
		WriteChunkyPixels(Amiga::window->RPort, 0, 0, w - 1, h - 1,
		                  (UBYTE*)fb->pixels, fb->pitch);
	}
}

}
