// Gamepad Background Input: an OBS plugin that keeps controller overlays in
// browser sources live while OBS isn't the focused window.
//
// OBS's built-in Chromium reads controllers through Windows.Gaming.Input,
// and Windows only gives that input to the focused app. This plugin catches
// Chromium's IGamepad::GetCurrentReading call and, while OBS is in the
// background, fills the reading from XInput, which has no focus rule. While
// OBS is focused, Windows' own reading passes through untouched.
//
// It runs only inside OBS and only reads the controller: no virtual
// controller, nothing sent to games, rumble untouched. libobs isn't linked;
// the few OBS functions used are looked up at run time.
//
// MIT licensed, see LICENSE at the repository root.

#include <windows.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>
#include <xinput.h>

#include <atomic>
#include <cstdint>

#define PLUGIN_NAME "gamepad-background-input"
#define PLUGIN_NAME_W L"gamepad-background-input"
#define PLUGIN_VERSION "1.0.0"

// ---------------------------------------------------------------- OBS glue

using blog_t = void (*)(int, const char*, ...);
static blog_t g_blog;
enum { kLogWarning = 200, kLogInfo = 300 };
#define LOG(level, fmt, ...) \
    do { if (g_blog) g_blog(level, "[" PLUGIN_NAME "] " fmt __VA_OPT__(,) __VA_ARGS__); } while (0)

static void* g_obsModule;

extern "C" {
__declspec(dllexport) void obs_module_set_pointer(void* module) {
    g_obsModule = module;
}
__declspec(dllexport) void* obs_current_module(void) {
    return g_obsModule;
}
// Report the running libobs's own version, so any OBS version loads this.
__declspec(dllexport) uint32_t obs_module_ver(void) {
    using get_version_t = uint32_t (*)(void);
    HMODULE obs = GetModuleHandleW(L"obs.dll");
    auto get_version = obs ? (get_version_t)GetProcAddress(obs, "obs_get_version") : nullptr;
    return get_version ? get_version() : (30u << 24);
}
__declspec(dllexport) const char* obs_module_name(void) {
    return "Gamepad Background Input";
}
__declspec(dllexport) const char* obs_module_description(void) {
    return "Keeps controller overlays in browser sources live while OBS isn't the focused window.";
}
__declspec(dllexport) bool obs_module_load(void);
__declspec(dllexport) void obs_module_unload(void);
}

// ------------------------------------------------- Windows.Gaming.Input ABI
// Declared here so only the slots this plugin calls matter. Layouts match
// windows.gaming.input.h.

struct GamepadReadingAbi {
    UINT64 Timestamp;
    UINT32 Buttons;  // GamepadButtons
    double LeftTrigger;
    double RightTrigger;
    double LeftThumbstickX;
    double LeftThumbstickY;
    double RightThumbstickX;
    double RightThumbstickY;
};
static_assert(sizeof(GamepadReadingAbi) == 64, "GamepadReading layout");

enum : UINT32 {
    kMenu = 0x1, kView = 0x2, kA = 0x4, kB = 0x8, kX = 0x10, kY = 0x20,
    kDPadUp = 0x40, kDPadDown = 0x80, kDPadLeft = 0x100, kDPadRight = 0x200,
    kLeftShoulder = 0x400, kRightShoulder = 0x800,
    kLeftThumb = 0x1000, kRightThumb = 0x2000,
    kPaddles = 0x4000 | 0x8000 | 0x10000 | 0x20000,
};

// IGamepadStatics {8BBCE529-D49C-39E9-9560-E47DDE96B7C8}
static const GUID kIID_IGamepadStatics = {
    0x8bbce529, 0xd49c, 0x39e9, {0x95, 0x60, 0xe4, 0x7d, 0xde, 0x96, 0xb7, 0xc8}};
// IGamepad {BC7BB43C-0A69-3903-9E9D-A50F86A45DE5}
static const GUID kIID_IGamepad = {
    0xbc7bb43c, 0x0a69, 0x3903, {0x9e, 0x9d, 0xa5, 0x0f, 0x86, 0xa4, 0x5d, 0xe5}};

struct IGamepadStaticsAbi : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE add_GamepadAdded(void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_GamepadAdded(INT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_GamepadRemoved(void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_GamepadRemoved(INT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Gamepads(IInspectable** value) = 0;
};

struct IGamepadVectorViewAbi : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, IInspectable** item) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* size) = 0;
};

