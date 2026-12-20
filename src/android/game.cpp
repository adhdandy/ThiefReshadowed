// The Android app running the game (a NativeActivity; src/android/java has the cloud saves):
// libthiefreshadowed.so with the 64-bit host (src/hle) over the Win32
// compatibility layer (src/platform/win32).
//
// The game sees its install at C:\T3 (the packaged files, assets under game/)
// and writes under the app's external files folder
// (/sdcard/Android/data/<package>/files): t3r.ini, t3r.log, the saves and the
// game's own settings, reachable with adb. The log also goes to logcat
// (adb logcat -s ThiefReshadowed).
//
// Input: a controller plays as on PC (hle/gamepad.cpp). Touch: in gameplay,
// on-screen controls (touch_controls.cpp); in the menus one finger is the
// mouse pointer and its left button, and dragging with two fingers moves the
// mouse. A keyboard and mouse work as themselves. The back button is Esc.
#include <windows.h>

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include <SDL3/SDL.h>

#include "android/cloud_saves.h"
#include "platform/touch_controls.h"
#include "hle/hle.h"
#include "platform/pad/pad.h"
#include "platform/win32/platform.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int);

namespace {

void Logcat(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  __android_log_write(ANDROID_LOG_INFO, "ThiefReshadowed", buf);
}

std::atomic<bool> g_started{false};
android_app* g_app = nullptr;

void* GameMain(void*) {
  wWinMain(nullptr, nullptr, nullptr, 0);
  Logcat("game: ended");
  ExitProcess(0);
}

// --- full screen --------------------------------------------------------------
// The status and navigation bars are hidden (a swipe from the edge shows them
// for a moment). Android shows them again when the app loses the screen, so
// this runs each time it gets its window or the focus. Views belong to the
// activity's main thread: it runs in the activity's own callbacks, which come
// there, and not in the glue's commands, which come on ours.
void HideSystemBars(ANativeActivity* activity) {
  JNIEnv* env = activity->env;  // the main thread's
  if (env->PushLocalFrame(16) != 0) {
    env->ExceptionClear();
    return;
  }
  // Calls an object's method; null once anything has failed.
  const auto method = [env](jobject o, const char* name, const char* sig) -> jmethodID {
    return o && !env->ExceptionCheck() ? env->GetMethodID(env->GetObjectClass(o), name, sig) : nullptr;
  };
  const auto object = [&](jobject o, const char* name, const char* sig) -> jobject {
    const jmethodID m = method(o, name, sig);
    return m ? env->CallObjectMethod(o, m) : nullptr;
  };
  const jobject window = object(activity->clazz, "getWindow", "()Landroid/view/Window;");
  // Makes the window's view first: there is no insets controller without it.
  const jobject view = object(window, "getDecorView", "()Landroid/view/View;");
  if (activity->sdkVersion >= 30) {
    const jobject controller = object(window, "getInsetsController", "()Landroid/view/WindowInsetsController;");
    if (const jmethodID m = method(controller, "setSystemBarsBehavior", "(I)V"))
      env->CallVoidMethod(controller, m, 2);  // BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    const jclass type = env->ExceptionCheck() ? nullptr : env->FindClass("android/view/WindowInsets$Type");
    const jmethodID bars = type ? env->GetStaticMethodID(type, "systemBars", "()I") : nullptr;
    const jint mask = bars ? env->CallStaticIntMethod(type, bars) : 0;
    if (const jmethodID m = method(controller, "hide", "(I)V")) env->CallVoidMethod(controller, m, mask);
  } else if (const jmethodID m = method(view, "setSystemUiVisibility", "(I)V")) {
    // LAYOUT_STABLE | LAYOUT_HIDE_NAVIGATION | LAYOUT_FULLSCREEN | HIDE_NAVIGATION | FULLSCREEN | IMMERSIVE_STICKY
    env->CallVoidMethod(view, m, 0x1706);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();  // to logcat
    env->ExceptionClear();
    Logcat("the system bars could not be hidden");
  }
  env->PopLocalFrame(nullptr);
}

void (*g_glueFocus)(ANativeActivity*, int) = nullptr;
void (*g_glueWindow)(ANativeActivity*, ANativeWindow*) = nullptr;

void KeepFullScreen(ANativeActivity* activity) {
  g_glueFocus = activity->callbacks->onWindowFocusChanged;
  g_glueWindow = activity->callbacks->onNativeWindowCreated;
  activity->callbacks->onWindowFocusChanged = [](ANativeActivity* a, int focused) {
    if (focused) HideSystemBars(a);
    if (g_glueFocus) g_glueFocus(a, focused);
  };
  activity->callbacks->onNativeWindowCreated = [](ANativeActivity* a, ANativeWindow* w) {
    HideSystemBars(a);
    if (g_glueWindow) g_glueWindow(a, w);
  };
}

// --- Java ------------------------------------------------------------------------
// The calling thread's, attached for good the first time.
JNIEnv* ThreadEnv() {
  thread_local JNIEnv* env = [] {
    JNIEnv* e = nullptr;
    JavaVM* vm = g_app->activity->vm;
    if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK &&
        vm->AttachCurrentThreadAsDaemon(&e, nullptr) != JNI_OK)
      e = nullptr;
    return e;
  }();
  return env;
}

