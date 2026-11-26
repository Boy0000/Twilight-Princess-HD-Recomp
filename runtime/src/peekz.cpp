// TP HD's depth peeks (dPeekZ_c, the GameCube's GXPeekZ; the sun's lens flare fades with them when
// something is in front of it). The game queues screen points, and once a frame peekData (029196A0)
// reads each point's depth. HD reads it from a CPU-linear view (tiling aperture) of the depth buffer
// converted to a texture (02BD5C50), which this renderer doesn't write back to guest memory. The hook
// answers each point from the latest GPU readback of that pixel instead (the far plane until there is
// one) and has the renderer read the points again (OP_PEEK_Z). An answer is kept by the result address
// that asked (the sun asks with the same ones every frame, from points that move a little), so it is a
// frame old, as HD's own aperture read is. It is written here, when that address asks again, never from
// the GPU's completion: an object that asked may be gone by then.
//
// dPeekZ_c: u8 count at +0, then cells of { s16 x, s16 y, u32* result } from +4, in the GameCube's
// 640x456 screen; 02BD5C50 maps them to the 1920x1080 depth buffer, mirrored in x when the byte at
// 1012C8E3 is set.
#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "gx2/gx2_cmd.h"
#include "runtime.h"

namespace peekz {
static std::mutex g_mu;
static std::unordered_map<uint32_t, uint32_t> g_depth;  // result address -> 24-bit depth (0xFFFFFF = far)

// GPU completion (metal_main.mm)
void publish(uint32_t dst, uint32_t depth) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_depth[dst] = depth;
}
}  // namespace peekz

extern "C" void hook_029196A0(Cpu* c) {
    const uint32_t obj = c->r[3], n = std::min<uint32_t>(ld8(obj), 64);
    const bool mirror = ld8(0x1012C8E3) != 0;
    std::vector<uint32_t> req{gx2::converted_depth()};
    {
        std::lock_guard<std::mutex> lk(peekz::g_mu);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t cell = obj + 4 + i * 8, dst = ld32(cell + 4);
            int x = std::clamp((int)((int16_t)ld16(cell) * 1920.0f / 640.0f + 0.5f), 0, 1919);
            int y = std::clamp((int)((int16_t)ld16(cell + 2) * 1080.0f / 456.0f + 0.5f), 0, 1079);
            if (mirror) x = 1919 - x;
            if (!dst) continue;
            auto it = peekz::g_depth.find(dst);
            st32(dst, it != peekz::g_depth.end() ? it->second : 0xFFFFFF);
            req.insert(req.end(), {(uint32_t)x, (uint32_t)y, dst});
        }
    }
    st8(obj, 0);  // as the game's function: the cells are answered
    if (req[0] && req.size() > 1) gx2::emit(gx2::OP_PEEK_Z, req.data(), (uint32_t)req.size());
}

// The renderer's depth-peek bookkeeping (gfx/depth_peek.h), which its own peek_z and the renderer smoke test use
#include "gfx/depth_peek.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <unordered_map>
namespace gfx::depth_peek {
namespace {
AnswerGate g_gate;
std::mutex g_publishMutex;
std::unordered_map<uint32_t, uint64_t> g_completed;  // per destination: the newest ticket written
struct Held { uint64_t ticket; uint32_t dst, depth; };
std::vector<Held> g_held;  // the default (3): answers kept back until the game's swap after the next one
void write_answer(uint64_t ticket, uint32_t dst, uint32_t depth) {  // under g_publishMutex
    // Submission drains can retire newer fences before older ones. Never overwrite a newer answer.
    if (!dst || g_completed[dst] >= ticket) return;
    g_completed[dst] = ticket;
    st32(dst, depth);
    static const bool log = getenv("TPHD_PEEKZ_LOG") != nullptr;
    if (log) LOG("[peekz] %08X: %06X", dst, depth);
}
}
static std::atomic<int> g_forced_mode{-1};
void force_mode_for_test(int m) { g_forced_mode = m; }
int mode() {
    if (const int f = g_forced_mode.load(); f >= 0) return f;
    static const int m = [] {
        const char* e = getenv("TPHD_PEEKZ_SYNC");
        const int v = e && *e ? atoi(e) : 3;
        if (v != 3) LOG("[peekz] TPHD_PEEKZ_SYNC=%d: %s", v, v == 0 ? "answers whenever the GPU frame completes (not deterministic)"
                        : v == 1 ? "test: answers one step after the request, as on the Wii U"
                        : v == 2 ? "test: one step after, with a synchronous copy at each peek" : "unknown, using 3");
        return v >= 0 && v <= 3 ? v : 3;
    }();
    return m;
}
bool synchronous() { return mode() != 0; }
void issued() { g_gate.issue(); }
void answered() { g_gate.answer(); }
bool outstanding() { return g_gate.open(); }
bool wanted() { return g_gate.wanted(); }
void set_render_wake(void (*wake)()) { std::lock_guard lock(g_gate.mutex); g_gate.wakeRender = wake; }
void wait_answered() {
    if (!synchronous()) return;
    if (mode() == 3) {
        // the answers of the previous frame's requests are written now: the game reads them at its next
        // step, two steps after it asked
        static uint64_t previous = 0;
        const uint64_t target = previous;
        previous = g_gate.issued_count();
        if (!g_gate.wait_until(target, std::chrono::seconds(5)))
            LOG("[peekz] depth peeks not answered after 5 s; going on without them");
        std::lock_guard lock(g_publishMutex);
        auto keep = g_held.begin();
        for (auto& h : g_held)
            if (h.ticket <= target) write_answer(h.ticket, h.dst, h.depth);
            else *keep++ = h;
        g_held.erase(keep, g_held.end());
        return;
    }
    // the render thread answers in command order; a generous limit guards against a lost request
    if (!g_gate.wait(std::chrono::seconds(5)))
        LOG("[peekz] depth peeks not answered after 5 s; going on without them");
}
uint64_t next_ticket() { static std::atomic<uint64_t> serial{0}; return ++serial; }
void publish(uint64_t ticket, const std::vector<uint32_t>& destinations, const std::vector<uint32_t>& depths) {
    std::lock_guard lock(g_publishMutex);
    for (size_t i = 0; i < destinations.size(); i++) {
        if (mode() == 3) g_held.push_back({ticket, destinations[i], depths[i]});
        else write_answer(ticket, destinations[i], depths[i]);
    }
}
}
