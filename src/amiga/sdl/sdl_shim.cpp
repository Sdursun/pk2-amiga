// Minimal SDL2 subset for the AmigaOS 3 port (see SDL.h)
#include "SDL.h"

#include <cstdarg>
#include <png.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <devices/timer.h>

/* ======================================================= errors */

static char sdl_error[256] = "";

int SDL_SetError(const char* fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(sdl_error, sizeof(sdl_error), fmt, ap);
	va_end(ap);
	return -1;
}

const char* SDL_GetError(void) { return sdl_error; }
void SDL_ClearError(void) { sdl_error[0] = '\0'; }

char* SDL_GetBasePath(void) { return strdup("PROGDIR:"); }

/* ======================================================= timer */

struct Device* TimerBase = NULL;
static struct MsgPort*     timer_port = NULL;
static struct timerequest* timer_req  = NULL;
static ULONG               eclock_freq = 0;
static Uint64              eclock_start = 0;

static void timer_close(void) {
	if (timer_req) {
		if (TimerBase) CloseDevice((struct IORequest*)timer_req);
		DeleteIORequest((struct IORequest*)timer_req);
		timer_req = NULL;
	}
	if (timer_port) { DeleteMsgPort(timer_port); timer_port = NULL; }
	TimerBase = NULL;
}

static bool timer_open(void) {
	if (TimerBase) return true;
	timer_port = CreateMsgPort();
	if (!timer_port) return false;
	timer_req = (struct timerequest*)CreateIORequest(timer_port, sizeof(struct timerequest));
	if (!timer_req) { timer_close(); return false; }
	if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest*)timer_req, 0) != 0) {
		DeleteIORequest((struct IORequest*)timer_req);
		timer_req = NULL;
		timer_close();
		return false;
	}
	TimerBase = timer_req->tr_node.io_Device;
	struct EClockVal ev;
	eclock_freq = ReadEClock(&ev);
	eclock_start = ((Uint64)ev.ev_hi << 32) | ev.ev_lo;
	atexit(timer_close);
	return true;
}

Uint64 SDL_GetPerformanceCounter(void) {
	if (!timer_open()) return 0;
	struct EClockVal ev;
	ReadEClock(&ev);
	return (((Uint64)ev.ev_hi << 32) | ev.ev_lo) - eclock_start;
}

Uint64 SDL_GetPerformanceFrequency(void) {
	if (!timer_open()) return 1;
	return eclock_freq;
}

Uint32 SDL_GetTicks(void) {
	if (!timer_open()) return 0;
	return (Uint32)(SDL_GetPerformanceCounter() * 1000 / eclock_freq);
}

void SDL_Delay(Uint32 ms) {
	if (ms == 0) return;
	if (!timer_open()) { Delay((ms + 19) / 20); return; }
	timer_req->tr_node.io_Command = TR_ADDREQUEST;
	timer_req->tr_time.tv_secs  = ms / 1000;
	timer_req->tr_time.tv_micro = (ms % 1000) * 1000;
	DoIO((struct IORequest*)timer_req);
}

/* ======================================================= RWops */

SDL_RWops* SDL_AllocRW(void) {
	SDL_RWops* rw = (SDL_RWops*)calloc(1, sizeof(SDL_RWops));
	if (!rw) SDL_SetError("Out of memory");
	return rw;
}

void SDL_FreeRW(SDL_RWops* area) { free(area); }

static Sint64 stdio_size(SDL_RWops* ctx) {
	FILE* fp = ctx->hidden.stdio.fp;
	long pos = ftell(fp);
	if (fseek(fp, 0, SEEK_END) != 0) return -1;
	long size = ftell(fp);
	fseek(fp, pos, SEEK_SET);
	return size;
}

static Sint64 stdio_seek(SDL_RWops* ctx, Sint64 offset, int whence) {
	static const int w[] = { SEEK_SET, SEEK_CUR, SEEK_END };
	FILE* fp = ctx->hidden.stdio.fp;
	if (whence < 0 || whence > 2) return SDL_SetError("bad whence");
	if (fseek(fp, (long)offset, w[whence]) != 0) return SDL_SetError("seek error");
	return ftell(fp);
}

static size_t stdio_read(SDL_RWops* ctx, void* ptr, size_t size, size_t maxnum) {
	return fread(ptr, size, maxnum, ctx->hidden.stdio.fp);
}

