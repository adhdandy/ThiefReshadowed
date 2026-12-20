// The host interface, unimplemented: what a new platform host has to supply.
//
// Builds for targets without a host (ARM, x86, non-Windows) link the
// recompiled game and the portable core against this file, so the game code
// is compiled and linked for them. A port replaces this file, function by
// function. The 64-bit Windows implementations are in src/hle; each one says
// what the game expects of it.

#include <cstdio>
#include <cstdlib>

#include "common/log.h"
#include "core/guest.h"
#include "render/device.h"

namespace {
[[noreturn]] void Unported(const char* what) {
  T3R_LOG("not ported to this platform: %s", what);
  std::fprintf(stderr, "ThiefReshadowed: not ported to this platform: %s\n", what);
  std::abort();
}
}  // namespace

namespace t3r::rt {
// Imports (kernel32, user32, gdi32, d3d8, dsound, dinput8, winmm, ...) and
// methods of host COM objects.
#ifndef T3R_HLE  // the 64-bit host has its own (src/hle)
void NativeCall(Ctx*, uint32_t) { Unported("native call (Win32 / D3D8 / DirectSound imports)"); }
#endif
}  // namespace t3r::rt

extern "C" {

#ifndef T3R_HLE
void t3r_fatal(Ctx* c, uint32_t va, const char* what, const char* detail) {
  T3R_LOG("FATAL: %s at %08X%s%s (esp %08X)", what, va, detail ? ": " : "", detail ? detail : "", c ? c->esp : 0);
  std::fprintf(stderr, "ThiefReshadowed: %s at %08X%s%s\n", what, va, detail ? ": " : "", detail ? detail : "");
  t3r::log::Close();
  std::abort();
}
void t3r_trace(Ctx* c, uint32_t va) { T3R_LOG("trace %08X eax=%08X esp=%08X", va, c->eax, c->esp); }


// Input: front-end mouse cursor (src/hle/hooks.cpp, user32.cpp).
void t3r_menu_cursor_axis(Ctx*, uint32_t, uint32_t, int) { Unported("t3r_menu_cursor_axis"); }
// Startup movies (src/hle/bink.cpp).
int t3r_show_intro_movies(int, int) { Unported("t3r_show_intro_movies"); }
// Mods (src/hle/mods.cpp).
void t3r_ibt_directory(uint32_t, uint32_t) { Unported("t3r_ibt_directory"); }
void t3r_ovr_has_default_ini(Ctx*) { Unported("t3r_ovr_has_default_ini"); }
// The 3D scene's parts (src/hle/d3d8.cpp).
void t3r_scene_begin(uint32_t, uint32_t) { Unported("t3r_scene_begin"); }
void t3r_scene_end(uint32_t) { Unported("t3r_scene_end"); }
void t3r_shadow_light_begin(uint32_t) { Unported("t3r_shadow_light_begin"); }
void t3r_shadow_light_end(void) { Unported("t3r_shadow_light_end"); }
// The options screen's A/V page (src/hle/options.cpp).
void t3r_options_rows(uint32_t) { Unported("t3r_options_rows"); }
void t3r_options_shown(void) { Unported("t3r_options_shown"); }
uint32_t t3r_option_get(uint32_t, uint32_t) { Unported("t3r_option_get"); }
int t3r_option_set(uint32_t, uint32_t, uint32_t) { Unported("t3r_option_set"); }
int t3r_option_default(uint32_t, uint32_t*) { Unported("t3r_option_default"); }
uint32_t t3r_option_name(uint32_t) { Unported("t3r_option_name"); }
void t3r_option_label(uint32_t, uint32_t) { Unported("t3r_option_label"); }
void t3r_option_resolution(uint32_t, uint32_t) { Unported("t3r_option_resolution"); }
void t3r_options_commit(void) { Unported("t3r_options_commit"); }
int t3r_options_reset_wanted(void) { Unported("t3r_options_reset_wanted"); }
uint32_t t3r_options_target(int) { Unported("t3r_options_target"); }
// The player camera's field of view (src/hle/camera.cpp).
double t3r_camera_fov(uint32_t, double, float, uint32_t) { Unported("t3r_camera_fov"); }
uint32_t t3r_camera_game_fov(uint32_t) { Unported("t3r_camera_game_fov"); }
void t3r_camera_scripted(uint32_t) { Unported("t3r_camera_scripted"); }
// The front end's layout and the pause screen's Options tab (src/hle/menus.cpp).
int t3r_ui_config(uint32_t) { return 0; }
void t3r_pause_file(uint32_t, uint32_t, uint32_t) {}
void t3r_pause_build(uint32_t) {}
int t3r_pause_extra(uint32_t) { return 0; }
void t3r_save_build(uint32_t, uint32_t, uint32_t) {}
void t3r_save_show(uint32_t, uint32_t) {}
void t3r_save_reset(uint32_t) {}
uint32_t t3r_save_button(uint32_t, uint32_t) { return 0; }
void t3r_save_update(uint32_t) {}
void t3r_pause_pairs(uint32_t, uint32_t) {}
void t3r_pause_states(uint32_t) {}
void t3r_popup_begin(uint32_t, uint32_t) {}
void t3r_popup_records(uint32_t, uint32_t) {}
uint32_t t3r_popup_rows(uint32_t, uint32_t count) { return count < 1 ? count : 1; }
void t3r_popup_label(uint32_t, uint32_t) {}
// In-process level travel and restart (src/hle/hooks.cpp, thread.cpp).
void t3r_travel_request(void) { Unported("t3r_travel_request"); }
void t3r_travel_tick(Ctx*) { Unported("t3r_travel_tick"); }
int t3r_restart_begin(void) { Unported("t3r_restart_begin"); }
int t3r_restart_pending(void) { Unported("t3r_restart_pending"); }
// Renderer resource lifetime (src/hle/hooks.cpp, d3d8.cpp).
void t3r_resource_freed(uint32_t) { Unported("t3r_resource_freed"); }
int t3r_resource_dead(uint32_t) { Unported("t3r_resource_dead"); }
void t3r_resource_created(uint32_t) { Unported("t3r_resource_created"); }
void t3r_static_mesh_no_material(uint32_t) { Unported("t3r_static_mesh_no_material"); }
void t3r_section_name_early(Ctx*) { Unported("t3r_section_name_early"); }
void t3r_section_name_replay(Ctx*) { Unported("t3r_section_name_replay"); }
// Level loading (src/hle/hooks.cpp).
int t3r_fast_load_surface(Ctx*) { Unported("t3r_fast_load_surface"); }
int t3r_loading_redraw_due(void) { Unported("t3r_loading_redraw_due"); }
#endif  // T3R_HLE: src/hle has these

}  // extern "C"

