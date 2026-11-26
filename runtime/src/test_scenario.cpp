// The scripted-input test scenarios of the Wind Waker HD engine (input_sdl.cpp TPHD_TEST_* variables) count game time
// from the last save-state load; TP HD's save states give that load, and the rest of those clocks stay at their start
#include <cstdint>

#include "interp.h"
#include "savestate.h"

namespace game_hooks {
bool state_loaded() { return ss::last_load_frame() != 0; }
uint64_t link_steps() { return state_loaded() ? interp::logic_steps() - ss::last_load_step() : 0; }
}  // namespace game_hooks
namespace ss {
void test_origin_reseed() {}
uint64_t test_scenario_paused(uint64_t) { return 0; }
}  // namespace ss
namespace interp {
double input_step_offset() { return 0; }
}  // namespace interp
namespace test_aids {
uint64_t origin_step() { return 0; }
}  // namespace test_aids
