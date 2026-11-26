// The settings overlay confirms with the Wii U's A and goes back with its B (input_map::face_input), by position and by label
#include <cstdio>
#include <cstdlib>

#include "imgui.h"
#include "input_map.h"
#include "overlay/gamepad_nav.h"

using namespace input_map;

static int g_failed = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        if (!(x)) fprintf(stderr, "%s:%d: FAILED %s\n", __FILE__, __LINE__, #x), g_failed++; \
    } while (0)

// ImGui's confirm (FaceDown) and back (FaceRight) after one frame with `pad` pressed
static void press(int pad, bool& confirm, bool& back) {
    const int face[4] = {face_input(kA), face_input(kB), face_input(kX), face_input(kY)};
    overlay::GamepadNavigation nav;
    float idle[kPadCount] = {}, values[kPadCount] = {};
    ImGuiIO& io = ImGui::GetIO();
    nav.feed(io, idle, idle, true, false, face);
    ImGui::NewFrame();
    ImGui::EndFrame();
    values[pad] = 1;
    nav.feed(io, values, idle, true, false, face);
    ImGui::NewFrame();
    confirm = ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown);
    back = ImGui::IsKeyDown(ImGuiKey_GamepadFaceRight);
    ImGui::EndFrame();
    nav.feed(io, idle, values, true, false, face);
    ImGui::NewFrame();
    ImGui::EndFrame();
}

int main() {
    setenv("TPHD_CONTROLS", "/nonexistent/tphd-overlay-face-nav/controls.json", 1);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(640, 480);
    io.DeltaTime = 1.0f / 60;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
    bool confirm = false, back = false;

    Mapping m = Mapping::defaults();  // by position: the right button is the Wii U's A
    set_current(m, false);
    press(kPadB, confirm, back);
    CHECK(confirm && !back);
    press(kPadA, confirm, back);
    CHECK(!confirm && back);

    apply_face_layout(m, FaceLayout::kLabels);  // by label: the bottom button (Cross) is the Wii U's A
    set_current(m, false);
    press(kPadA, confirm, back);
    CHECK(confirm && !back);
    press(kPadB, confirm, back);
    CHECK(!confirm && back);

    ImGui::DestroyContext();
    if (g_failed) return fprintf(stderr, "overlay_face_nav_test: %d checks failed\n", g_failed), 1;
    puts("overlay_face_nav_test: ok");
    return 0;
}