// IGamepad vtable: IUnknown (3) + IInspectable (3) + get_Vibration,
// put_Vibration, GetCurrentReading.
constexpr int kGetCurrentReadingSlot = 8;

using GetCurrentReading_t = HRESULT(STDMETHODCALLTYPE*)(void*, GamepadReadingAbi*);
using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// ------------------------------------------------------------------ state

// Every Gamepad object of a class shares one vtable. Patched slots and the
// functions they held (normally just one).
constexpr int kMaxPatches = 4;
static void** g_patchedSlots[kMaxPatches];
static std::atomic<GetCurrentReading_t> g_originals[kMaxPatches];
static std::atomic<int> g_patchCount{0};
static std::atomic<int> g_inFlight{0};

static XInputGetState_t g_XInputGetState;
static DWORD g_pid;
static HANDLE g_stopEvent;
static HANDLE g_thread;
static HANDLE g_hookedEvent;
static HANDLE g_activeEvent;

static std::atomic<int> g_slotInUse{-1};
static std::atomic<ULONGLONG> g_lastScan{0};
static std::atomic<void*> g_trackedPad{nullptr};
static std::atomic<ULONGLONG> g_trackedSeen{0};
static std::atomic<bool> g_announced{false};

// ------------------------------------------------------------ reading path

static bool ObsHasFocus() {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == g_pid;
}

// One controller is fed: the first pad the browser polls. If that pad stops
// being polled for a second (unplugged, replaced), the next one takes over.
static bool IsTrackedPad(void* self) {
    ULONGLONG now = GetTickCount64();
    void* tracked = g_trackedPad.load(std::memory_order_relaxed);
    if (tracked == self) {
        g_trackedSeen.store(now, std::memory_order_relaxed);
        return true;
    }
    if (!tracked || now - g_trackedSeen.load(std::memory_order_relaxed) > 1000) {
        g_trackedPad.store(self, std::memory_order_relaxed);
        g_trackedSeen.store(now, std::memory_order_relaxed);
        return true;
    }
    return false;
}

// Polling an empty XInput slot is slow, so the connected slot is cached and
// empty slots are scanned at most once a second.
static bool ReadXInput(XINPUT_STATE* state) {
    int slot = g_slotInUse.load(std::memory_order_relaxed);
    if (slot >= 0) {
        if (g_XInputGetState(slot, state) == ERROR_SUCCESS) {
            return true;
        }
        g_slotInUse.store(-1, std::memory_order_relaxed);
        LOG(kLogInfo, "XInput slot %d disconnected", slot);
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG last = g_lastScan.load(std::memory_order_relaxed);
    if (last && now - last < 1000) {
        return false;
    }
    g_lastScan.store(now, std::memory_order_relaxed);

    for (DWORD i = 0; i < XUSER_MAX_COUNT; i++) {
        if (g_XInputGetState(i, state) == ERROR_SUCCESS) {
            g_slotInUse.store((int)i, std::memory_order_relaxed);
            LOG(kLogInfo, "using XInput slot %lu", i);
            return true;
        }
    }
    return false;
}

static double Axis(SHORT v) {
    return v < 0 ? v / 32768.0 : v / 32767.0;
}

static void FillReading(GamepadReadingAbi* r, const XINPUT_GAMEPAD& g, UINT32 keep) {
    WORD w = g.wButtons;
    UINT32 b = keep;
    if (w & XINPUT_GAMEPAD_START) b |= kMenu;
    if (w & XINPUT_GAMEPAD_BACK) b |= kView;
    if (w & XINPUT_GAMEPAD_A) b |= kA;
    if (w & XINPUT_GAMEPAD_B) b |= kB;
    if (w & XINPUT_GAMEPAD_X) b |= kX;
    if (w & XINPUT_GAMEPAD_Y) b |= kY;
    if (w & XINPUT_GAMEPAD_DPAD_UP) b |= kDPadUp;
    if (w & XINPUT_GAMEPAD_DPAD_DOWN) b |= kDPadDown;
    if (w & XINPUT_GAMEPAD_DPAD_LEFT) b |= kDPadLeft;
    if (w & XINPUT_GAMEPAD_DPAD_RIGHT) b |= kDPadRight;
    if (w & XINPUT_GAMEPAD_LEFT_SHOULDER) b |= kLeftShoulder;
    if (w & XINPUT_GAMEPAD_RIGHT_SHOULDER) b |= kRightShoulder;
    if (w & XINPUT_GAMEPAD_LEFT_THUMB) b |= kLeftThumb;
    if (w & XINPUT_GAMEPAD_RIGHT_THUMB) b |= kRightThumb;

    r->Buttons = b;
    r->LeftTrigger = g.bLeftTrigger / 255.0;
    r->RightTrigger = g.bRightTrigger / 255.0;
    // XInput and Windows.Gaming.Input both use +Y = up.
    r->LeftThumbstickX = Axis(g.sThumbLX);
    r->LeftThumbstickY = Axis(g.sThumbLY);
    r->RightThumbstickX = Axis(g.sThumbRX);
    r->RightThumbstickY = Axis(g.sThumbRY);
}

static GetCurrentReading_t OriginalFor(void* self) {
    void** slot = &(*reinterpret_cast<void***>(self))[kGetCurrentReadingSlot];
    int count = g_patchCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; i++) {
        if (g_patchedSlots[i] == slot) {
            return g_originals[i].load(std::memory_order_relaxed);
        }
    }
    return count ? g_originals[0].load(std::memory_order_relaxed) : nullptr;
}