static size_t stdio_write(SDL_RWops* ctx, const void* ptr, size_t size, size_t num) {
	size_t n = fwrite(ptr, size, num, ctx->hidden.stdio.fp);
	fflush(ctx->hidden.stdio.fp);
	return n;
}

static int stdio_close(SDL_RWops* ctx) {
	int ret = 0;
	if (ctx) {
		if (fclose(ctx->hidden.stdio.fp) != 0) ret = -1;
		SDL_FreeRW(ctx);
	}
	return ret;
}

SDL_RWops* SDL_RWFromFile(const char* file, const char* mode) {
	if (!file || !*file) { SDL_SetError("no file name"); return NULL; }
	char m[8];
	// always binary; libnix ignores 'b' anyway
	snprintf(m, sizeof(m), "%s", mode);
	FILE* fp = fopen(file, m);
	if (!fp) { SDL_SetError("Couldn't open %s", file); return NULL; }
	SDL_RWops* rw = SDL_AllocRW();
	if (!rw) { fclose(fp); return NULL; }
	rw->size  = stdio_size;
	rw->seek  = stdio_seek;
	rw->read  = stdio_read;
	rw->write = stdio_write;
	rw->close = stdio_close;
	rw->type  = SDL_RWOPS_STDFILE;
	rw->hidden.stdio.fp = fp;
	return rw;
}

static Sint64 mem_size(SDL_RWops* ctx) {
	return ctx->hidden.mem.stop - ctx->hidden.mem.base;
}

static Sint64 mem_seek(SDL_RWops* ctx, Sint64 offset, int whence) {
	Uint8* p;
	switch (whence) {
		case RW_SEEK_SET: p = ctx->hidden.mem.base + offset; break;
		case RW_SEEK_CUR: p = ctx->hidden.mem.here + offset; break;
		case RW_SEEK_END: p = ctx->hidden.mem.stop + offset; break;
		default: return SDL_SetError("bad whence");
	}
	if (p < ctx->hidden.mem.base) p = ctx->hidden.mem.base;
	if (p > ctx->hidden.mem.stop) p = ctx->hidden.mem.stop;
	ctx->hidden.mem.here = p;
	return p - ctx->hidden.mem.base;
}

static size_t mem_read(SDL_RWops* ctx, void* ptr, size_t size, size_t maxnum) {
	if (size == 0 || maxnum == 0) return 0;
	size_t avail = ctx->hidden.mem.stop - ctx->hidden.mem.here;
	size_t total = size * maxnum;
	if (total > avail) total = avail - (avail % size);
	memcpy(ptr, ctx->hidden.mem.here, total);
	ctx->hidden.mem.here += total;
	return total / size;
}

static size_t mem_write(SDL_RWops* ctx, const void* ptr, size_t size, size_t num) {
	if (ctx->type == SDL_RWOPS_MEMORY_RO) { SDL_SetError("read-only memory"); return 0; }
	size_t avail = ctx->hidden.mem.stop - ctx->hidden.mem.here;
	size_t total = size * num;
	if (total > avail) total = avail - (avail % (size ? size : 1));
	memcpy(ctx->hidden.mem.here, ptr, total);
	ctx->hidden.mem.here += total;
	return size ? total / size : 0;
}

static int mem_close(SDL_RWops* ctx) {
	SDL_FreeRW(ctx);
	return 0;
}

SDL_RWops* SDL_RWFromMem(void* mem, int size) {
	SDL_RWops* rw = SDL_AllocRW();
	if (!rw) return NULL;
	rw->size  = mem_size;
	rw->seek  = mem_seek;
	rw->read  = mem_read;
	rw->write = mem_write;
	rw->close = mem_close;
	rw->type  = SDL_RWOPS_MEMORY;
	rw->hidden.mem.base = (Uint8*)mem;
	rw->hidden.mem.here = (Uint8*)mem;
	rw->hidden.mem.stop = (Uint8*)mem + size;
	return rw;
}

SDL_RWops* SDL_RWFromConstMem(const void* mem, int size) {
	SDL_RWops* rw = SDL_RWFromMem((void*)mem, size);
	if (rw) rw->type = SDL_RWOPS_MEMORY_RO;
	return rw;
}

Uint8 SDL_ReadU8(SDL_RWops* src) {
	Uint8 v = 0;
	SDL_RWread(src, &v, 1, 1);
	return v;
}

