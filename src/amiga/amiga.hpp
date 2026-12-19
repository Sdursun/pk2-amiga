// Shared state of the AmigaOS 3 backend
#pragma once

struct Screen;
struct Window;

namespace Amiga {

extern struct Screen* screen;
extern struct Window* window;

// Processes the window's IDCMP messages (keyboard, mouse).
// Returns false when the user asked to quit.
bool pump_events();

// Joystick / CD32 pad state (lowlevel.library), updated by pump_events
extern unsigned long joy_state;

}