// A method of GameActivity without arguments; they come back at once.
void CallActivity(const char* name) {
  JNIEnv* env = ThreadEnv();
  if (!env) return;
  const jclass type = env->GetObjectClass(g_app->activity->clazz);
  if (const jmethodID m = env->GetMethodID(type, name, "()V")) env->CallVoidMethod(g_app->activity->clazz, m);
  env->DeleteLocalRef(type);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();  // to logcat
    env->ExceptionClear();
  }
}

// --- controller vibration ------------------------------------------------------
// Through the controller's own vibrator (InputDevice.getVibrator), on the
// game's thread. Android gives it one strength: the stronger motor's. The
// touch controls have no vibrator, so the phone itself stays still.
void Rumble(int32_t device, uint16_t low, uint16_t high, uint32_t ms) {
  if (device <= 0 || g_app->activity->sdkVersion < 26) return;
  JNIEnv* env = ThreadEnv();
  if (!env) return;
  if (env->PushLocalFrame(16) != 0) {
    env->ExceptionClear();
    return;
  }
  [&] {
    const jclass inputDevice = env->FindClass("android/view/InputDevice");
    if (!inputDevice) return;
    const jmethodID get = env->GetStaticMethodID(inputDevice, "getDevice", "(I)Landroid/view/InputDevice;");
    const jobject pad = get ? env->CallStaticObjectMethod(inputDevice, get, static_cast<jint>(device)) : nullptr;
    if (!pad || env->ExceptionCheck()) return;
    const jmethodID getVibrator = env->GetMethodID(inputDevice, "getVibrator", "()Landroid/os/Vibrator;");
    const jobject vibrator = getVibrator ? env->CallObjectMethod(pad, getVibrator) : nullptr;
    if (!vibrator || env->ExceptionCheck()) return;
    const jclass type = env->FindClass("android/os/Vibrator");
    const jmethodID has = type ? env->GetMethodID(type, "hasVibrator", "()Z") : nullptr;
    if (!has || !env->CallBooleanMethod(vibrator, has) || env->ExceptionCheck()) return;
    const jint strength = std::max(low, high) >> 8;
    if (!strength || !ms) {
      if (const jmethodID cancel = env->GetMethodID(type, "cancel", "()V")) env->CallVoidMethod(vibrator, cancel);
      return;
    }
    const jclass effects = env->FindClass("android/os/VibrationEffect");
    const jmethodID oneShot =
        effects ? env->GetStaticMethodID(effects, "createOneShot", "(JI)Landroid/os/VibrationEffect;") : nullptr;
    const jobject effect =
        oneShot ? env->CallStaticObjectMethod(effects, oneShot, static_cast<jlong>(ms), strength) : nullptr;
    if (!effect || env->ExceptionCheck()) return;
    if (const jmethodID vibrate = env->GetMethodID(type, "vibrate", "(Landroid/os/VibrationEffect;)V"))
      env->CallVoidMethod(vibrator, vibrate, effect);
  }();
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();  // to logcat
    env->ExceptionClear();
  }
  env->PopLocalFrame(nullptr);
}