// The renderer's device (src/hle/d3d8.cpp).
#ifndef T3R_HLE
namespace t3r::render {
void UseDevice(uint32_t) { Unported("render::UseDevice"); }
uint32_t TestCooperativeLevel() { Unported("render::TestCooperativeLevel"); }
uint32_t BeginScene() { Unported("render::BeginScene"); }
uint32_t EndScene() { Unported("render::EndScene"); }
uint32_t Present(const void*, const void*, uint32_t, const void*) { Unported("render::Present"); }
uint32_t SetVertexShader(uint32_t) { Unported("render::SetVertexShader"); }
uint32_t SetPixelShader(uint32_t) { Unported("render::SetPixelShader"); }
uint32_t SetIndices(uint32_t, uint32_t) { Unported("render::SetIndices"); }
uint32_t SetStreamSource(uint32_t, uint32_t, uint32_t) { Unported("render::SetStreamSource"); }
uint32_t SetVertexShaderConstants(uint32_t, const void*, uint32_t) { Unported("render::SetVertexShaderConstants"); }
uint32_t SetPixelShaderConstants(uint32_t, const void*, uint32_t) { Unported("render::SetPixelShaderConstants"); }
uint32_t SetRenderState(uint32_t, uint32_t) { Unported("render::SetRenderState"); }
uint32_t GetRenderState(uint32_t) { Unported("render::GetRenderState"); }
uint32_t SetTexture(uint32_t, uint32_t) { Unported("render::SetTexture"); }
uint32_t SetTextureStageState(uint32_t, uint32_t, uint32_t) { Unported("render::SetTextureStageState"); }
uint32_t SetTransform(uint32_t, const void*) { Unported("render::SetTransform"); }
uint32_t GetTransform(uint32_t, void*) { Unported("render::GetTransform"); }
uint32_t SetMaterial(const void*) { Unported("render::SetMaterial"); }
uint32_t SetRenderTarget(uint32_t, uint32_t) { Unported("render::SetRenderTarget"); }
uint32_t SetViewport(const void*) { Unported("render::SetViewport"); }
uint32_t GetViewport(void*) { Unported("render::GetViewport"); }
void GetViewport(uint32_t*, uint32_t*, uint32_t*, uint32_t*) { Unported("render::GetViewport"); }
uint32_t DrawIndexed(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { Unported("render::DrawIndexed"); }
uint32_t Draw(uint32_t, uint32_t, uint32_t) { Unported("render::Draw"); }
uint32_t DrawUP(uint32_t, uint32_t, const void*, uint32_t) { Unported("render::DrawUP"); }
uint32_t Clear(uint32_t, uint32_t, float, uint32_t) { Unported("render::Clear"); }
uint32_t Clear(uint32_t, const void*, uint32_t, uint32_t, float, uint32_t) { Unported("render::Clear"); }
uint32_t AddRef(uint32_t) { Unported("render::AddRef"); }
uint32_t Release(uint32_t) { Unported("render::Release"); }
uint32_t CreateVertexBuffer(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t*) { Unported("render::CreateVertexBuffer"); }
uint32_t CreateIndexBuffer(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t*) { Unported("render::CreateIndexBuffer"); }
uint32_t LockBuffer(uint32_t, uint32_t, uint32_t, uint32_t*, uint32_t) { Unported("render::LockBuffer"); }
uint32_t UnlockBuffer(uint32_t) { Unported("render::UnlockBuffer"); }
uint32_t GetTextureLevelDesc(uint32_t, uint32_t, void*) { Unported("render::GetTextureLevelDesc"); }
uint32_t GetTextureSurface(uint32_t, uint32_t, uint32_t*) { Unported("render::GetTextureSurface"); }
uint32_t GetSurfaceDesc(uint32_t, void*) { Unported("render::GetSurfaceDesc"); }
}  // namespace t3r::render
#endif
