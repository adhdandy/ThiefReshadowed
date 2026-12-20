// The Android app (a NativeActivity, no Java code): libthiefreshadowed.so.
//
// There is no Android platform host yet, so the app runs the portable
// self-check (core/self_check.h) on the device: the whole recompiled game is
// linked in and its dispatch table, the guest address space, the instruction
// helpers and the DXT codec are exercised, and the game data packaged with it
// is looked for. The report goes to logcat (tag
// ThiefReshadowed: `adb logcat -s ThiefReshadowed`) and the screen turns green when every
// check passes, red when one fails.

#include <android/asset_manager.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "core/self_check.h"

namespace {

int g_failed = -1;  // -1 until the check has run

void ToLogcat(const char* line) { __android_log_write(ANDROID_LOG_INFO, "ThiefReshadowed", line); }

// The game data split APKs (tools/android/package_data.py) put the game
// folder under assets/game/, lower-cased. Checks it is installed and is the
// build the game was recompiled from (T3Main.exe's PE timestamp).
bool CheckGameData(AAssetManager* assets) {
  AAsset* exe = AAssetManager_open(assets, "game/system/t3main.exe", AASSET_MODE_RANDOM);
  if (!exe) {
    ToLogcat("FAIL: game data (assets/game/system/t3main.exe not installed: "
             "adb install-multiple the ThiefReshadowed-data*.apk files with ThiefReshadowed.apk)");
    return false;
  }
  uint8_t head[1024] = {};
  int got = AAsset_read(exe, head, sizeof head);
  off_t size = AAsset_getLength(exe);
  off_t start = 0, length = 0;
  int fd = AAsset_openFileDescriptor(exe, &start, &length);
  AAsset_close(exe);
  uint32_t pe = 0, stamp = 0;
  if (got >= 0x40) std::memcpy(&pe, head + 0x3C, 4);
  if (pe + 12 <= static_cast<uint32_t>(got)) std::memcpy(&stamp, head + pe + 8, 4);
  char line[160];
  std::snprintf(line, sizeof line, "      T3Main.exe %lld bytes, build %08X, %s", static_cast<long long>(size),
                stamp, fd >= 0 ? "stored (mappable)" : "compressed");
  ToLogcat(line);
  if (fd >= 0) close(fd);
  bool ok = stamp == 0x40C8A4DAu;
  ToLogcat(ok ? "ok  : game data installed" : "FAIL: game data is not the T3Main.exe build 40C8A4DA");
  return ok;
}

void Paint(ANativeWindow* window) {
  if (!window) return;
  ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBX_8888);
  ANativeWindow_Buffer buf;
  if (ANativeWindow_lock(window, &buf, nullptr) != 0) return;
  // RGBX in memory: 0xXXBBGGRR as a little-endian word.
  uint32_t color = g_failed < 0 ? 0xFF202020u : g_failed == 0 ? 0xFF30A030u : 0xFF3030C0u;
  auto* rows = static_cast<uint32_t*>(buf.bits);
  for (int y = 0; y < buf.height; ++y)
    for (int x = 0; x < buf.width; ++x) rows[y * buf.stride + x] = color;
  ANativeWindow_unlockAndPost(window);
}

void OnCommand(android_app* app, int32_t cmd) {
  if (cmd == APP_CMD_INIT_WINDOW || cmd == APP_CMD_WINDOW_REDRAW_NEEDED || cmd == APP_CMD_CONFIG_CHANGED)
    Paint(app->window);
}

}  // namespace

void android_main(android_app* app) {
  app->onAppCmd = OnCommand;
  g_failed = t3r::RunSelfCheck(ToLogcat);
  g_failed += !CheckGameData(app->activity->assetManager);
  Paint(app->window);
  while (!app->destroyRequested) {
    android_poll_source* source = nullptr;
    if (ALooper_pollOnce(-1, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source)
      source->process(app, source);
  }
}