Uint16 SDL_ReadLE16(SDL_RWops* src) {
	Uint8 b[2] = {0, 0};
	SDL_RWread(src, b, 1, 2);
	return (Uint16)(b[0] | (b[1] << 8));
}

Uint32 SDL_ReadLE32(SDL_RWops* src) {
	Uint8 b[4] = {0, 0, 0, 0};
	SDL_RWread(src, b, 1, 4);
	return (Uint32)b[0] | ((Uint32)b[1] << 8) | ((Uint32)b[2] << 16) | ((Uint32)b[3] << 24);
}

Uint64 SDL_ReadLE64(SDL_RWops* src) {
	Uint64 lo = SDL_ReadLE32(src);
	Uint64 hi = SDL_ReadLE32(src);
	return lo | (hi << 32);
}

size_t SDL_WriteU8(SDL_RWops* dst, Uint8 value) {
	return SDL_RWwrite(dst, &value, 1, 1);
}

size_t SDL_WriteLE16(SDL_RWops* dst, Uint16 v) {
	Uint8 b[2] = { (Uint8)v, (Uint8)(v >> 8) };
	return SDL_RWwrite(dst, b, 2, 1);
}

size_t SDL_WriteLE32(SDL_RWops* dst, Uint32 v) {
	Uint8 b[4] = { (Uint8)v, (Uint8)(v >> 8), (Uint8)(v >> 16), (Uint8)(v >> 24) };
	return SDL_RWwrite(dst, b, 4, 1);
}

size_t SDL_WriteLE64(SDL_RWops* dst, Uint64 v) {
	return SDL_WriteLE32(dst, (Uint32)v) && SDL_WriteLE32(dst, (Uint32)(v >> 32)) ? 1 : 0;
}

/* ======================================================= palettes */

SDL_Palette* SDL_AllocPalette(int ncolors) {
	SDL_Palette* p = (SDL_Palette*)malloc(sizeof(SDL_Palette));
	if (!p) return NULL;
	p->colors = (SDL_Color*)malloc(sizeof(SDL_Color) * ncolors);
	if (!p->colors) { free(p); return NULL; }
	memset(p->colors, 0xFF, sizeof(SDL_Color) * ncolors);
	p->ncolors  = ncolors;
	p->version  = 1;
	p->refcount = 1;
	return p;
}

void SDL_FreePalette(SDL_Palette* p) {
	if (!p) return;
	if (--p->refcount > 0) return;
	free(p->colors);
	free(p);
}

int SDL_SetPaletteColors(SDL_Palette* p, const SDL_Color* colors, int first, int n) {
	if (!p) return -1;
	if (first + n > p->ncolors) n = p->ncolors - first;
	if (n <= 0) return 0;
	if (colors != p->colors + first)
		memcpy(p->colors + first, colors, sizeof(SDL_Color) * n);
	if (++p->version == 0) p->version = 1;
	return 0;
}

/* ======================================================= surfaces */

SDL_Surface* SDL_CreateRGBSurface(Uint32 flags, int w, int h, int depth,
                                  Uint32, Uint32, Uint32, Uint32) {
	if (depth != 8) { SDL_SetError("only 8-bit surfaces"); return NULL; }
	SDL_Surface* s = (SDL_Surface*)calloc(1, sizeof(SDL_Surface));
	if (!s) return NULL;
	s->format = (SDL_PixelFormat*)calloc(1, sizeof(SDL_PixelFormat));
	s->flags = flags;
	s->w = w;
	s->h = h;
	s->pitch = (w + 3) & ~3;
	s->pixels = calloc(1, (size_t)s->pitch * (h > 0 ? h : 1));
	if (!s->format || !s->pixels) {
		free(s->pixels); free(s->format); free(s);
		SDL_SetError("Out of memory");
		return NULL;
	}
	s->format->BitsPerPixel = 8;
	s->format->BytesPerPixel = 1;
	s->format->palette = SDL_AllocPalette(256);
	s->clip_rect.x = 0; s->clip_rect.y = 0;
	s->clip_rect.w = w; s->clip_rect.h = h;
	s->colorkey = -1;
	s->refcount = 1;
	return s;
}

void SDL_FreeSurface(SDL_Surface* s) {
	if (!s) return;
	if (--s->refcount > 0) return;
	if (s->format) {
		SDL_FreePalette(s->format->palette);
		free(s->format);
	}
	free(s->pixels);
	free(s);
}

