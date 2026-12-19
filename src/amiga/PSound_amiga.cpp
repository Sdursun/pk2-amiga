// PSound for AmigaOS 3: a software mixer in its own process, played
// through ahi.device (double buffered, 16-bit stereo). Music (XM, MOD,
// S3M) is rendered by ibxm, sound effects are 8/16-bit WAV files.
#include "engine/PSound.hpp"
#include "engine/PLog.hpp"

#include <SDL.h>

#include <cstring>
#include <cstdlib>

#include <exec/exec.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <devices/ahi.h>
#include <exec/execbase.h>

#include <proto/exec.h>
#include <proto/dos.h>

// dos.library's Write() inline macro would hide PLog::Write
#undef Write
#undef Read

extern "C" {
#include "ibxm.h"
}

namespace PSound {

/* ------------------------------------------------------------------ */

static const int MAX_RATE    = 48000;
static const int MAX_FRAMES  = 2048;
static int       out_rate    = 22050;         // set once by the audio process
static int       buf_frames  = 1024;          // per AHI buffer (35 - 46 ms)
static bool      interpolate = false;         // smoother music, for fast CPUs
static const int MAX_SOUNDS  = 300;

struct Sfx {
	s8*  data;       // signed 8-bit mono
	u32  length;     // samples
	u32  rate;
};

struct Channel {
	const Sfx* sfx;
	u32  pos;        // 16.16 fixed point
	u32  step;       // 16.16
	int  vol_l, vol_r;    // 0..256
	volatile bool playing;
};

struct Music {
	struct module* module;
	struct replay* replay;
	char* file_data;
};

static Sfx     sounds[MAX_SOUNDS];
static Channel channels[CHANNELS];

static Music   music       = { NULL, NULL, NULL };
static Music   overlay     = { NULL, NULL, NULL };
static Music*  current     = NULL;     // what the mixer plays (NULL = silence)
static bool    overlay_playing = false;
static PFile::Path playing_path("");

static int     mus_volume = 100;
static float   mus_volume_now = 100;
static volatile int mus_gain = 256;    // 0..256, read by the mixer

static int*    mus_buf = NULL;         // ibxm output, stereo ints
static int     mus_buf_len = 0;        // stereo frames in mus_buf
static int     mus_buf_pos = 0;

static s16*    out_buf[2] = { NULL, NULL };
static int*    mix_buf = NULL;

static struct SignalSemaphore lock;
static struct Process* audio_proc = NULL;
static struct Task*    main_task = NULL;
static volatile int    audio_state = 0;     // 0 starting, 1 running, -1 failed / ended
static BYTE            done_signal = -1;
static bool            ready = false;

/* ------------------------------------------------------------------ mixer */

static void render_music(int* dst, int frames) {

	if (!current || !current->replay) return;

	int gain = mus_gain;

	while (frames > 0) {

		if (mus_buf_pos >= mus_buf_len) {
			mus_buf_len = replay_get_audio(current->replay, mus_buf, 0);
			mus_buf_pos = 0;
			if (mus_buf_len <= 0) return;
		}

		int n = mus_buf_len - mus_buf_pos;
		if (n > frames) n = frames;

		const int* src = mus_buf + mus_buf_pos * 2;
		if (gain >= 256) {
			for (int i = 0; i < n * 2; i++)
				dst[i] += src[i];
		} else {
			for (int i = 0; i < n * 2; i++)
				dst[i] += (src[i] * gain) >> 8;
		}

		dst += n * 2;
		frames -= n;
		mus_buf_pos += n;

	}

}

static void render_sfx(int* dst, int frames) {

	for (int c = 0; c < CHANNELS; c++) {

		Channel* ch = &channels[c];
		if (!ch->playing || !ch->sfx) continue;

		const s8* data = ch->sfx->data;
		const u32 end = ch->sfx->length << 16;
		u32 pos = ch->pos;
		const u32 step = ch->step;
		const int vl = ch->vol_l, vr = ch->vol_r;
		int* d = dst;

		for (int i = 0; i < frames; i++) {
			if (pos >= end) { ch->playing = false; break; }
			// linear interpolation (data has one extra sample at the end)
			int a = data[pos >> 16], b = data[(pos >> 16) + 1];
			int s = (a << 8) + (((b - a) * (int)(pos & 0xFFFF)) >> 8);   // 16-bit
			d[0] += (s * vl) >> 8;
			d[1] += (s * vr) >> 8;
			d += 2;
			pos += step;
		}

		ch->pos = pos;

	}

}

// Music alone nearly fills the 16-bit range, so leave some room for the
// sound effects and round off the peaks instead of cutting them.
static inline int limit(int v) {

	const int KNEE = 20000, ROOM = 32767 - KNEE;

	v = v * 3 / 4;
	if (v > KNEE) {
		int x = v - KNEE;
		if (x > 100000) x = 100000;
		return KNEE + x * ROOM / (x + ROOM);
	}
	if (v < -KNEE) {
		int x = -v - KNEE;
		if (x > 100000) x = 100000;
		return -KNEE - x * ROOM / (x + ROOM);
	}
	return v;

}

static void mix(s16* out, int frames) {

	memset(mix_buf, 0, frames * 2 * sizeof(int));

	ObtainSemaphore(&lock);
	render_music(mix_buf, frames);
	render_sfx(mix_buf, frames);
	ReleaseSemaphore(&lock);

	for (int i = 0; i < frames * 2; i++)
		out[i] = (s16)limit(mix_buf[i]);

}

/* ------------------------------------------------------------------ audio process */

// The mixing frequency set for AHI's default unit (0 = unknown). Playing at
// this rate avoids AHI's resampling, which adds noise.
static int ahi_unit_rate(void) {

	static u8 buf[2048];

	BPTR f = Open((CONST_STRPTR)"ENV:Sys/ahi.prefs", MODE_OLDFILE);
	if (!f) return 0;
	LONG len = FRead(f, buf, 1, sizeof(buf));
	Close(f);

	if (len < 12 || memcmp(buf, "FORM", 4) || memcmp(buf + 8, "PREF", 4)) return 0;

	for (LONG off = 12; off + 8 <= len; ) {

		ULONG size;
		memcpy(&size, buf + off + 4, 4);
		if (size > (ULONG)(len - off - 8)) break;

		if (!memcmp(buf + off, "AHIU", 4) && size >= 12) {

			struct AHIUnitPrefs p;
			memset(&p, 0, sizeof(p));
			memcpy(&p, buf + off + 8, size < sizeof(p) ? size : sizeof(p));

			if (p.ahiup_Unit == AHI_DEFAULT_UNIT) {
				return (int)p.ahiup_Frequency;
			}

		}

		off += 8 + ((size + 1) & ~1UL);

	}

	return 0;

}

static void audio_entry(void) {

	struct MsgPort* port = CreateMsgPort();
	struct AHIRequest* req[2] = { NULL, NULL };
	bool device_open = false;

	if (port)
		req[0] = (struct AHIRequest*)CreateIORequest(port, sizeof(struct AHIRequest));

	if (req[0]) {
		req[0]->ahir_Version = 4;
		device_open = OpenDevice((CONST_STRPTR)AHINAME, AHI_DEFAULT_UNIT, (struct IORequest*)req[0], 0) == 0;
	}

	if (device_open) {
		req[1] = (struct AHIRequest*)AllocMem(sizeof(struct AHIRequest), MEMF_ANY);
		if (req[1]) memcpy(req[1], req[0], sizeof(struct AHIRequest));
	}

	if (!device_open || !req[1]) {

		audio_state = -1;

	} else {

		// The slower CPUs stay at 22 kHz without interpolation
		if (SysBase->AttnFlags & AFF_68040) {
			int rate = ahi_unit_rate();
			if (rate >= 16000 && rate <= MAX_RATE) out_rate = rate;
			interpolate = true;
		}
		buf_frames = out_rate > 30000 ? 2048 : 1024;

		audio_state = 1;

		struct AHIRequest* link = NULL;
		int cur = 0;

		while (1) {

			mix(out_buf[cur], buf_frames);

			struct AHIRequest* r = req[cur];
			r->ahir_Std.io_Message.mn_Node.ln_Pri = 0;
			r->ahir_Std.io_Command = CMD_WRITE;
			r->ahir_Std.io_Data    = out_buf[cur];
			r->ahir_Std.io_Length  = buf_frames * 2 * sizeof(s16);
			r->ahir_Std.io_Offset  = 0;
			r->ahir_Frequency      = out_rate;
			r->ahir_Type           = AHIST_S16S;
			r->ahir_Volume         = 0x10000;
			r->ahir_Position       = 0x8000;
			r->ahir_Link           = link;
			SendIO((struct IORequest*)r);

			if (link) {
				ULONG sigs = Wait(SIGBREAKF_CTRL_C | (1UL << port->mp_SigBit));
				if (sigs & SIGBREAKF_CTRL_C) {
					AbortIO((struct IORequest*)r);
					WaitIO((struct IORequest*)r);
					AbortIO((struct IORequest*)link);
					WaitIO((struct IORequest*)link);
					link = NULL;
					break;
				}
				WaitIO((struct IORequest*)link);
			}

			link = r;
			cur ^= 1;

			if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) {
				AbortIO((struct IORequest*)link);
				WaitIO((struct IORequest*)link);
				break;
			}

		}

		audio_state = -1;

	}