// Starts the game once there is a window (its size is the screen's).
void StartGame(android_app* app) {
  if (g_started.exchange(true)) return;
  t3r::pad::g_rumble = &Rumble;
  const char* dir = app->activity->externalDataPath ? app->activity->externalDataPath : app->activity->internalDataPath;
  mkdir(dir, 0770);
  t3r::win32::SetDataDir(dir);
  t3r::win32::SetGameRoot("C:\\T3");
  const int packed = t3r::win32::LoadPackedFiles(app->activity->assetManager);
  Logcat("data folder %s; %d packaged game files", dir, packed);
  if (packed <= 0) Logcat("no game files: install the ThiefReshadowed-data*.apk splits with the app (tools/android/deploy.py)");
  t3r::win32::RegisterDirect3D8();
  t3r::win32::RegisterDirectSound();
  // Before the settings file is made: a restored copy has one.
  const bool restoring = access((std::string(dir) + "/cloud/restore.dat").c_str(), F_OK) == 0;
  const bool restored = t3r::android::StartCloudSaves(
      dir, [](const char* text) { Logcat("%s", text); }, [] { CallActivity("savesCopied"); });
  if (restoring) CallActivity(restored ? "savesRestored" : "savesNotRestored");
#ifdef T3R_CLOUD_SAVES
  t3r::hle::g_cloudSaves = [] { CallActivity("cloudSaves"); };
#endif
  // The settings file, made once (the keys and defaults are the Windows host's).
  const std::string ini = std::string(dir) + "/t3r.ini";
  if (access(ini.c_str(), F_OK) != 0)
    if (FILE* f = std::fopen(ini.c_str(), "wb")) {
      std::fputs("[Game]\r\nGameDir=C:\\T3\\\r\n", f);
      std::fclose(f);
    }
  t3r::win32::SetCommandLine(L"ThiefReshadowed");
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 8u << 20);
  pthread_t thread;
  pthread_create(&thread, &attr, &GameMain, nullptr);
  pthread_attr_destroy(&attr);
}

void SetWindow(ANativeWindow* window) {
  if (window) {
    const int w = ANativeWindow_getWidth(window), h = ANativeWindow_getHeight(window);
    t3r::win32::SetScreenSize(w, h);
    t3r::touch::SetTouchScreen(w, h);
    Logcat("window %dx%d", w, h);
  }
  t3r::win32::SetNativeWindow(window);
}

void OnCommand(android_app* app, int32_t cmd) {
  switch (cmd) {
    case APP_CMD_INIT_WINDOW:
      SetWindow(app->window);
      StartGame(app);
      break;
    case APP_CMD_TERM_WINDOW:
      SetWindow(nullptr);
      break;
    case APP_CMD_WINDOW_RESIZED:
    case APP_CMD_CONFIG_CHANGED:
    case APP_CMD_CONTENT_RECT_CHANGED:
      if (app->window) SetWindow(app->window);
      break;
    case APP_CMD_GAINED_FOCUS:
      t3r::win32::PostActivate(true);
      break;
    case APP_CMD_LOST_FOCUS:
      t3r::touch::TouchControlsRelease();
      t3r::win32::PostActivate(false);
      t3r::android::CloudSavesSoon();
      break;
    case APP_CMD_DESTROY:
      Logcat("app destroyed");
      break;
    default:
      break;
  }
}