int SDL_SetSurfacePalette(SDL_Surface* s, SDL_Palette* p) {
	if (!s || !s->format) return -1;
	if (s->format->palette == p) return 0;
	if (p) p->refcount++;
	SDL_FreePalette(s->format->palette);
	s->format->palette = p;
	return 0;
}

int SDL_SetColorKey(SDL_Surface* s, int flag, Uint32 key) {
	if (!s) return -1;
	s->colorkey = flag ? (int)(key & 0xFF) : -1;
	return 0;
}

static bool intersect(const SDL_Rect* a, const SDL_Rect* b, SDL_Rect* r) {
	int x1 = a->x > b->x ? a->x : b->x;
	int y1 = a->y > b->y ? a->y : b->y;
	int x2 = (a->x + a->w) < (b->x + b->w) ? (a->x + a->w) : (b->x + b->w);
	int y2 = (a->y + a->h) < (b->y + b->h) ? (a->y + a->h) : (b->y + b->h);
	r->x = x1; r->y = y1; r->w = x2 - x1; r->h = y2 - y1;
	return r->w > 0 && r->h > 0;
}

SDL_bool SDL_SetClipRect(SDL_Surface* s, const SDL_Rect* rect) {
	if (!s) return SDL_FALSE;
	SDL_Rect full = { 0, 0, s->w, s->h };
	if (!rect) { s->clip_rect = full; return SDL_TRUE; }
	if (!intersect(rect, &full, &s->clip_rect)) {
		s->clip_rect.w = s->clip_rect.h = 0;
		return SDL_FALSE;
	}
	return SDL_TRUE;
}

int SDL_FillRect(SDL_Surface* dst, const SDL_Rect* rect, Uint32 color) {
	if (!dst) return -1;
	SDL_Rect r;
	if (rect) {
		if (!intersect(rect, &dst->clip_rect, &r)) return 0;
	} else {
		r = dst->clip_rect;
		if (r.w <= 0 || r.h <= 0) return 0;
	}
	Uint8* p = (Uint8*)dst->pixels + r.y * dst->pitch + r.x;
	if (r.x == 0 && r.w == dst->w && dst->pitch == dst->w) {
		memset(p, (int)(color & 0xFF), (size_t)r.w * r.h);
		return 0;
	}
	for (int y = 0; y < r.h; y++, p += dst->pitch)
		memset(p, (int)(color & 0xFF), r.w);
	return 0;
}

int SDL_BlitSurface(SDL_Surface* src, const SDL_Rect* srcrect, SDL_Surface* dst, SDL_Rect* dstrect) {
	if (!src || !dst) return SDL_SetError("null surface");

	SDL_Rect sr;
	if (srcrect) sr = *srcrect;
	else { sr.x = 0; sr.y = 0; sr.w = src->w; sr.h = src->h; }

	int dx = dstrect ? dstrect->x : 0;
	int dy = dstrect ? dstrect->y : 0;

	// clip against the source surface
	if (sr.x < 0) { dx -= sr.x; sr.w += sr.x; sr.x = 0; }
	if (sr.y < 0) { dy -= sr.y; sr.h += sr.y; sr.y = 0; }
	if (sr.x + sr.w > src->w) sr.w = src->w - sr.x;
	if (sr.y + sr.h > src->h) sr.h = src->h - sr.y;

	// clip against the destination clip rectangle
	const SDL_Rect& c = dst->clip_rect;
	if (dx < c.x) { int d = c.x - dx; sr.x += d; sr.w -= d; dx = c.x; }
	if (dy < c.y) { int d = c.y - dy; sr.y += d; sr.h -= d; dy = c.y; }
	if (dx + sr.w > c.x + c.w) sr.w = c.x + c.w - dx;
	if (dy + sr.h > c.y + c.h) sr.h = c.y + c.h - dy;

	if (dstrect) { dstrect->x = dx; dstrect->y = dy; dstrect->w = 0; dstrect->h = 0; }
	if (sr.w <= 0 || sr.h <= 0) return 0;
	if (dstrect) { dstrect->w = sr.w; dstrect->h = sr.h; }

	const Uint8* s = (const Uint8*)src->pixels + sr.y * src->pitch + sr.x;
	Uint8* d = (Uint8*)dst->pixels + dy * dst->pitch + dx;
	const int w = sr.w;

	if (src->colorkey < 0) {
		for (int y = 0; y < sr.h; y++, s += src->pitch, d += dst->pitch)
			memcpy(d, s, w);
	} else {
		const Uint8 key = (Uint8)src->colorkey;
		for (int y = 0; y < sr.h; y++, s += src->pitch, d += dst->pitch) {
			for (int x = 0; x < w; x++) {
				Uint8 c8 = s[x];
				if (c8 != key) d[x] = c8;
			}
		}
	}
	return 0;
}