	if (req[1]) FreeMem(req[1], sizeof(struct AHIRequest));
	if (device_open) CloseDevice((struct IORequest*)req[0]);
	if (req[0]) DeleteIORequest((struct IORequest*)req[0]);
	if (port) DeleteMsgPort(port);

	Forbid();
	audio_proc = NULL;
	Signal(main_task, 1UL << done_signal);
	// the process ends when it returns; Forbid() is cleared by the exit

}

/* ------------------------------------------------------------------ sound effects */

static inline u16 rd16(const u8* p) { return (u16)(p[0] | (p[1] << 8)); }
static inline u32 rd32(const u8* p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

static bool parse_wav(const u8* buf, size_t len, Sfx* out) {

	if (len < 12 || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4))
		return false;

	u16 format = 0, nch = 0, bits = 0;
	u32 rate = 0;
	const u8* data = NULL;
	u32 data_len = 0;

	size_t off = 12;
	while (off + 8 <= len) {
		const u8* ck = buf + off;
		u32 ck_len = rd32(ck + 4);
		if (!memcmp(ck, "fmt ", 4) && ck_len >= 16 && off + 8 + 16 <= len) {
			format = rd16(ck + 8);
			nch    = rd16(ck + 10);
			rate   = rd32(ck + 12);
			bits   = rd16(ck + 22);
		} else if (!memcmp(ck, "data", 4)) {
			data = ck + 8;
			data_len = ck_len;
			if (off + 8 + data_len > len) data_len = len - off - 8;
		}
		off += 8 + ck_len + (ck_len & 1);
	}

	if (format != 1 || !data || !nch || (bits != 8 && bits != 16) || !rate)
		return false;

	u32 frame = nch * (bits / 8);
	u32 count = data_len / frame;

	s8* samples = (s8*)malloc(count + 1);
	if (!samples) return false;
	samples[count] = 0;   // for the interpolation

	for (u32 i = 0; i < count; i++) {
		const u8* f = data + i * frame;
		int acc = 0;
		for (int c = 0; c < nch; c++) {
			if (bits == 8) acc += (int)f[c] - 128;
			else           acc += ((s16)rd16(f + c * 2)) >> 8;
		}
		samples[i] = (s8)(acc / nch);
	}

	out->data = samples;
	out->length = count;
	out->rate = rate;
	return true;

}