// --- keys ----------------------------------------------------------------------------------------
int VirtualKey(int32_t code) {
  if (code >= AKEYCODE_A && code <= AKEYCODE_Z) return 'A' + (code - AKEYCODE_A);
  if (code >= AKEYCODE_0 && code <= AKEYCODE_9) return '0' + (code - AKEYCODE_0);
  if (code >= AKEYCODE_F1 && code <= AKEYCODE_F12) return VK_F1 + (code - AKEYCODE_F1);
  if (code >= AKEYCODE_NUMPAD_0 && code <= AKEYCODE_NUMPAD_9) return VK_NUMPAD0 + (code - AKEYCODE_NUMPAD_0);
  switch (code) {
    case AKEYCODE_BACK:
    case AKEYCODE_ESCAPE: return VK_ESCAPE;
    case AKEYCODE_ENTER:
    case AKEYCODE_NUMPAD_ENTER: return VK_RETURN;
    case AKEYCODE_SPACE: return VK_SPACE;
    case AKEYCODE_TAB: return VK_TAB;
    case AKEYCODE_DEL: return VK_BACK;
    case AKEYCODE_FORWARD_DEL: return VK_DELETE;
    case AKEYCODE_SHIFT_LEFT: return VK_LSHIFT;
    case AKEYCODE_SHIFT_RIGHT: return VK_RSHIFT;
    case AKEYCODE_CTRL_LEFT: return VK_LCONTROL;
    case AKEYCODE_CTRL_RIGHT: return VK_RCONTROL;
    case AKEYCODE_ALT_LEFT: return VK_LMENU;
    case AKEYCODE_ALT_RIGHT: return VK_RMENU;
    case AKEYCODE_DPAD_UP: return VK_UP;
    case AKEYCODE_DPAD_DOWN: return VK_DOWN;
    case AKEYCODE_DPAD_LEFT: return VK_LEFT;
    case AKEYCODE_DPAD_RIGHT: return VK_RIGHT;
    case AKEYCODE_MOVE_HOME: return VK_HOME;
    case AKEYCODE_MOVE_END: return VK_END;
    case AKEYCODE_PAGE_UP: return VK_PRIOR;
    case AKEYCODE_PAGE_DOWN: return VK_NEXT;
    case AKEYCODE_INSERT: return VK_INSERT;
    case AKEYCODE_CAPS_LOCK: return VK_CAPITAL;
    case AKEYCODE_MINUS: return VK_OEM_MINUS;
    case AKEYCODE_EQUALS: return VK_OEM_PLUS;
    case AKEYCODE_LEFT_BRACKET: return VK_OEM_4;
    case AKEYCODE_RIGHT_BRACKET: return VK_OEM_6;
    case AKEYCODE_BACKSLASH: return VK_OEM_5;
    case AKEYCODE_SEMICOLON: return VK_OEM_1;
    case AKEYCODE_APOSTROPHE: return VK_OEM_7;
    case AKEYCODE_COMMA: return VK_OEM_COMMA;
    case AKEYCODE_PERIOD: return VK_OEM_PERIOD;
    case AKEYCODE_SLASH: return VK_OEM_2;
    case AKEYCODE_GRAVE: return VK_OEM_3;
    default: return 0;
  }
}

// A controller button as SDL's (-1: not one).
int PadButton(int32_t code) {
  switch (code) {
    case AKEYCODE_BUTTON_A: return SDL_GAMEPAD_BUTTON_SOUTH;
    case AKEYCODE_BUTTON_B: return SDL_GAMEPAD_BUTTON_EAST;
    case AKEYCODE_BUTTON_X: return SDL_GAMEPAD_BUTTON_WEST;
    case AKEYCODE_BUTTON_Y: return SDL_GAMEPAD_BUTTON_NORTH;
    case AKEYCODE_BUTTON_L1: return SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
    case AKEYCODE_BUTTON_R1: return SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    case AKEYCODE_BUTTON_THUMBL: return SDL_GAMEPAD_BUTTON_LEFT_STICK;
    case AKEYCODE_BUTTON_THUMBR: return SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    case AKEYCODE_BUTTON_START: return SDL_GAMEPAD_BUTTON_START;
    case AKEYCODE_BUTTON_SELECT: return SDL_GAMEPAD_BUTTON_BACK;
    case AKEYCODE_BUTTON_MODE: return SDL_GAMEPAD_BUTTON_GUIDE;
    default: return -1;
  }
}

