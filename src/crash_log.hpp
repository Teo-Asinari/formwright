#pragma once
// A crash log for the viewport on Windows. A crash inside the graphics
// driver leaves Windows' own report with only the driver's name and an
// offset; this writes the whole stack, symbolized from the build's PDBs, and
// the last GPU step the viewport marked, to
// %LOCALAPPDATA%\Formwright\crash.log, with a minidump beside it. Elsewhere it
// does nothing.

namespace formwright_crash {

// Installs the handler. Call once, early.
void install();

// Marks what the viewport is doing, for the log. `step` must be a string
// literal: only the pointer is kept.
void step(const char *step) noexcept;

// From the main thread: frames are being drawn. Once watch_for_stalls has
// been called from the main thread, a frame that does not come for ten
// seconds logs the main thread's stack, as a crash does.
void heartbeat() noexcept;
void watch_for_stalls();

// Input: the main thread took an input event from the queue. With the
// window (an HWND) set, the watcher also notices the user using the mouse or
// keyboard over the focused window while no input reaches the queue for five
// seconds -- an app that draws but hears nothing -- logs the main thread's
// stack once, and raises a flag take_input_stall() reads (and clears).
void input_seen() noexcept;
void set_window(void *window) noexcept;
[[nodiscard]] bool take_input_stall() noexcept;

} // namespace formwright_crash