bool is_playing(int channel) {

	if (channel < 0 || channel >= CHANNELS) return false;
	return channels[channel].playing;

}

int load_sfx(PFile::Path path) {

	for (int i = 0; i < MAX_SOUNDS; i++) {

		if (sounds[i].data) continue;

		PFile::RW* rw = path.GetRW("r");
		if (!rw) {
			PLog::Write(PLog::ERR, "PSound", "Couldn't open %s", path.c_str());
			return -1;
		}

		void* buf = NULL;
		size_t size = rw->to_buffer(&buf);
		rw->close();

		bool ok = buf && parse_wav((const u8*)buf, size, &sounds[i]);
		free(buf);

		if (!ok) {
			PLog::Write(PLog::ERR, "PSound", "Couldn't load %s", path.c_str());
			return -1;
		}

		return i;

	}

	PLog::Write(PLog::ERR, "PSound", "No free sound slot");
	return -1;

}

//panoramic from -1000 to 1000, volume from 0 to 100
static void calc_volume(int panoramic, int volume, int* vl, int* vr) {

	if (volume < 0) volume = 0;
	if (volume > 100) volume = 100;
	if (panoramic < -1000) panoramic = -1000;
	if (panoramic > 1000) panoramic = 1000;

	int left = (panoramic + 1000) * 256 / 2000;     // like the SDL version
	int right = 256 - left;

	// keep centre at full volume
	left = left * 2;  if (left > 256) left = 256;
	right = right * 2; if (right > 256) right = 256;

	*vl = left * volume / 100;
	*vr = right * volume / 100;

}