bool IsPad(const AInputEvent* e) {
  const int32_t source = AInputEvent_getSource(e);
  return (source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
         (source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK;
}

void PadSeen(int32_t device) {
  t3r::touch::RealControllerUsed();
  t3r::pad::Connected(device, "Android controller");
}

int32_t OnKey(const AInputEvent* e) {
  const int32_t code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
  if (action != AKEY_EVENT_ACTION_DOWN && action != AKEY_EVENT_ACTION_UP) return 0;
  const bool down = action == AKEY_EVENT_ACTION_DOWN;
  const int button = PadButton(code);
  if (button >= 0 || (IsPad(e) && code >= AKEYCODE_DPAD_UP && code <= AKEYCODE_DPAD_RIGHT)) {
    const int32_t device = AInputEvent_getDeviceId(e);
    PadSeen(device);
    int b = button;
    if (b < 0) {
      static const int kDpad[4] = {SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN,
                                   SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
      b = kDpad[code - AKEYCODE_DPAD_UP];
    }
    t3r::pad::SetButton(device, b, down);
    return 1;
  }
  const int vk = VirtualKey(code);
  if (!vk) return 0;
  t3r::win32::PostKey(vk, down);  // repeats as Windows sends them
  if (down) {
    // The typed character, for text entry (save names).
    const int32_t meta = AKeyEvent_getMetaState(e);
    unsigned ch = 0;
    if (vk >= 'A' && vk <= 'Z') ch = (meta & AMETA_SHIFT_ON) ? vk : vk + 32;
    else if (vk >= '0' && vk <= '9' && !(meta & AMETA_SHIFT_ON)) ch = vk;
    else if (vk == VK_SPACE) ch = ' ';
    if (ch) t3r::win32::PostChar(ch);
  }
  return 1;
}

// --- motion ----------------------------------------------------------------------------------------
int16_t Stick(float v) { return static_cast<int16_t>(std::lround(std::fmax(-1.f, std::fmin(1.f, v)) * 32767.f)); }

// A finger's press reaches the game a little after the pointer has moved
// under it, and stays down for a few frames: the menus move their focus to
// the item under the mouse once a frame and only then take a click, and the
// game reads the button once a frame, so a quick tap would otherwise click
// whatever had the focus before, or nothing.
using Clock = std::chrono::steady_clock;
constexpr auto kPressDelay = std::chrono::milliseconds(50);
constexpr auto kMinHold = std::chrono::milliseconds(80);

struct Touch {
  int fingers = 0;
  float lastX = 0, lastY = 0;  // the two-finger drag's midpoint
  bool button = false;         // the press is due or has been sent
  bool pressSent = false;
  bool releaseDue = false;     // the finger is up; release once held long enough
  Clock::time_point pressAt;
  bool skip = false;           // the finger is held to skip a movie
} g_touch;

// Sends the press and release when they are due; the time until the next one,
// in ms, or -1 when there is none.
int PumpTouch() {
  if (!g_touch.button) return -1;
  const auto now = Clock::now();
  if (!g_touch.pressSent) {
    if (now < g_touch.pressAt)
      return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(g_touch.pressAt - now).count());
    t3r::win32::PostMouseButton(0, true);
    g_touch.pressSent = true;
  }
  if (!g_touch.releaseDue) return -1;
  const auto releaseAt = g_touch.pressAt + kMinHold;
  if (now < releaseAt) return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(releaseAt - now).count());
  t3r::win32::PostMouseButton(0, false);
  g_touch.button = g_touch.pressSent = g_touch.releaseDue = false;
  return -1;
}

// Lets go of the button now (or never presses it), for a second finger.
void CancelTouchButton() {
  if (g_touch.pressSent) t3r::win32::PostMouseButton(0, false);
  g_touch.button = g_touch.pressSent = g_touch.releaseDue = false;
}

int32_t OnMotion(const AInputEvent* e) {
  const int32_t source = AInputEvent_getSource(e);
  const int32_t action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
  if (IsPad(e) && action == AMOTION_EVENT_ACTION_MOVE) {
    const int32_t device = AInputEvent_getDeviceId(e);
    PadSeen(device);
    const auto axis = [&](int32_t a) { return AMotionEvent_getAxisValue(e, a, 0); };
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_LEFTX, Stick(axis(AMOTION_EVENT_AXIS_X)));
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_LEFTY, Stick(axis(AMOTION_EVENT_AXIS_Y)));
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_RIGHTX, Stick(axis(AMOTION_EVENT_AXIS_Z)));
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_RIGHTY, Stick(axis(AMOTION_EVENT_AXIS_RZ)));
    const float lt = std::fmax(axis(AMOTION_EVENT_AXIS_LTRIGGER), axis(AMOTION_EVENT_AXIS_BRAKE));
    const float rt = std::fmax(axis(AMOTION_EVENT_AXIS_RTRIGGER), axis(AMOTION_EVENT_AXIS_GAS));
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, Stick(lt));
    t3r::pad::SetAxis(device, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, Stick(rt));
    // A d-pad reported as a hat.
    const float hx = axis(AMOTION_EVENT_AXIS_HAT_X), hy = axis(AMOTION_EVENT_AXIS_HAT_Y);
    t3r::pad::SetButton(device, SDL_GAMEPAD_BUTTON_DPAD_LEFT, hx < -0.5f);
    t3r::pad::SetButton(device, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, hx > 0.5f);
    t3r::pad::SetButton(device, SDL_GAMEPAD_BUTTON_DPAD_UP, hy < -0.5f);
    t3r::pad::SetButton(device, SDL_GAMEPAD_BUTTON_DPAD_DOWN, hy > 0.5f);
    return 1;
  }
  const float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
  if ((source & AINPUT_SOURCE_MOUSE) == AINPUT_SOURCE_MOUSE) {
    t3r::win32::PostPointer(static_cast<int>(x), static_cast<int>(y));
    const float rx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RELATIVE_X, 0);
    const float ry = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RELATIVE_Y, 0);
    if (rx || ry) t3r::win32::PostMouseMotion(static_cast<int>(rx), static_cast<int>(ry));
    if (action == AMOTION_EVENT_ACTION_SCROLL) {
      const float v = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
      if (v) t3r::win32::PostWheel(static_cast<int>(v * WHEEL_DELTA));
    }
    static int32_t lastButtons = 0;
    const int32_t buttons = AMotionEvent_getButtonState(e);
    static const int32_t kBits[3] = {AMOTION_EVENT_BUTTON_PRIMARY, AMOTION_EVENT_BUTTON_SECONDARY,
                                     AMOTION_EVENT_BUTTON_TERTIARY};
    for (int b = 0; b < 3; ++b)
      if ((buttons ^ lastButtons) & kBits[b]) t3r::win32::PostMouseButton(b, buttons & kBits[b]);
    lastButtons = buttons;
    return 1;
  }
  if ((source & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) {
    const size_t n = AMotionEvent_getPointerCount(e);
    const size_t index = (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                         AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    const int32_t id = AMotionEvent_getPointerId(e, index);
    // Fingers lifted go to the controls whatever the mode (they let go of
    // what those fingers held).
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_POINTER_UP) t3r::touch::TouchControlUp(id);
    if (action == AMOTION_EVENT_ACTION_CANCEL) t3r::touch::TouchControlsRelease();
    if (t3r::touch::TouchControlsActive()) {
      if (g_touch.button || g_touch.fingers) {  // a finger from the menus: let go of the mouse
        CancelTouchButton();
        g_touch.fingers = 0;
      }
      switch (action) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
          t3r::touch::TouchControlDown(id, AMotionEvent_getX(e, index), AMotionEvent_getY(e, index));
          break;
        case AMOTION_EVENT_ACTION_MOVE:
          for (size_t i = 0; i < n; ++i)
            t3r::touch::TouchControlMove(AMotionEvent_getPointerId(e, i), AMotionEvent_getX(e, i), AMotionEvent_getY(e, i));
          break;
        default:
          break;
      }
      return 1;
    }
    float mx = 0, my = 0;
    for (size_t i = 0; i < n; ++i) mx += AMotionEvent_getX(e, i), my += AMotionEvent_getY(e, i);
    mx /= static_cast<float>(n), my /= static_cast<float>(n);
    switch (action) {
      case AMOTION_EVENT_ACTION_DOWN:
        CancelTouchButton();
        g_touch.fingers = 1;
        // Movies take no clicks: held, a finger skips one (touch_controls.cpp).
        if (t3r::touch::SkipHoldDown()) {
          g_touch.skip = true;
          break;
        }
        t3r::win32::PostPointer(static_cast<int>(x), static_cast<int>(y));
        g_touch.button = true;
        g_touch.pressAt = Clock::now() + kPressDelay;
        break;
      case AMOTION_EVENT_ACTION_POINTER_DOWN:
        // A second finger: looking, not clicking.
        CancelTouchButton();
        g_touch.fingers = static_cast<int>(n);
        g_touch.lastX = mx, g_touch.lastY = my;
        break;
      case AMOTION_EVENT_ACTION_MOVE:
        if (g_touch.fingers >= 2) {
          t3r::win32::PostMouseMotion(static_cast<int>(mx - g_touch.lastX), static_cast<int>(my - g_touch.lastY));
          g_touch.lastX = mx, g_touch.lastY = my;
        } else {
          t3r::win32::PostPointer(static_cast<int>(x), static_cast<int>(y));
        }
        break;
      case AMOTION_EVENT_ACTION_POINTER_UP:
        g_touch.fingers = static_cast<int>(n) - 1;
        break;
      case AMOTION_EVENT_ACTION_UP:
      case AMOTION_EVENT_ACTION_CANCEL:
        g_touch.fingers = 0;
        if (g_touch.skip) t3r::touch::SkipHoldUp();
        g_touch.skip = false;
        if (g_touch.button) g_touch.releaseDue = true;
        PumpTouch();
        break;
      default:
        break;
    }
    return 1;
  }
  return 0;
}

int32_t OnInput(android_app*, AInputEvent* e) {
  switch (AInputEvent_getType(e)) {
    case AINPUT_EVENT_TYPE_KEY: return OnKey(e);
    case AINPUT_EVENT_TYPE_MOTION: return OnMotion(e);
    default: return 0;
  }
}

}  // namespace

void t3r::win32::OnExitProcess(unsigned code) {
  Logcat("exit %u", code);
  if (g_app) ANativeActivity_finish(g_app->activity);
}

void android_main(android_app* app) {
  g_app = app;
  app->onAppCmd = OnCommand;
  app->onInputEvent = OnInput;
  ANativeActivity_setWindowFlags(app->activity, AWINDOW_FLAG_FULLSCREEN | AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
  KeepFullScreen(app->activity);
  while (!app->destroyRequested) {
    android_poll_source* source = nullptr;
    if (ALooper_pollOnce(PumpTouch(), nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source)
      source->process(app, source);
  }
  // The activity is going: the game goes with it.
  ExitProcess(0);
}
