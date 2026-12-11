#include "UI/Overlay.h"

#include "Config/Config.h"
#include "Game/AchievementToasts.h"
#include "Game/RendererHook.h"
#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"
#include "Logging/Logging.h"
#include "Mods/ModLoader.h"
#include "spdlog/spdlog.h"
#include "UI/DisplayMode.h"
#include "UI/Input.h"
#include "UI/Ui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <utility>

namespace
{
    /// ImGui context and both backends are ready.
    bool g_initialized = false;

    /// Initialization failed once; do not retry every frame.
    bool g_failed = false;

    /// Whether the AltairFix window is shown. Starts hidden so the overlay does
    /// not cover the startup intro; Insert shows it.
    std::atomic_bool g_visible{false};

    /// Set after the game's first successful Present. The overlay renders no
    /// frames before this, because drawing during the game's first frames can
    /// prevent its window from appearing.
    std::atomic_bool g_gamePresented{false};

    /// Game window whose messages drive the Win32 backend.
    HWND g_hwnd = nullptr;

    /// Game device, used to skip overlay drawing while it is lost or needs reset.
    IDirect3DDevice9* g_device = nullptr;

    /// IDirect3DDevice9::Reset slot (Present is slot 17).
    constexpr std::size_t kResetVtableIndex = 16;

    /// Hook on Reset so ImGui can release and recreate its DX9 objects.
    safetyhook::InlineHook* g_resetHook = nullptr;

    /// Whether the last rendered frame had the debug window visible.
    bool g_lastRenderedVisible = false;

    /// Display time accumulated while the welcome notification was on screen.
    std::int64_t g_notificationElapsedMs = 0;

    /// Time of the previous welcome-notification tick.
    std::int64_t g_notificationLastTickMs = 0;

    /// Whether the welcome notification timer has started.
    bool g_notificationStarted = false;

    /// Whether the notification end record has been written.
    bool g_notificationFinished = false;

    /// Whether the one-time window-state wait record has been written.
    bool g_notificationWaitLogged = false;

    /// Whether the one-time display-gap pause record has been written.
    bool g_notificationGapLogged = false;

    /// Whether the notification has been submitted to ImGui at least once.
    bool g_notificationDrawn = false;

    /// Total visible time for the welcome notification.
    constexpr float kNotificationDurationSeconds = 5.0F;

    /// Largest wall-clock step counted per display frame. The game's intro and
    /// loading paths do not call the display hook, so a multi-second gap must
    /// not consume the notification before it can be drawn.
    constexpr std::int64_t kNotificationMaxStepMs = 100;

    /// Gaps longer than this are unexpected enough to be worth a debug record.
    constexpr std::int64_t kNotificationStallLogMs = 1000;

    /// Fade-in time for the welcome notification.
    constexpr float kNotificationFadeInSeconds = 0.25F;

    /// Fade-out time for the welcome notification.
    constexpr float kNotificationFadeOutSeconds = 0.5F;

    /// Renderer detected at startup.
    AltairFix::Game::Renderer g_renderer = AltairFix::Game::Renderer::Unknown;