int set_channel(int channel, int panoramic, int volume) {

	if (channel < 0 || channel >= CHANNELS) return -1;

	int vl, vr;
	calc_volume(panoramic, volume, &vl, &vr);
	channels[channel].vol_l = vl;
	channels[channel].vol_r = vr;
	return 0;

}

int play_sfx(int index, int volume, int panoramic, int freq) {

	if (index < 0 || index >= MAX_SOUNDS) return 1;
	if (!sounds[index].data) return 2;
	if (!ready) return -1;

	int channel = -1;
	for (int c = 0; c < CHANNELS; c++)
		if (!channels[c].playing) { channel = c; break; }

	if (channel == -1) {
		PLog::Write(PLog::ERR, "PSound", "No free channel");
		return -1;
	}

	if (freq <= 0) freq = 22050;

	int vl, vr;
	calc_volume(panoramic, volume, &vl, &vr);

	// The game's freq is relative to 22050 Hz
	u32 step = (u32)(((u64)sounds[index].rate * freq / 22050 << 16) / out_rate);

	ObtainSemaphore(&lock);
	Channel* ch = &channels[channel];
	ch->sfx = &sounds[index];
	ch->pos = 0;
	ch->step = step;
	ch->vol_l = vl;
	ch->vol_r = vr;
	ch->playing = true;
	ReleaseSemaphore(&lock);

	return channel;

}

int free_sfx(int index) {

	if (index < 0 || index >= MAX_SOUNDS || !sounds[index].data) return 0;

	ObtainSemaphore(&lock);
	for (int c = 0; c < CHANNELS; c++)
		if (channels[c].sfx == &sounds[index]) {
			channels[c].playing = false;
			channels[c].sfx = NULL;
		}
	ReleaseSemaphore(&lock);

	free(sounds[index].data);
	sounds[index].data = NULL;
	return 0;

}

void reset_sfx() {

	for (int i = 0; i < MAX_SOUNDS; i++)
		free_sfx(i);

}

/* ------------------------------------------------------------------ music */

static void free_music(Music* m) {

	if (m->replay) dispose_replay(m->replay);
	if (m->module) dispose_module(m->module);
	free(m->file_data);
	m->replay = NULL;
	m->module = NULL;
	m->file_data = NULL;

}

static bool load_music(PFile::Path path, Music* m) {

	PFile::RW* rw = path.GetRW("r");
	if (!rw) {
		PLog::Write(PLog::WARN, "PSound", "Can't open %s", path.c_str());
		return false;
	}

	void* buf = NULL;
	size_t size = rw->to_buffer(&buf);
	rw->close();
	if (!buf || size == 0) { free(buf); return false; }

	struct data d;
	d.buffer = (char*)buf;
	d.length = (int)size;

	char message[64] = "";
	struct module* mod = module_load(&d, message);
	if (!mod) {
		PLog::Write(PLog::WARN, "PSound", "Can't load %s: %s", path.c_str(), message);
		free(buf);
		return false;
	}

	struct replay* rep = new_replay(mod, out_rate, interpolate ? 1 : 0);
	if (!rep) {
		dispose_module(mod);
		free(buf);
		return false;
	}

	// ibxm copies what it needs
	free(buf);

	m->module = mod;
	m->replay = rep;
	m->file_data = NULL;
	return true;

}

static void set_current(Music* m, bool restart) {

	ObtainSemaphore(&lock);
	if (m && restart && m->replay)
		replay_set_sequence_pos(m->replay, 0);
	current = m;
	mus_buf_len = mus_buf_pos = 0;
	ReleaseSemaphore(&lock);

}

int start_music(PFile::Path path) {

	if (playing_path == path && current == &music)
		return 1;

	set_current(NULL, false);
	overlay_playing = false;
	free_music(&music);

	playing_path = path;

	if (!load_music(path, &music)) {
		playing_path = PFile::Path("");
		return -1;
	}

	set_current(&music, true);
	mus_gain = (int)(mus_volume_now * 256 / 100);

	PLog::Write(PLog::DEBUG, "PSound", "Loaded %s", path.c_str());
	return 0;

}

void set_musicvolume(int volume) {

	mus_volume = volume;

}

void set_musicvolume_now(int volume) {

	mus_volume = volume;
	mus_volume_now = volume;
	mus_gain = volume * 256 / 100;

}