static HRESULT ReadingHookBody(void* self, GamepadReadingAbi* value) {
    GetCurrentReading_t original = OriginalFor(self);
    HRESULT hr = original ? original(self, value) : E_FAIL;
    if (!value || ObsHasFocus() || !IsTrackedPad(self)) {
        return hr;
    }

    XINPUT_STATE state;
    if (!ReadXInput(&state)) {
        return hr;
    }

    // Paddles aren't in XInput; keep whatever Windows reported for them.
    bool ok = SUCCEEDED(hr);
    UINT64 timestamp = ok ? value->Timestamp : 0;
    UINT32 keep = ok ? (value->Buttons & kPaddles) : 0;
    FillReading(value, state.Gamepad, keep);
    value->Timestamp = timestamp;

    if (!g_announced.load(std::memory_order_relaxed) && !g_announced.exchange(true)) {
        LOG(kLogInfo, "supplying controller input while OBS is in the background");
        if (g_activeEvent) {
            SetEvent(g_activeEvent);
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE GetCurrentReading_Hook(void* self, GamepadReadingAbi* value) {
    g_inFlight.fetch_add(1, std::memory_order_acquire);
    HRESULT hr = ReadingHookBody(self, value);
    g_inFlight.fetch_sub(1, std::memory_order_release);
    return hr;
}

// ------------------------------------------------------------- installing

static bool WriteSlot(void** slot, void* value) {
    DWORD protect;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protect)) {
        return false;
    }
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), protect, &protect);
    return true;
}

static bool PatchGamepad(IUnknown* gamepad) {
    void** slot = &(*reinterpret_cast<void***>(gamepad))[kGetCurrentReadingSlot];
    int count = g_patchCount.load(std::memory_order_relaxed);
    for (int i = 0; i < count; i++) {
        if (g_patchedSlots[i] == slot) {
            return true;
        }
    }
    if (count >= kMaxPatches || *slot == (void*)GetCurrentReading_Hook) {
        return count > 0;
    }

    // Publish the original before the slot points at the hook.
    g_patchedSlots[count] = slot;
    g_originals[count].store((GetCurrentReading_t)*slot, std::memory_order_relaxed);
    g_patchCount.store(count + 1, std::memory_order_release);
    if (!WriteSlot(slot, (void*)GetCurrentReading_Hook)) {
        g_patchCount.store(count, std::memory_order_release);
        LOG(kLogWarning, "couldn't patch IGamepad::GetCurrentReading (error %lu)", GetLastError());
        return false;
    }
    LOG(kLogInfo, "hooked IGamepad::GetCurrentReading (vtable slot at %p)", (void*)slot);
    return true;
}