    /// @brief Returns the current steady-clock time in milliseconds.
    std::int64_t NowMilliseconds()
    {
        return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    /// @brief Computes the welcome notification fade alpha.
    ///
    /// Time advances only while the overlay is drawing display frames. The game
    /// renders its intro and loading screens through a different path that does
    /// not call the overlay, and counting that wall-clock time would expire the
    /// notification before it is ever visible.
    ///
    /// @return Alpha in [0, 1], or 0 before it starts or after it expires.
    float WelcomeNotificationAlpha()
    {
        if (!g_initialized || g_notificationFinished)
        {
            return 0.0F;
        }

        const bool windowVisible = g_hwnd != nullptr && IsWindowVisible(g_hwnd) == TRUE;
        const bool windowIconic = g_hwnd != nullptr && IsIconic(g_hwnd) == TRUE;
        const std::int64_t now = NowMilliseconds();

        if (!g_notificationStarted)
        {
            if (!g_gamePresented.load(std::memory_order_acquire))
            {
                return 0.0F;
            }

            if (!windowVisible || windowIconic)
            {
                if (!g_notificationWaitLogged)
                {
                    g_notificationWaitLogged = true;
                    spdlog::debug("[overlay] notification waiting reason=window-state hwnd=0x{:X} visible={} iconic={}",
                                  reinterpret_cast<std::uintptr_t>(g_hwnd),
                                  windowVisible,
                                  windowIconic);
                }
                return 0.0F;
            }

            g_notificationStarted = true;
            g_notificationElapsedMs = 0;
            g_notificationLastTickMs = now;
            spdlog::info("[overlay] notification start duration={}s hwnd=0x{:X} t=+{}ms",
                         kNotificationDurationSeconds,
                         reinterpret_cast<std::uintptr_t>(g_hwnd),
                         AltairFix::Logging::ElapsedMilliseconds());
        }
        else
        {
            if (!windowVisible || windowIconic)
            {
                // Do not count time while the notification cannot be displayed.
                g_notificationLastTickMs = now;
                return 0.0F;
            }

            const std::int64_t deltaMs = now - g_notificationLastTickMs;
            g_notificationLastTickMs = now;

            if (deltaMs > kNotificationStallLogMs && !g_notificationGapLogged)
            {
                g_notificationGapLogged = true;
                spdlog::debug("[overlay] notification paused gap={}ms reason=no-recent-display-frame", deltaMs);
            }

            if (deltaMs > 0)
            {
                g_notificationElapsedMs += std::min(deltaMs, kNotificationMaxStepMs);
            }
        }

        const float seconds = static_cast<float>(g_notificationElapsedMs) / 1000.0F;
        if (seconds >= kNotificationDurationSeconds)
        {
            g_notificationFinished = true;
            spdlog::info("[overlay] notification end visible_ms={} t=+{}ms", g_notificationElapsedMs, AltairFix::Logging::ElapsedMilliseconds());
            return 0.0F;
        }

        float alpha = 1.0F;
        if (seconds < kNotificationFadeInSeconds)
        {
            alpha = seconds / kNotificationFadeInSeconds;
        }
        else if (seconds > kNotificationDurationSeconds - kNotificationFadeOutSeconds)
        {
            alpha = (kNotificationDurationSeconds - seconds) / kNotificationFadeOutSeconds;
        }

        alpha = std::clamp(alpha, 0.0F, 1.0F);
        return alpha * alpha * (3.0F - (2.0F * alpha));
    }

    /// @brief Clears input state accumulated before the debug window was shown.
    ///
    /// The Win32 handler and ImGui frames are skipped while the overlay is
    /// hidden, so a key or button released during that time is never delivered.
    /// Reset the state and seed the cursor position before the first visible
    /// frame.
    void ResetImGuiInputState()
    {
        ImGuiIO& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
        ImGui::ClearActiveID();

        POINT cursor{};
        const bool cursorValid = g_hwnd != nullptr && GetCursorPos(&cursor) != FALSE && ScreenToClient(g_hwnd, &cursor) != FALSE;
        if (cursorValid)
        {
            io.AddMousePosEvent(static_cast<float>(cursor.x), static_cast<float>(cursor.y));
        }

        spdlog::debug("[overlay] input state reset hwnd=0x{:X} cursor_valid={} cursor={},{}",
                      reinterpret_cast<std::uintptr_t>(g_hwnd),
                      cursorValid,
                      cursor.x,
                      cursor.y);
    }

    /// @brief Wraps IDirect3DDevice9::Reset so ImGui survives a resolution change.
    long WINAPI HookReset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters)
    {
        // The game keeps its windowed D3DPP at the old size when the player
        // selects a new resolution. Copy the selected mode from the game's own
        // display options so Reset uses the resolution just chosen in Options.
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        const bool monitorSize = AltairFix::UI::DisplayMode::IsBorderlessFullscreen() && AltairFix::UI::DisplayMode::MonitorResolution(width, height);
        const bool selected = !monitorSize && AltairFix::Game::GetConfiguredResolution(width, height);
        if (parameters != nullptr && (monitorSize || selected))
        {
            spdlog::debug("[overlay] device reset requested backbuffer={}x{} target={}x{} monitor={} windowed={}",
                          parameters->BackBufferWidth,
                          parameters->BackBufferHeight,
                          width,
                          height,
                          monitorSize,
                          parameters->Windowed);
            parameters->BackBufferWidth = width;
            parameters->BackBufferHeight = height;
        }

        AltairFix::Game::ModLoader::OnDeviceReset();
        AltairFix::UI::Overlay::OnDeviceResetBegin();
        const long result = g_resetHook->stdcall<long>(device, parameters);
        AltairFix::UI::Overlay::OnDeviceResetEnd(device, SUCCEEDED(result));
        spdlog::info("[overlay] device reset handled hr=0x{:08X} t=+{}ms", static_cast<std::uint32_t>(result), AltairFix::Logging::ElapsedMilliseconds());
        return result;
    }

