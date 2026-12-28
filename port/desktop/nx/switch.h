// libnx's names on a PC: the part of it that the frontend, the list of games and the OpenGL renderer use, so that the three are the same
// files as the console's (nx.cpp, over platform.h). What a PC has nothing like fails here, as it can on a console.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result, Handle;

#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
#define R_MODULE(r) ((r) & 0x1FF)
#define R_DESCRIPTION(r) ((r) >> 9 & 0x1FFF)
#define NX_NORETURN __attribute__((noreturn))
#define BITL(n) (1ull << (n))
constexpr Result k_not_on_a_pc = 1;
constexpr Handle CUR_THREAD_HANDLE = 0xFFFF8000, CUR_PROCESS_HANDLE = 0xFFFF8001, INVALID_HANDLE = 0;

// ---- time and threads
u64 armGetSystemTick();  // nanoseconds
inline u64 armGetSystemTickFreq() { return 1000000000; }
inline u64 armTicksToNs(u64 t) { return t; }
inline u64 armNsToTicks(u64 t) { return t; }
void svcSleepThread(s64 ns);
extern "C" u32 svcSetThreadPriority(u32 h, u32 priority);  // (this thread's: under 0x3B, before the others)
inline Result svcSetThreadCoreMask(Handle, int, u64) { return 0; }  // (the system places them)
inline u32 svcGetCurrentProcessorNumber() { return 0; }
enum { InfoType_CoreMask = 0, InfoType_AliasRegionAddress = 2, InfoType_TotalMemorySize = 6, InfoType_UsedMemorySize = 7, InfoType_IdleTickCount = 10,
       InfoType_ThreadTickCount = 25, InfoType_FreeThreadCount = 100 };
Result svcGetInfo(u64 *out, u32 what, Handle, u64);
inline Result svcGetProcessId(u64 *pid, Handle) { return *pid = 1, 0; }
inline Result svcCloseHandle(Handle) { return 0; }
inline Result svcCreateThread(Handle *, void *, void *, void *, int, int) { return k_not_on_a_pc; }
NX_NORETURN void svcExitThread();
NX_NORETURN void svcExitProcess();
struct Thread { void *own; };
Result threadCreate(Thread *, void (*)(void *), void *, void *, size_t, int, int);
Result threadStart(Thread *);
Result threadWaitForExit(Thread *);
Result threadClose(Thread *);
struct Mutex { void *own; };  // (zero is an open one, as libnx's)
struct CondVar { void *own; };
struct Semaphore { void *own; };
void semaphoreInit(Semaphore *, u64 count);
void semaphoreSignal(Semaphore *);
void semaphoreWait(Semaphore *);
void mutexInit(Mutex *);
void mutexLock(Mutex *);
void mutexUnlock(Mutex *);
void condvarInit(CondVar *);
Result condvarWait(CondVar *, Mutex *);
Result condvarWakeAll(CondVar *);

inline Result nvOpen(u32 *, const char *) { return k_not_on_a_pc; }
inline Result nvIoctl(u32, u32, void *) { return k_not_on_a_pc; }

// ---- the program
bool appletMainLoop();  // false: the window was closed
inline Result appletLockExit() { return 0; }
inline Result appletUnlockExit() { return 0; }
enum AppletType { AppletType_None = -2, AppletType_Default = -1, AppletType_Application = 0, AppletType_SystemApplication = 4 };
inline AppletType appletGetAppletType() { return AppletType_Application; }
enum AppletOperationMode { AppletOperationMode_Handheld = 0, AppletOperationMode_Console = 1 };
inline AppletOperationMode appletGetOperationMode() { return AppletOperationMode_Console; }
Result appletGetDefaultDisplayResolution(s32 *w, s32 *h);  // (the window's inside)
Result appletSetMediaPlaybackState(bool on);               // (the PC doesn't go to sleep meanwhile)
inline Result appletReportUserIsActive() { return 0; }
inline Result appletSetRestartMessageEnabled(bool) { return 0; }
enum ApmCpuBoostMode { ApmCpuBoostMode_Normal, ApmCpuBoostMode_FastLoad };
inline Result appletSetCpuBoostMode(ApmCpuBoostMode) { return 0; }
enum AppletHookType { AppletHookType_OnFocusState, AppletHookType_OnOperationMode, AppletHookType_OnPerformanceMode, AppletHookType_OnExitRequest, AppletHookType_OnResume };
struct AppletHookCookie {};
inline void appletHook(AppletHookCookie *, void (*)(AppletHookType, void *), void *) {}
inline void appletUnhook(AppletHookCookie *) {}
inline bool envHasNextLoad() { return false; }
inline Result envSetNextLoad(const char *, const char *) { return k_not_on_a_pc; }