static bool TryHook(IGamepadStaticsAbi* statics) {
    IInspectable* viewInspectable = nullptr;
    if (FAILED(statics->get_Gamepads(&viewInspectable)) || !viewInspectable) {
        return false;
    }
    auto* view = reinterpret_cast<IGamepadVectorViewAbi*>(viewInspectable);

    bool hooked = false;
    UINT32 count = 0;
    if (SUCCEEDED(view->get_Size(&count))) {
        for (UINT32 i = 0; i < count; i++) {
            IInspectable* item = nullptr;
            if (FAILED(view->GetAt(i, &item)) || !item) {
                continue;
            }
            IUnknown* gamepad = nullptr;
            if (SUCCEEDED(item->QueryInterface(kIID_IGamepad, (void**)&gamepad)) && gamepad) {
                hooked |= PatchGamepad(gamepad);
                gamepad->Release();
            }
            item->Release();
        }
    }
    view->Release();
    return hooked;
}

// Waits until OBS's browser has loaded Windows.Gaming.Input itself (so the
// plugin costs nothing when no source reads a controller) and a gamepad is
// listed, then hooks once and exits.
static DWORD WINAPI HookThread(void*) {
    HRESULT init = RoInitialize(RO_INIT_MULTITHREADED);
    IGamepadStaticsAbi* statics = nullptr;
    DWORD wait = 250;
    bool announcedWait = false;

    while (WaitForSingleObject(g_stopEvent, wait) == WAIT_TIMEOUT) {
        if (!GetModuleHandleW(L"Windows.Gaming.Input.dll")) {
            wait = 1000;
            continue;
        }
        if (!statics) {
            static const wchar_t kClass[] = L"Windows.Gaming.Input.Gamepad";
            HSTRING_HEADER header;
            HSTRING className;
            if (FAILED(WindowsCreateStringReference(kClass, ARRAYSIZE(kClass) - 1, &header, &className)) ||
                FAILED(RoGetActivationFactory(className, kIID_IGamepadStatics, (void**)&statics)) ||
                !statics) {
                statics = nullptr;
                wait = 2000;
                continue;
            }
        }
        if (TryHook(statics)) {
            if (g_hookedEvent) {
                SetEvent(g_hookedEvent);
            }
            break;
        }
        if (!announcedWait) {
            LOG(kLogInfo, "waiting for a controller");
            announcedWait = true;
        }
        wait = 500;
    }

    if (statics) {
        statics->Release();
    }
    if (SUCCEEDED(init)) {
        RoUninitialize();
    }
    return 0;
}

static HANDLE CreateStatusEvent(const wchar_t* suffix) {
    wchar_t name[96];
    wsprintfW(name, L"Local\\" PLUGIN_NAME_W L".%lu.%s", g_pid, suffix);
    return CreateEventW(nullptr, TRUE, FALSE, name);
}

// ---------------------------------------------------------------- module

bool obs_module_load(void) {
    HMODULE obs = GetModuleHandleW(L"obs.dll");
    g_blog = obs ? (blog_t)GetProcAddress(obs, "blog") : nullptr;
    g_pid = GetCurrentProcessId();

    HMODULE xinput = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    g_XInputGetState = xinput ? (XInputGetState_t)GetProcAddress(xinput, "XInputGetState") : nullptr;
    if (!g_XInputGetState) {
        LOG(kLogWarning, "xinput1_4.dll isn't available; not loading");
        return false;
    }

    // Status flags other tools can check: set once hooked, and once
    // background input has actually been supplied.
    g_hookedEvent = CreateStatusEvent(L"hooked");
    g_activeEvent = CreateStatusEvent(L"active");

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = g_stopEvent ? CreateThread(nullptr, 0, HookThread, nullptr, 0, nullptr) : nullptr;
    if (!g_thread) {
        LOG(kLogWarning, "couldn't start; not loading");
        return false;
    }
    LOG(kLogInfo, "version " PLUGIN_VERSION " loaded");
    return true;
}

void obs_module_unload(void) {
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_thread) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }

    // Put the original functions back, then let any call already inside the
    // hook finish before OBS unloads this DLL.
    int count = g_patchCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; i++) {
        if (*g_patchedSlots[i] == (void*)GetCurrentReading_Hook) {
            WriteSlot(g_patchedSlots[i], (void*)g_originals[i].load());
        }
    }
    for (int i = 0; i < 100 && g_inFlight.load(std::memory_order_acquire) > 0; i++) {
        Sleep(10);
    }
    Sleep(20);

    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
    if (g_hookedEvent) {
        CloseHandle(g_hookedEvent);
        g_hookedEvent = nullptr;
    }
    if (g_activeEvent) {
        CloseHandle(g_activeEvent);
        g_activeEvent = nullptr;
    }
}