// Only used 1:1 by the game (image_cut)
int SDL_BlitScaled(SDL_Surface* src, const SDL_Rect* srcrect, SDL_Surface* dst, SDL_Rect* dstrect) {
	return SDL_BlitSurface(src, srcrect, dst, dstrect);
}

/* ======================================================= image loading */

static inline Uint16 le16(const Uint8* p) { return (Uint16)(p[0] | (p[1] << 8)); }
static inline Uint32 le32(const Uint8* p) {
	return (Uint32)p[0] | ((Uint32)p[1] << 8) | ((Uint32)p[2] << 16) | ((Uint32)p[3] << 24);
}

static SDL_Surface* load_bmp_mem(const Uint8* buf, size_t len) {
	if (len < 54 || buf[0] != 'B' || buf[1] != 'M') { SDL_SetError("not a BMP"); return NULL; }

	Uint32 data_off  = le32(buf + 10);
	Uint32 info_size = le32(buf + 14);
	Sint32 w, h;
	Uint16 bpp;
	Uint32 compression = 0, clr_used = 0;

	if (info_size == 12) {
		w = le16(buf + 18); h = (Sint16)le16(buf + 20); bpp = le16(buf + 24);
	} else {
		w = (Sint32)le32(buf + 18); h = (Sint32)le32(buf + 22);
		bpp = le16(buf + 28);
		compression = le32(buf + 30);
		clr_used = le32(buf + 46);
	}

	if (bpp != 8) { SDL_SetError("BMP is %d bpp, only 8 supported", bpp); return NULL; }
	if (compression != 0 && compression != 1) { SDL_SetError("unsupported BMP compression"); return NULL; }

	bool top_down = h < 0;
	if (top_down) h = -h;
	if (w <= 0 || h <= 0 || data_off >= len) { SDL_SetError("bad BMP header"); return NULL; }

	SDL_Surface* s = SDL_CreateRGBSurface(0, w, h, 8, 0, 0, 0, 0);
	if (!s) return NULL;

	// palette
	int ncol = clr_used ? (int)clr_used : 256;
	if (ncol > 256) ncol = 256;
	int entry = (info_size == 12) ? 3 : 4;
	const Uint8* pal = buf + 14 + info_size;
	SDL_Color* colors = s->format->palette->colors;
	for (int i = 0; i < 256; i++) { colors[i].r = colors[i].g = colors[i].b = 0; colors[i].a = 255; }
	for (int i = 0; i < ncol && pal + i * entry + 2 < buf + len; i++) {
		colors[i].b = pal[i * entry + 0];
		colors[i].g = pal[i * entry + 1];
		colors[i].r = pal[i * entry + 2];
	}

	Uint8* pixels = (Uint8*)s->pixels;
	const Uint8* src = buf + data_off;
	const Uint8* end = buf + len;

	if (compression == 0) {
		int stride = (w + 3) & ~3;
		for (int y = 0; y < h; y++) {
			int row = top_down ? y : (h - 1 - y);
			const Uint8* line = src + (size_t)y * stride;
			if (line + w > end) break;
			memcpy(pixels + row * s->pitch, line, w);
		}
	} else {
		// RLE8
		int x = 0, y = 0;
		while (src + 1 < end && y < h) {
			Uint8 a = *src++, b = *src++;
			Uint8* line = pixels + (top_down ? y : (h - 1 - y)) * s->pitch;
			if (a > 0) {
				for (int i = 0; i < a && x < w; i++) line[x++] = b;
			} else if (b == 0) { x = 0; y++; }
			else if (b == 1) break;
			else if (b == 2) {
				if (src + 1 >= end) break;
				x += *src++; y += *src++;
			} else {
				for (int i = 0; i < b && src < end; i++) {
					Uint8 c = *src++;
					if (x < w) line[x++] = c;
				}
				if (b & 1) src++;
			}
		}
	}

	return s;
}