// ---- a picture of the program's own in the window
struct NWindow {};
inline NWindow *nwindowGetDefault() {
    static NWindow w;
    return &w;
}
inline void nwindowReleaseVi2Layer(NWindow *) {}
#define RGBA8_MAXALPHA(r, g, b) ((u32)(u8)(r) | (u32)(u8)(g) << 8 | (u32)(u8)(b) << 16 | 0xFF000000u)
enum { PIXEL_FORMAT_RGBA_8888 = 1 };
struct Framebuffer {
    u32 *pixels;
    u32 w, h;
};
Result framebufferCreate(Framebuffer *, NWindow *, u32 w, u32 h, u32 format, u32 count);
inline Result framebufferMakeLinear(Framebuffer *) { return 0; }
void *framebufferBegin(Framebuffer *, u32 *stride);
void framebufferEnd(Framebuffer *);  // (waits for its turn: 60 a second)
void framebufferClose(Framebuffer *);

// ---- controllers, the keyboard and the mouse
enum : u64 {
    HidNpadButton_A = BITL(0), HidNpadButton_B = BITL(1), HidNpadButton_X = BITL(2), HidNpadButton_Y = BITL(3), HidNpadButton_StickL = BITL(4),
    HidNpadButton_StickR = BITL(5), HidNpadButton_L = BITL(6), HidNpadButton_R = BITL(7), HidNpadButton_ZL = BITL(8), HidNpadButton_ZR = BITL(9),
    HidNpadButton_Plus = BITL(10), HidNpadButton_Minus = BITL(11), HidNpadButton_Left = BITL(12), HidNpadButton_Up = BITL(13),
    HidNpadButton_Right = BITL(14), HidNpadButton_Down = BITL(15), HidNpadButton_StickLLeft = BITL(16), HidNpadButton_StickLUp = BITL(17),
    HidNpadButton_StickLRight = BITL(18), HidNpadButton_StickLDown = BITL(19), HidNpadButton_StickRLeft = BITL(20), HidNpadButton_StickRUp = BITL(21),
    HidNpadButton_StickRRight = BITL(22), HidNpadButton_StickRDown = BITL(23), HidNpadButton_LeftSL = BITL(24), HidNpadButton_LeftSR = BITL(25),
    HidNpadButton_RightSL = BITL(26), HidNpadButton_RightSR = BITL(27),
    HidNpadButton_AnyLeft = HidNpadButton_Left | HidNpadButton_StickLLeft | HidNpadButton_StickRLeft,
    HidNpadButton_AnyUp = HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp,
    HidNpadButton_AnyRight = HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_StickRRight,
    HidNpadButton_AnyDown = HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown,
};
enum : u32 { HidNpadStyleTag_NpadFullKey = 1, HidNpadStyleTag_NpadHandheld = 2, HidNpadStyleTag_NpadJoyDual = 4, HidNpadStyleTag_NpadJoyLeft = 8,
             HidNpadStyleTag_NpadJoyRight = 16, HidNpadStyleSet_NpadStandard = 31 };
enum : u32 { HidNpadAttribute_IsConnected = 1, HidNpadAttribute_IsLeftConnected = 4, HidNpadAttribute_IsRightConnected = 16 };
enum HidNpadIdType { HidNpadIdType_No1 = 0, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_Handheld = 0x20 };
#define JOYSTICK_MAX 0x7FFF
struct HidAnalogStickState { s32 x, y; };  // to 32767 each way, up is more
struct PadState {
    u64 buttons_cur, buttons_old;
    HidAnalogStickState sticks[2];
    int player;  // 0: whatever there is; 1 and 2: that player's, of two at this PC (platform.h); 3: nobody's
};
inline void padConfigureInput(u32, u32) {}
inline void padInitializeAny(PadState *p) { *p = {}; }
inline void padInitializeWithMask(PadState *p, u64 mask) { *p = {}, p->player = mask == 1 ? 1 : mask == 2 ? 2 : 3; }
bool padIsConnected(const PadState *);
void padUpdate(PadState *);
inline u64 padGetButtons(const PadState *p) { return p->buttons_cur; }
inline u64 padGetButtonsDown(const PadState *p) { return p->buttons_cur & ~p->buttons_old; }
inline HidAnalogStickState padGetStickPos(const PadState *p, unsigned i) { return p->sticks[i]; }
inline u32 padGetStyleSet(const PadState *) { return HidNpadStyleTag_NpadFullKey; }
inline u32 padGetAttributes(const PadState *) { return HidNpadAttribute_IsConnected; }
struct PadPointer {
    bool engaged;
    int x, y, delta_x, delta_y;
};
inline Result padPointerInitialize(PadPointer *, int, int) { return k_not_on_a_pc; }
inline void padPointerExit(PadPointer *) {}