void stop_music() {

	set_current(NULL, false);
	overlay_playing = false;

}

int resume_music() {

	if (!overlay_playing) return -1;

	if (!music.replay) {
		PLog::Write(PLog::WARN, "PSound", "No music loaded");
		return -1;
	}

	set_current(&music, true);
	overlay_playing = false;
	return 0;

}

int play_overlay_music() {

	if (overlay_playing) return -1;

	if (!overlay.replay) {
		PLog::Write(PLog::WARN, "PSound", "No overlay music loaded");
		return -1;
	}

	set_current(&overlay, true);
	overlay_playing = true;
	return 0;

}

int load_overlay_music(PFile::Path path) {

	if (overlay_playing)
		resume_music();

	if (current == &overlay)
		set_current(NULL, false);

	free_music(&overlay);

	if (!load_music(path, &overlay))
		return -1;

	PLog::Write(PLog::DEBUG, "PSound", "Loaded %s to overlay music", path.c_str());
	return 0;

}

/* ------------------------------------------------------------------ init */

// Also called by exit(): the process must never outlive the program
static void stop_audio() {

	if (!ready) return;

	Forbid();
	if (audio_proc)
		Signal((struct Task*)audio_proc, SIGBREAKF_CTRL_C);
	Permit();
	Wait(1UL << done_signal);
	ready = false;

}

int init(int, bool) {

	memset(sounds, 0, sizeof(sounds));
	memset(channels, 0, sizeof(channels));
	InitSemaphore(&lock);

	mus_buf = (int*)malloc(calculate_mix_buf_len(MAX_RATE) * sizeof(int));
	mix_buf = (int*)malloc(MAX_FRAMES * 2 * sizeof(int));
	out_buf[0] = (s16*)AllocMem(MAX_FRAMES * 2 * sizeof(s16), MEMF_PUBLIC | MEMF_CLEAR);
	out_buf[1] = (s16*)AllocMem(MAX_FRAMES * 2 * sizeof(s16), MEMF_PUBLIC | MEMF_CLEAR);

	if (!mus_buf || !mix_buf || !out_buf[0] || !out_buf[1]) {
		PLog::Write(PLog::ERR, "PSound", "Out of memory");
		return -1;
	}

	main_task = FindTask(NULL);
	done_signal = AllocSignal(-1);
	if (done_signal == -1) return -1;

	audio_state = 0;
	audio_proc = CreateNewProcTags(
		NP_Entry, (ULONG)audio_entry,
		NP_Name, (ULONG)"Pekka Kana 2 audio",
		NP_Priority, 20,
		NP_StackSize, 16384,
		TAG_DONE);

	if (!audio_proc) {
		PLog::Write(PLog::ERR, "PSound", "Couldn't start the audio process");
		FreeSignal(done_signal);
		done_signal = -1;
		return -1;
	}

	// Wait until ahi.device is open (or failed). No time limit: an AHI driver
	// may show a requester while ahi.device loads, until the user answers it.
	while (audio_state == 0)
		Delay(1);

	if (audio_state != 1) {
		PLog::Write(PLog::ERR, "PSound", "Couldn't open ahi.device - no sound");
		Wait(1UL << done_signal);
		FreeSignal(done_signal);
		done_signal = -1;
		return -1;
	}

	ready = true;
	atexit(stop_audio);
	PLog::Write(PLog::DEBUG, "PSound", "AHI audio running, %i Hz", out_rate);
	return 0;

}

int update() {

	const float VOLUME_DELAY = 19.f;

	mus_volume_now = (VOLUME_DELAY * mus_volume_now + mus_volume) / (VOLUME_DELAY + 1);
	mus_gain = (int)(mus_volume_now * 256 / 100);

	return 0;

}

int terminate() {

	stop_audio();

	if (done_signal != -1) {
		FreeSignal(done_signal);
		done_signal = -1;
	}

	set_current(NULL, false);
	reset_sfx();
	free_music(&music);
	free_music(&overlay);

	if (out_buf[0]) FreeMem(out_buf[0], MAX_FRAMES * 2 * sizeof(s16));
	if (out_buf[1]) FreeMem(out_buf[1], MAX_FRAMES * 2 * sizeof(s16));
	out_buf[0] = out_buf[1] = NULL;
	free(mus_buf); mus_buf = NULL;
	free(mix_buf); mix_buf = NULL;

	return 0;

}

}