struct png_mem { const Uint8* buf; size_t len, pos; };

static void png_read_mem(png_structp png, png_bytep out, png_size_t count) {
	png_mem* m = (png_mem*)png_get_io_ptr(png);
	if (m->pos + count > m->len) png_error(png, "read past end");
	memcpy(out, m->buf + m->pos, count);
	m->pos += count;
}

static SDL_Surface* load_png_mem(const Uint8* buf, size_t len) {
	png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	if (!png) return NULL;
	png_infop info = png_create_info_struct(png);
	if (!info) { png_destroy_read_struct(&png, NULL, NULL); return NULL; }

	SDL_Surface* volatile s = NULL;
	png_bytep* volatile rows = NULL;

	if (setjmp(png_jmpbuf(png))) {
		SDL_SetError("PNG decode error");
		free(rows);
		if (s) SDL_FreeSurface(s);
		png_destroy_read_struct(&png, &info, NULL);
		return NULL;
	}

	png_mem m = { buf, len, 0 };
	png_set_read_fn(png, &m, png_read_mem);
	png_read_info(png, info);

	png_uint_32 w, h;
	int depth, ctype;
	png_get_IHDR(png, info, &w, &h, &depth, &ctype, NULL, NULL, NULL);

	if (ctype != PNG_COLOR_TYPE_PALETTE && ctype != PNG_COLOR_TYPE_GRAY) {
		png_destroy_read_struct(&png, &info, NULL);
		SDL_SetError("only palette PNGs are supported");
		return NULL;
	}
	if (depth < 8) png_set_packing(png);
	if (depth == 16) png_set_strip_16(png);
	png_read_update_info(png, info);

	s = SDL_CreateRGBSurface(0, w, h, 8, 0, 0, 0, 0);
	if (!s) png_error(png, "no memory");

	SDL_Color* colors = s->format->palette->colors;
	for (int i = 0; i < 256; i++) { colors[i].r = colors[i].g = colors[i].b = 0; colors[i].a = 255; }
	if (ctype == PNG_COLOR_TYPE_PALETTE) {
		png_colorp pal; int n = 0;
		if (png_get_PLTE(png, info, &pal, &n)) {
			for (int i = 0; i < n && i < 256; i++) {
				colors[i].r = pal[i].red; colors[i].g = pal[i].green; colors[i].b = pal[i].blue;
			}
		}
	} else {
		int levels = 1 << (depth < 8 ? depth : 8);
		for (int i = 0; i < levels; i++) {
			Uint8 v = (Uint8)(i * 255 / (levels - 1));
			colors[i].r = colors[i].g = colors[i].b = v;
		}
	}

	rows = (png_bytep*)malloc(sizeof(png_bytep) * h);
	if (!rows) png_error(png, "no memory");
	for (png_uint_32 y = 0; y < h; y++)
		rows[y] = (Uint8*)s->pixels + y * s->pitch;
	png_read_image(png, rows);
	png_read_end(png, NULL);

	free(rows);
	png_destroy_read_struct(&png, &info, NULL);
	return s;
}

SDL_Surface* IMG_Load_RW(SDL_RWops* src, int freesrc) {
	if (!src) { SDL_SetError("null RW"); return NULL; }

	Sint64 size = SDL_RWsize(src);
	SDL_Surface* s = NULL;

	if (size > 8) {
		Uint8* buf = (Uint8*)malloc((size_t)size);
		if (buf) {
			SDL_RWseek(src, 0, RW_SEEK_SET);
			if (SDL_RWread(src, buf, 1, (size_t)size) == (size_t)size) {
				if (buf[0] == 'B' && buf[1] == 'M')
					s = load_bmp_mem(buf, (size_t)size);
				else if (buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G')
					s = load_png_mem(buf, (size_t)size);
				else
					SDL_SetError("unknown image format");
			}
			free(buf);
		}
	}

	if (freesrc) SDL_RWclose(src);
	return s;
}

SDL_Surface* SDL_LoadBMP_RW(SDL_RWops* src, int freesrc) {
	return IMG_Load_RW(src, freesrc);
}

SDL_Surface* SDL_LoadBMP(const char* file) {
	return IMG_Load_RW(SDL_RWFromFile(file, "rb"), 1);
}