struct HidTouchState {
    u64 delta_time;
    u32 attributes, finger_id, x, y, diameter_x, diameter_y, rotation_angle, reserved;
};
struct HidTouchScreenState {
    u64 sampling_number;
    s32 count;
    u32 reserved;
    HidTouchState touches[16];
};
inline void hidInitializeTouchScreen() {}
size_t hidGetTouchScreenStates(HidTouchScreenState *, size_t);  // (the mouse, pressed, in the 1280x720 picture)

struct HidVector { float x, y, z; };
struct HidSixAxisSensorState {
    u64 delta_time, sampling_number;
    HidVector acceleration, angular_velocity, angle;
};
struct HidSevenSixAxisSensorState {
    u64 timestamp0, sampling_number, unk_x10;
    float unk_x18[10];
};
struct HidSixAxisSensorHandle { u32 value; };
inline Result hidGetSixAxisSensorHandles(HidSixAxisSensorHandle *, s32, HidNpadIdType, u32) { return k_not_on_a_pc; }
inline Result hidStartSixAxisSensor(HidSixAxisSensorHandle) { return k_not_on_a_pc; }
inline Result hidStopSixAxisSensor(HidSixAxisSensorHandle) { return k_not_on_a_pc; }
size_t hidGetSixAxisSensorStates(HidSixAxisSensorHandle, HidSixAxisSensorState *, size_t);  // lying flat, or stood up by a key
inline Result hidInitializeSevenSixAxisSensor() { return k_not_on_a_pc; }
inline Result hidStartSevenSixAxisSensor() { return k_not_on_a_pc; }
inline Result hidStopSevenSixAxisSensor() { return k_not_on_a_pc; }
inline Result hidFinalizeSevenSixAxisSensor() { return k_not_on_a_pc; }
inline Result hidGetSevenSixAxisSensorStates(HidSevenSixAxisSensorState *, size_t, size_t *) { return k_not_on_a_pc; }

// ---- sound
struct AudioOutBuffer {
    AudioOutBuffer *next;
    void *buffer;
    u64 buffer_size, data_size, data_offset;
};
Result audoutInitialize();
void audoutExit();
Result audoutStartAudioOut();
Result audoutStopAudioOut();
inline u32 audoutGetSampleRate() { return 48000; }
Result audoutAppendAudioOutBuffer(AudioOutBuffer *);
Result audoutWaitPlayFinish(AudioOutBuffer **, u32 *count, u64 timeout);

// ---- the keyboard for a game's text
enum SwkbdType { SwkbdType_Normal, SwkbdType_NumPad };
struct SwkbdConfig {
    char initial[512], guide[256], ok[32];
    u32 most;
    bool numbers, password;
};
Result swkbdCreate(SwkbdConfig *, s32);
inline void swkbdClose(SwkbdConfig *) {}
inline void swkbdConfigMakePresetDefault(SwkbdConfig *) {}
inline void swkbdConfigMakePresetPassword(SwkbdConfig *c) { c->password = true; }
inline void swkbdConfigSetType(SwkbdConfig *c, SwkbdType t) { c->numbers = t == SwkbdType_NumPad; }
void swkbdConfigSetInitialText(SwkbdConfig *, const char *);
void swkbdConfigSetGuideText(SwkbdConfig *, const char *);
inline void swkbdConfigSetHeaderText(SwkbdConfig *c, const char *s) { swkbdConfigSetGuideText(c, s); }
inline void swkbdConfigSetReturnButtonFlag(SwkbdConfig *, u16) {}
inline void swkbdConfigSetStringLenMin(SwkbdConfig *, u32) {}
void swkbdConfigSetOkButtonText(SwkbdConfig *, const char *);
inline void swkbdConfigSetStringLenMax(SwkbdConfig *c, u32 n) { c->most = n; }
Result swkbdShow(SwkbdConfig *, char *out, size_t size);

// ---- the system's settings
enum SetLanguage { SetLanguage_JA, SetLanguage_ENUS, SetLanguage_FR, SetLanguage_DE, SetLanguage_IT, SetLanguage_ES, SetLanguage_ZHCN, SetLanguage_KO,
                   SetLanguage_NL, SetLanguage_PT, SetLanguage_RU, SetLanguage_ZHTW, SetLanguage_ENGB, SetLanguage_FRCA, SetLanguage_ES419,
                   SetLanguage_ZHHANS, SetLanguage_ZHHANT, SetLanguage_PTBR, SetLanguage_Total };
