// The GamePad screen's game state for the display modes (automatic picture-in-picture, One screen's pause view)
// is read from Wind Waker HD's UI objects; TP HD's are elsewhere and not read yet, so the state stays unavailable
#include "display_modes.h"

namespace gfx {
void display_read_gamepad_ui() {
    if (!display_gamepad_state_needed()) return;
    display_gamepad_ui(GamePadUiState{});
}
}  // namespace gfx