    /// @brief Installs the Reset hook on the game's device vtable.
    void InstallResetHook(IDirect3DDevice9* device)
    {
        if (g_resetHook != nullptr || device == nullptr)
        {
            return;
        }

        void* const* vtable = *reinterpret_cast<void***>(device);
        if (vtable == nullptr)
        {
            spdlog::warn("[overlay] reset hook skipped reason=missing-vtable");
            return;
        }

        void* target = vtable[kResetVtableIndex];
        auto created = safetyhook::InlineHook::create(target, reinterpret_cast<void*>(&HookReset), safetyhook::InlineHook::StartDisabled);
        if (!created)
        {
            spdlog::warn("[overlay] reset hook install failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(created.error().type));
            return;
        }

        auto* hook = new (std::nothrow) safetyhook::InlineHook(std::move(*created));
        if (hook == nullptr)
        {
            spdlog::warn("[overlay] reset hook install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
            return;
        }

        g_resetHook = hook;
        const auto enabled = g_resetHook->enable();
        if (!enabled)
        {
            spdlog::warn("[overlay] reset hook enable failed target=0x{:X} safetyhook_error={}",
                         reinterpret_cast<std::uintptr_t>(target),
                         static_cast<int>(enabled.error().type));
            delete g_resetHook;
            g_resetHook = nullptr;
            return;
        }

        spdlog::info("[overlay] reset hook installed target=0x{:X} t=+{}ms",
                     reinterpret_cast<std::uintptr_t>(target),
                     AltairFix::Logging::ElapsedMilliseconds());
    }
} // namespace

namespace AltairFix::UI::Overlay
{
    void Initialize(IDirect3DDevice9* device, HWND hwnd, Game::Renderer renderer)
    {
        if (g_initialized || g_failed)
        {
            return;
        }

        if (device == nullptr || hwnd == nullptr)
        {
            return;
        }

        g_renderer = renderer;

        IMGUI_CHECKVERSION();
        if (ImGui::CreateContext() == nullptr)
        {
            g_failed = true;
            spdlog::error("[overlay] initialization failed stage=imgui-context");
            return;
        }

        AltairFix::UI::ApplyStyle();

        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags =
            static_cast<ImGuiConfigFlags>(static_cast<std::uint32_t>(io.ConfigFlags) | static_cast<std::uint32_t>(ImGuiConfigFlags_NavEnableKeyboard));
        io.ConfigFlags =
            static_cast<ImGuiConfigFlags>(static_cast<std::uint32_t>(io.ConfigFlags) | static_cast<std::uint32_t>(ImGuiConfigFlags_NoMouseCursorChange));
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;

        if (!ImGui_ImplWin32_Init(hwnd))
        {
            g_failed = true;
            spdlog::error("[overlay] initialization failed stage=win32-backend hwnd=0x{:X}", reinterpret_cast<std::uintptr_t>(hwnd));
            if (io.BackendPlatformUserData != nullptr)
            {
                ImGui_ImplWin32_Shutdown();
            }
            ImGui::DestroyContext();
            return;
        }

        if (!ImGui_ImplDX9_Init(device))
        {
            g_failed = true;
            spdlog::error("[overlay] initialization failed stage=dx9-backend device=0x{:X}", reinterpret_cast<std::uintptr_t>(device));
            if (io.BackendRendererUserData != nullptr)
            {
                ImGui_ImplDX9_Shutdown();
            }
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            return;
        }

        // The game resets the device when the player changes resolution. ImGui
        // must release its DX9 objects before that and recreate them afterwards.
        InstallResetHook(device);

        const bool unicode = IsWindowUnicode(hwnd) != FALSE;
        Input::Install(hwnd);
        g_hwnd = hwnd;
        g_device = device;
        g_initialized = true;

        // Apply the configured window mode before the first overlay frame. The
        // device was forced windowed at startup, so no Reset is needed here.
        DisplayMode::Initialize(device, hwnd, Config::GetText("display", "mode"));

        RECT client{};
        if (GetClientRect(hwnd, &client) == FALSE)
        {
            client = {};
        }

        spdlog::info("[overlay] initialized imgui={} platform=win32 renderer=dx9 device=0x{:X} hwnd=0x{:X} client={}x{} unicode={} ini=disabled log=disabled",
                     ImGui::GetVersion(),
                     reinterpret_cast<std::uintptr_t>(device),
                     reinterpret_cast<std::uintptr_t>(hwnd),
                     client.right - client.left,
                     client.bottom - client.top,
                     unicode);
    }

    void Render()
    {
        if (!g_initialized)
        {
            return;
        }

        // A mode switch can put the device into a lost/not-reset state until the
        // game retries. Drawing then makes ImGui try to recreate textures on a
        // lost device and assert, so wait for a healthy device first.
        const HRESULT cooperative = g_device->TestCooperativeLevel();
        if (cooperative == D3DERR_DEVICELOST || cooperative == D3DERR_DEVICENOTRESET)
        {
            g_lastRenderedVisible = false;
            return;
        }

        if (!g_gamePresented.load(std::memory_order_acquire))
        {
            g_lastRenderedVisible = false;
            return;
        }

        // Defender/debug passes run on presented frames regardless of whether
        // any overlay window is visible.
        AltairFix::Game::AchievementToasts::DefenderPassTick();

        bool visible = g_visible.load(std::memory_order_acquire);
        const float notificationAlpha = WelcomeNotificationAlpha();
        const bool toastsActive = AltairFix::Game::AchievementToasts::HasActiveToasts();
        if (!visible && notificationAlpha <= 0.0F && !toastsActive)
        {
            g_lastRenderedVisible = false;
            return;
        }

        ImGuiIO& io = ImGui::GetIO();
        io.MouseDrawCursor = visible;

        ImGui_ImplDX9_NewFrame();
        ImGui_ImplWin32_NewFrame();

        if (visible && !g_lastRenderedVisible)
        {
            ResetImGuiInputState();
            io.DeltaTime = std::min(io.DeltaTime, 1.0F / 15.0F);
            spdlog::info("[overlay] window visible t=+{}ms", AltairFix::Logging::ElapsedMilliseconds());
        }

        ImGui::NewFrame();
        if (visible)
        {
            AltairFix::UI::Draw(g_renderer, &visible);
            if (!visible)
            {
                g_visible.store(false, std::memory_order_release);
            }
        }

        if (notificationAlpha > 0.0F)
        {
            if (!g_notificationDrawn)
            {
                g_notificationDrawn = true;
                spdlog::info("[overlay] notification draw alpha={:.2f} display={}x{} t=+{}ms",
                             notificationAlpha,
                             static_cast<int>(io.DisplaySize.x),
                             static_cast<int>(io.DisplaySize.y),
                             AltairFix::Logging::ElapsedMilliseconds());
            }
            AltairFix::UI::DrawWelcomeNotification(g_renderer, notificationAlpha);
        }

        AltairFix::UI::DrawAchievementToasts();

        ImGui::Render();
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        g_lastRenderedVisible = visible;

        // A display-mode change from the overlay may need a device reset. Do it
        // after the frame was submitted so ImGui never draws to a lost device.
        DisplayMode::ApplyPendingBackbufferSync();
    }

    void NotifyGamePresented(const char* source)
    {
        if (!g_gamePresented.exchange(true, std::memory_order_acq_rel))
        {
            spdlog::info("[present] first frame source={} t=+{}ms", source, AltairFix::Logging::ElapsedMilliseconds());
        }
    }

    void OnDeviceResetBegin()
    {
        if (!g_initialized)
        {
            return;
        }

        ImGui_ImplDX9_InvalidateDeviceObjects();
        spdlog::debug("[overlay] device objects invalidated t=+{}ms", AltairFix::Logging::ElapsedMilliseconds());
    }

    void OnDeviceResetEnd(IDirect3DDevice9* device, bool succeeded)
    {
        if (!g_initialized)
        {
            return;
        }

        ImGui_ImplDX9_CreateDeviceObjects();
        if (succeeded)
        {
            DisplayMode::OnDeviceReset(device);
        }
        else
        {
            spdlog::debug("[overlay] device reset failed; display mode left unchanged");
        }
    }

    void Toggle()
    {
        // std::atomic<bool> has no fetch_xor on this standard library, so use
        // a compare-exchange loop to keep the read-modify-write atomic.
        bool expected = g_visible.load(std::memory_order_relaxed);
        while (!g_visible.compare_exchange_weak(expected, !expected, std::memory_order_acq_rel, std::memory_order_relaxed))
        {
        }

        spdlog::info("[overlay] toggle visible={} t=+{}ms", g_visible.load(std::memory_order_acquire), AltairFix::Logging::ElapsedMilliseconds());
    }

    bool IsInitialized()
    {
        return g_initialized || g_failed;
    }

    bool IsVisible()
    {
        return g_visible.load(std::memory_order_acquire);
    }
} // namespace AltairFix::UI::Overlay
