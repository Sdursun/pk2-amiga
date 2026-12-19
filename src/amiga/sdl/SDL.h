// Minimal SDL2 subset for the AmigaOS 3 port of Pekka Kana 2.
// Only what the game and engine use: RWops, 8-bit surfaces, palettes,
// timing and a few helpers. Video, input and audio are done natively
// (see src/amiga/*.cpp).
#pragma once

#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cstdio>

typedef uint8_t  Uint8;
typedef int8_t   Sint8;
typedef uint16_t Uint16;
typedef int16_t  Sint16;
typedef uint32_t Uint32;
typedef int32_t  Sint32;
typedef uint64_t Uint64;
typedef int64_t  Sint64;

typedef enum { SDL_FALSE = 0, SDL_TRUE = 1 } SDL_bool;

#define SDLCALL
#define SDL_MAJOR_VERSION 2
#define SDL_MINOR_VERSION 0
#define SDL_PATCHLEVEL    0
#define SDL_COMPILEDVERSION 2000

/* ---------------- RWops ---------------- */

#define RW_SEEK_SET 0
#define RW_SEEK_CUR 1
#define RW_SEEK_END 2

#define SDL_RWOPS_UNKNOWN   0
#define SDL_RWOPS_STDFILE   2
#define SDL_RWOPS_MEMORY    5
#define SDL_RWOPS_MEMORY_RO 6

typedef struct SDL_RWops {
	Sint64 (*size)(struct SDL_RWops* context);
	Sint64 (*seek)(struct SDL_RWops* context, Sint64 offset, int whence);
	size_t (*read)(struct SDL_RWops* context, void* ptr, size_t size, size_t maxnum);
	size_t (*write)(struct SDL_RWops* context, const void* ptr, size_t size, size_t num);
	int    (*close)(struct SDL_RWops* context);
	Uint32 type;
	union {
		struct { FILE* fp; } stdio;
		struct { Uint8* base; Uint8* here; Uint8* stop; } mem;
		struct { void* data1; void* data2; } unknown;
	} hidden;
} SDL_RWops;

SDL_RWops* SDL_RWFromFile(const char* file, const char* mode);
SDL_RWops* SDL_RWFromMem(void* mem, int size);
SDL_RWops* SDL_RWFromConstMem(const void* mem, int size);
SDL_RWops* SDL_AllocRW(void);
void       SDL_FreeRW(SDL_RWops* area);

#define SDL_RWsize(ctx)         (ctx)->size(ctx)
#define SDL_RWseek(ctx, o, w)   (ctx)->seek(ctx, o, w)
#define SDL_RWtell(ctx)         (ctx)->seek(ctx, 0, RW_SEEK_CUR)
#define SDL_RWread(ctx, p, s, n)  (ctx)->read(ctx, p, s, n)
#define SDL_RWwrite(ctx, p, s, n) (ctx)->write(ctx, p, s, n)
#define SDL_RWclose(ctx)        (ctx)->close(ctx)

Uint8  SDL_ReadU8(SDL_RWops* src);
Uint16 SDL_ReadLE16(SDL_RWops* src);
Uint32 SDL_ReadLE32(SDL_RWops* src);
Uint64 SDL_ReadLE64(SDL_RWops* src);
size_t SDL_WriteU8(SDL_RWops* dst, Uint8 value);
size_t SDL_WriteLE16(SDL_RWops* dst, Uint16 value);
size_t SDL_WriteLE32(SDL_RWops* dst, Uint32 value);
size_t SDL_WriteLE64(SDL_RWops* dst, Uint64 value);

/* ---------------- memory / misc ---------------- */

#define SDL_malloc  malloc
#define SDL_calloc  calloc
#define SDL_realloc realloc
#define SDL_free    free
#define SDL_memcpy  memcpy
#define SDL_memset  memset
#define SDL_tolower tolower

int         SDL_SetError(const char* fmt, ...);
const char* SDL_GetError(void);
void        SDL_ClearError(void);

char* SDL_GetBasePath(void);

Uint32 SDL_GetTicks(void);
Uint64 SDL_GetPerformanceCounter(void);
Uint64 SDL_GetPerformanceFrequency(void);
void   SDL_Delay(Uint32 ms);

/* Single tasked game: mutexes are no-ops */
typedef struct SDL_mutex SDL_mutex;
static inline SDL_mutex* SDL_CreateMutex(void) { return (SDL_mutex*)1; }
static inline int  SDL_LockMutex(SDL_mutex*)   { return 0; }
static inline int  SDL_UnlockMutex(SDL_mutex*) { return 0; }
static inline void SDL_DestroyMutex(SDL_mutex*) {}

/* ---------------- surfaces (8-bit only) ---------------- */

typedef struct SDL_Rect { int x, y, w, h; } SDL_Rect;

typedef struct SDL_Color { Uint8 r, g, b, a; } SDL_Color;

typedef struct SDL_Palette {
	int        ncolors;
	SDL_Color* colors;
	Uint32     version;
	int        refcount;
} SDL_Palette;

typedef struct SDL_PixelFormat {
	Uint32       format;
	SDL_Palette* palette;
	Uint8        BitsPerPixel;
	Uint8        BytesPerPixel;
} SDL_PixelFormat;

typedef struct SDL_Surface {
	Uint32           flags;
	SDL_PixelFormat* format;
	int              w, h;
	int              pitch;
	void*            pixels;
	SDL_Rect         clip_rect;
	int              colorkey;      // -1 = none
	int              refcount;
} SDL_Surface;

SDL_Surface* SDL_CreateRGBSurface(Uint32 flags, int width, int height, int depth,
                                  Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask);
void         SDL_FreeSurface(SDL_Surface* surface);
int          SDL_SetSurfacePalette(SDL_Surface* surface, SDL_Palette* palette);
int          SDL_SetColorKey(SDL_Surface* surface, int flag, Uint32 key);
int          SDL_FillRect(SDL_Surface* dst, const SDL_Rect* rect, Uint32 color);
int          SDL_BlitSurface(SDL_Surface* src, const SDL_Rect* srcrect, SDL_Surface* dst, SDL_Rect* dstrect);
int          SDL_BlitScaled(SDL_Surface* src, const SDL_Rect* srcrect, SDL_Surface* dst, SDL_Rect* dstrect);
SDL_bool     SDL_SetClipRect(SDL_Surface* surface, const SDL_Rect* rect);
static inline int  SDL_LockSurface(SDL_Surface*)   { return 0; }
static inline void SDL_UnlockSurface(SDL_Surface*) {}

SDL_Palette* SDL_AllocPalette(int ncolors);
void         SDL_FreePalette(SDL_Palette* palette);
int          SDL_SetPaletteColors(SDL_Palette* palette, const SDL_Color* colors, int firstcolor, int ncolors);

/* Loads 8-bit BMP (uncompressed / RLE8) and palette PNG files */
SDL_Surface* SDL_LoadBMP_RW(SDL_RWops* src, int freesrc);
SDL_Surface* SDL_LoadBMP(const char* file);

/* SDL_image */
#define IMG_INIT_PNG 2
static inline int  IMG_Init(int flags) { return flags; }
static inline void IMG_Quit(void) {}
SDL_Surface* IMG_Load_RW(SDL_RWops* src, int freesrc);