inline Result setInitialize() { return 0; }
inline void setExit() {}
Result setGetSystemLanguage(u64 *code);
inline Result setMakeLanguage(u64 code, SetLanguage *l) { return *l = (SetLanguage)code, 0; }
inline Result psmInitialize() { return 0; }
inline void psmExit() {}
Result psmGetBatteryChargePercentage(u32 *);
enum TsLocation { TsLocation_Internal, TsLocation_External };
struct TsSession {};
inline Result tsInitialize() { return k_not_on_a_pc; }
inline void tsExit() {}
inline Result tsGetTemperature(TsLocation, s32 *) { return k_not_on_a_pc; }
enum TimeType { TimeType_UserSystemClock };
struct TimeCalendarTime { u16 year; u8 month, day, hour, minute, second, pad; };
struct TimeCalendarAdditionalInfo { u32 wday, yday; char name[8]; u32 dst; s32 offset; };
Result timeGetCurrentTime(TimeType, u64 *);
Result timeToCalendarTimeWithMyRule(u64, TimeCalendarTime *, TimeCalendarAdditionalInfo *);
struct TimeSteadyClockTimePoint { s64 time_point; u8 source[16]; };
inline Result timeGetStandardSteadyClockTimePoint(TimeSteadyClockTimePoint *p) { return p->time_point = (s64)(armGetSystemTick() / 1000000000), 0; }
enum { PdmPlayEventType_PowerStateChange = 2 };
struct PdmPlayEvent {
    u8 play_event_type;
    struct { struct { u8 value; } power_state_change; } event_data;
};
inline Result pdmqryInitialize() { return k_not_on_a_pc; }
inline void pdmqryExit() {}
inline Result pdmqryGetAvailablePlayEventRange(s32 *, s32 *, s32 *) { return k_not_on_a_pc; }
inline Result pdmqryQueryPlayEvent(s32, PdmPlayEvent *, s32, s32 *) { return k_not_on_a_pc; }

// the console's Miis: none here
struct Uuid { u8 uuid[16]; };
struct MiiCreateId { Uuid uuid; };
struct MiiCharInfo {
    MiiCreateId create_id;
    u16 mii_name[11];
    u8 unk_x26, mii_color, mii_sex, mii_height, mii_width, unk_x2b[2], mii_face_shape, mii_face_color, mii_wrinkles_style, mii_makeup_style, mii_hair_style,
        mii_hair_color, mii_has_hair_flipped, mii_eye_style, mii_eye_color, mii_eye_size, mii_eye_thickness, mii_eye_angle, mii_eye_pos_x, mii_eye_pos_y,
        mii_eyebrow_style, mii_eyebrow_color, mii_eyebrow_size, mii_eyebrow_thickness, mii_eyebrow_angle, mii_eyebrow_pos_x, mii_eyebrow_pos_y,
        mii_nose_style, mii_nose_size, mii_nose_pos, mii_mouth_style, mii_mouth_color, mii_mouth_size, mii_mouth_thickness, mii_mouth_pos,
        mii_facial_hair_color, mii_beard_style, mii_mustache_style, mii_mustache_size, mii_mustache_pos, mii_glasses_style, mii_glasses_color,
        mii_glasses_size, mii_glasses_pos, mii_has_mole, mii_mole_size, mii_mole_pos_x, mii_mole_pos_y, unk_x57;
};
struct MiiDatabase {};
enum MiiServiceType { MiiServiceType_User };
enum MiiSpecialKeyCode { MiiSpecialKeyCode_Normal };
enum MiiSourceFlag { MiiSourceFlag_Database = 1, MiiSourceFlag_Default = 2 };
inline Result miiInitialize(MiiServiceType) { return k_not_on_a_pc; }
inline void miiExit() {}
inline Result miiOpenDatabase(MiiDatabase *, MiiSpecialKeyCode) { return k_not_on_a_pc; }
inline void miiDatabaseClose(MiiDatabase *) {}
inline Result miiDatabaseGet1(MiiDatabase *, MiiSourceFlag, MiiCharInfo *, s32, s32 *) { return k_not_on_a_pc; }

// the console's text screen: not used here (frontend_switch.cpp's early_error shows a message of the system's)
struct PrintConsole {};
inline PrintConsole *consoleInit(PrintConsole *c) { return c; }
inline void consoleExit(PrintConsole *) {}
inline void consoleUpdate(PrintConsole *) {}
struct ErrorApplicationConfig { const char *what, *text; };
inline Result errorApplicationCreate(ErrorApplicationConfig *c, const char *what, const char *text) { return *c = {what, text}, 0; }
void errorApplicationShow(ErrorApplicationConfig *);
