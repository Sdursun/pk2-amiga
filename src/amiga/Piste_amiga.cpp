// Piste main loop for AmigaOS 3
#include "engine/Piste.hpp"
#include "engine/platform.hpp"
#include "amiga/amiga.hpp"

#include <SDL.h>
#include <cstdlib>

#define UPDATE_FPS 30 //Update FPS each 30 frames

// libnix: run on a stack of this size, whatever the shell or icon gives
extern "C" { unsigned long __stack = 256 * 1024; }

// libnix ends the program at once when Ctrl-C arrives during a file access.
// That would leave the audio process running in freed memory and crash the
// machine. Amiga::pump_events() handles Ctrl-C instead.
extern "C" { void __chkabort(void) {} }

namespace Piste {

static int desired_fps = 60;

static bool ready = false;
static bool running = false;

static float avrg_fps = 0;

static bool debug = false;
static bool draw = true;

static void wait_frame() {

	static u64 last_time = SDL_GetPerformanceCounter();

	u64 freq = SDL_GetPerformanceFrequency();
	u64 one_frame = freq / desired_fps;
	u64 exit_time = last_time + one_frame;

	u64 curr_time = SDL_GetPerformanceCounter();

	if (curr_time >= exit_time) {
		// Running late: don't try to catch up
		last_time = curr_time;
		return;
	}

	u32 ms = (u32)((exit_time - curr_time) * 1000 / freq);
	if (ms > 1)
		SDL_Delay(ms - 1);

	while (1) {
		u64 c = SDL_GetPerformanceCounter();
		if (c >= exit_time || c < last_time)
			break;
	}

	last_time = exit_time;

}

// Profiling (PK2_PROFILE env variable): time spent per frame in each part
static bool profile = false;
static u64 prof_logic = 0, prof_render = 0, prof_clear = 0, prof_wait = 0;
static int prof_frames = 0;

static void logic() {

	if (!Amiga::pump_events())
		running = false;

	u64 t0 = SDL_GetPerformanceCounter();

	if (draw) {
		PGui::update();
		void* buffer8;
		PDraw::get_buffer_data(&buffer8);
		PRender::update(buffer8);
	}

	u64 t1 = SDL_GetPerformanceCounter();

	PDraw::update();

	u64 t2 = SDL_GetPerformanceCounter();

	if (desired_fps > 0 && draw && !(Amiga::display_sync && desired_fps == 60))
		wait_frame();

	u64 t3 = SDL_GetPerformanceCounter();

	if (profile) {
		prof_render += t1 - t0;
		prof_clear  += t2 - t1;
		prof_wait   += t3 - t2;
		if (++prof_frames >= 120) {
			u64 f = SDL_GetPerformanceFrequency() / 10000;   // 0.1 ms units
			PLog::Write(PLog::DEBUG, "Profile", "per frame (0.1 ms): logic %lu render %lu clear %lu wait %lu",
				(unsigned long)(prof_logic / prof_frames / f), (unsigned long)(prof_render / prof_frames / f),
				(unsigned long)(prof_clear / prof_frames / f), (unsigned long)(prof_wait / prof_frames / f));
			prof_logic = prof_render = prof_clear = prof_wait = 0;
			prof_frames = 0;
		}
	}

	PInput::update();
	PSound::update();

	if (debug)
		fflush(stdout);

}

void init(int width, int height, const char* name, const char* icon, int render_method, int audio_buffer_size, bool audio_multi_thread) {

	profile = getenv("PK2_PROFILE") != NULL;

	PDraw::init(width, height);
	if (PRender::init(width, height, name, icon, render_method) != 0)
		return;
	PInput::init();
	PSound::init(audio_buffer_size, audio_multi_thread);

	ready = true;

}

void terminate() {

	PSound::terminate();
	PInput::terminate();
	PRender::terminate();
	PDraw::terminate();

	ready = false;

}

void loop(int (*GameLogic)()) {

	static int frame_counter = 0;
	static u32 last_time = SDL_GetTicks();

	running = true;

	while (running) {

		u64 t = SDL_GetPerformanceCounter();
		if (GameLogic()) break;
		prof_logic += SDL_GetPerformanceCounter() - t;

		logic();

		frame_counter++;
		if (frame_counter >= UPDATE_FPS) {

			frame_counter = 0;
			u32 elapsed_time = SDL_GetTicks() - last_time;
			if (elapsed_time == 0) elapsed_time = 1;

			avrg_fps = 1000.f * UPDATE_FPS / elapsed_time;
			last_time += elapsed_time;

		}

		draw = true;

	}

}

void stop() { running = false; }

int get_fps() { return (int)avrg_fps; }

void set_debug(bool set) { debug = set; }

int set_fps(int fps) {

	if (fps == -1) {
		// No usable vsync: fall back to 60 fps
		desired_fps = 60;
		return PRender::set_vsync(true);
	}

	desired_fps = fps;
	return PRender::set_vsync(false);

}

void ignore_frame() { draw = false; }

bool is_ready() { return ready; }

}
