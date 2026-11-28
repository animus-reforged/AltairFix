#include "UI/DisplayMode.h"

#include "Logging/Logging.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <new>
#include <safetyhook.hpp>
#include <utility>

namespace AltairFix::UI::DisplayMode
{
    namespace
    {
        /// Borderless styles used by the fullscreen and borderless-windowed modes.
        constexpr LONG_PTR kBorderslessStyle = WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;

        /// Classic resizable window style used by the windowed mode.
        constexpr LONG_PTR kWindowedStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPSIBLINGS;

        /// A rectangle describing a window on a monitor.
        struct Rect
        {
            int x = 0;
            int y = 0;
            int width = 0;
            int height = 0;
        };

        /// Full monitor bounds plus the area available to normal windows.
        struct Monitor
        {
            Rect full;
            Rect work;
        };

        /// Game window whose style and position are managed here.
        HWND g_hwnd = nullptr;

        /// Game device, used to reset the backbuffer when the mode category changes.
        IDirect3DDevice9* g_device = nullptr;

        /// Whether a backbuffer reset is waiting for the end of the current frame.
        bool g_pendingBackbufferSync = false;

        /// Last applied mode.
        Mode g_current = Mode::Fullscreen;

        /// Backbuffer size captured from the device, or the initial client area.
        int g_renderWidth = 0;
        int g_renderHeight = 0;

        /// Styles captured before the first change, so window-specific flags survive.
        LONG_PTR g_originalStyle = 0;
        LONG_PTR g_originalExStyle = 0;

        /// Whether initialization has completed.
        bool g_initialized = false;

        /// FUN_00a0b670 clips the cursor to a rect built from the backbuffer size
        /// at screen origin. That only matches an exclusive fullscreen window.
        constexpr std::uintptr_t kImageBase = 0x00400000;
        constexpr std::uintptr_t kClipSignatureAddress = 0x00A0B69F;
        constexpr std::array<std::uint8_t, 8> kClipSignature = {0x89, 0x4C, 0x24, 0x10, 0xFF, 0x15, 0x90, 0x7D};
        constexpr std::uintptr_t kClipCallAddress = 0x00A0B6A3;

        /// Hook stays allocated for the process lifetime.
        safetyhook::MidHook* g_clipCursorHook = nullptr;

        /// @brief Returns the monitor geometry for the game window.
        [[nodiscard]] Monitor MonitorBounds(HWND hwnd)
        {
            Monitor result{};
            HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (monitor != nullptr && GetMonitorInfoW(monitor, &info) != 0)
            {
                result.full = {
                    .x = info.rcMonitor.left,
                    .y = info.rcMonitor.top,
                    .width = info.rcMonitor.right - info.rcMonitor.left,
                    .height = info.rcMonitor.bottom - info.rcMonitor.top,
                };
                result.work = {
                    .x = info.rcWork.left,
                    .y = info.rcWork.top,
                    .width = info.rcWork.right - info.rcWork.left,
                    .height = info.rcWork.bottom - info.rcWork.top,
                };
            }
            else
            {
                result.full = {.x = 0, .y = 0, .width = GetSystemMetrics(SM_CXSCREEN), .height = GetSystemMetrics(SM_CYSCREEN)};
                result.work = result.full;
            }

            return result;
        }

        /// @brief Centers a rectangle inside a container, clamping oversized cases.
        [[nodiscard]] Rect Centered(const Rect& container, int width, int height)
        {
            Rect result{.x = container.x, .y = container.y, .width = width, .height = height};
            if (width < container.width)
            {
                result.x = container.x + ((container.width - width) / 2);
            }
            if (height < container.height)
            {
                result.y = container.y + ((container.height - height) / 2);
            }
            return result;
        }

        /// @brief Scales a size down to fit inside a container, preserving aspect.
        [[nodiscard]] Rect Fit(const Rect& container, int width, int height)
        {
            if (width <= 0 || height <= 0)
            {
                return {};
            }

            const double scale = std::min(
                {1.0, static_cast<double>(container.width) / static_cast<double>(width), static_cast<double>(container.height) / static_cast<double>(height)});
            return {
                .x = 0,
                .y = 0,
                .width = std::max(1, static_cast<int>(static_cast<double>(width) * scale)),
                .height = std::max(1, static_cast<int>(static_cast<double>(height) * scale)),
            };
        }

        /// @brief Computes outer bounds whose client area matches the render size.
        [[nodiscard]] Rect CenteredClient(const Rect& work, int clientWidth, int clientHeight, LONG_PTR style, LONG_PTR exStyle)
        {
            RECT windowRect{.left = 0, .top = 0, .right = static_cast<LONG>(clientWidth), .bottom = static_cast<LONG>(clientHeight)};
            AdjustWindowRectEx(&windowRect, static_cast<DWORD>(style), FALSE, static_cast<DWORD>(exStyle));

            int width = windowRect.right - windowRect.left;
            int height = windowRect.bottom - windowRect.top;
            if (width > work.width || height > work.height)
            {
                const Rect fitted = Fit(work, width, height);
                clientWidth = fitted.width;
                clientHeight = fitted.height;
                windowRect = {.left = 0, .top = 0, .right = static_cast<LONG>(clientWidth), .bottom = static_cast<LONG>(clientHeight)};
                AdjustWindowRectEx(&windowRect, static_cast<DWORD>(style), FALSE, static_cast<DWORD>(exStyle));
                width = windowRect.right - windowRect.left;
                height = windowRect.bottom - windowRect.top;
            }

            Rect bounds = Centered(work, width, height);
            // AdjustWindowRectEx returns negative offsets for the client origin.
            bounds.x -= windowRect.left;
            bounds.y -= windowRect.top;
            return bounds;
        }

        /// @brief Reads the render size from the device or the initial client area.
        void CaptureRenderSize(IDirect3DDevice9* device, HWND hwnd)
        {
            if (device != nullptr)
            {
                IDirect3DSurface9* backBuffer = nullptr;
                if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer)) && backBuffer != nullptr)
                {
                    D3DSURFACE_DESC description{}; // NOLINT(bugprone-invalid-enum-default-initialization) - GetDesc overwrites all fields.
                    if (SUCCEEDED(backBuffer->GetDesc(&description)) && description.Width > 0 && description.Height > 0)
                    {
                        g_renderWidth = static_cast<int>(description.Width);
                        g_renderHeight = static_cast<int>(description.Height);
                        backBuffer->Release();
                        return;
                    }
                    backBuffer->Release();
                }
            }

            RECT client{};
            if (GetClientRect(hwnd, &client) != FALSE)
            {
                g_renderWidth = client.right - client.left;
                g_renderHeight = client.bottom - client.top;
            }
        }

        /// @brief Resets the device so the backbuffer matches the active mode.
        ///
        /// Borderless Fullscreen renders at the monitor's native resolution;
        /// the other modes keep the resolution selected in the game's Options.
        void SyncBackbuffer()
        {
            if (g_device == nullptr)
            {
                return;
            }

            IDirect3DSwapChain9* swapChain = nullptr;
            D3DPRESENT_PARAMETERS parameters{}; // NOLINT(bugprone-invalid-enum-default-initialization) - GetPresentParameters overwrites all fields.
            if (FAILED(g_device->GetSwapChain(0, &swapChain)) || swapChain == nullptr)
            {
                spdlog::warn("[display] backbuffer sync skipped reason=swapchain-unavailable");
                return;
            }

            const HRESULT getResult = swapChain->GetPresentParameters(&parameters);
            swapChain->Release();
            if (FAILED(getResult))
            {
                spdlog::warn("[display] backbuffer sync skipped reason=present-parameters-unavailable hr=0x{:08X}", static_cast<std::uint32_t>(getResult));
                return;
            }

            std::uint32_t width = 0;
            std::uint32_t height = 0;
            if (g_current == Mode::BorderlessFullscreen && g_hwnd != nullptr)
            {
                const Monitor monitor = MonitorBounds(g_hwnd);
                width = static_cast<std::uint32_t>(std::max(0, monitor.full.width));
                height = static_cast<std::uint32_t>(std::max(0, monitor.full.height));
            }

            if (width > 0 && height > 0)
            {
                parameters.BackBufferWidth = width;
                parameters.BackBufferHeight = height;
            }

            const HRESULT resetResult = g_device->Reset(&parameters);
            spdlog::info("[display] backbuffer sync reset hr=0x{:08X} mode={} requested={}x{}",
                         static_cast<std::uint32_t>(resetResult),
                         ToString(g_current),
                         parameters.BackBufferWidth,
                         parameters.BackBufferHeight);
        }

        [[nodiscard]] bool WindowClipRect(RECT& rect);

        /// @brief Changes the window to the requested mode.
        void ApplyMode(Mode mode)
        {
            if (!g_initialized || IsWindow(g_hwnd) == FALSE)
            {
                spdlog::warn("[display] apply skipped reason=no-window mode={}", ToString(mode));
                return;
            }

            const Monitor monitor = MonitorBounds(g_hwnd);
            Rect bounds = monitor.full;
            LONG_PTR style = kBorderslessStyle;
            HWND insertAfter = HWND_NOTOPMOST;

            switch (mode)
            {
            case Mode::Fullscreen:
                // Visually exclusive: borderless, topmost, covering the monitor.
                insertAfter = HWND_TOPMOST;
                break;
            case Mode::BorderlessFullscreen:
                // Same geometry, normal z-order so the taskbar stays reachable.
                break;
            case Mode::BorderlessWindowed:
                bounds = Centered(monitor.full, std::min(g_renderWidth, monitor.full.width), std::min(g_renderHeight, monitor.full.height));
                break;
            case Mode::Windowed:
                style = kWindowedStyle;
                bounds = CenteredClient(monitor.work, g_renderWidth, g_renderHeight, style, g_originalExStyle);
                break;
            }

            SetWindowLongPtrW(g_hwnd, GWL_STYLE, style);
            SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, g_originalExStyle);
            SetWindowPos(g_hwnd, insertAfter, bounds.x, bounds.y, bounds.width, bounds.height, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);

            // DPI virtualization and DWM non-client metrics mean the requested
            // outer size does not always produce the exact client size. Correct
            // it once so the backbuffer is shown 1:1 in the windowed modes.
            if (mode == Mode::BorderlessWindowed || mode == Mode::Windowed)
            {
                RECT client{};
                if (GetClientRect(g_hwnd, &client) != FALSE)
                {
                    const Rect& area = mode == Mode::Windowed ? monitor.work : monitor.full;
                    const int targetWidth = std::min(g_renderWidth, area.width);
                    const int targetHeight = std::min(g_renderHeight, area.height);
                    const int widthDelta = targetWidth - (client.right - client.left);
                    const int heightDelta = targetHeight - (client.bottom - client.top);
                    if (widthDelta != 0 || heightDelta != 0)
                    {
                        bounds.width += widthDelta;
                        bounds.height += heightDelta;
                        SetWindowPos(g_hwnd, nullptr, bounds.x, bounds.y, bounds.width, bounds.height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                    }
                }
            }

            if (mode == Mode::BorderlessWindowed || mode == Mode::Windowed)
            {
                const Rect& area = mode == Mode::Windowed ? monitor.work : monitor.full;
                if (bounds.width > area.width || bounds.height > area.height)
                {
                    bounds.width = std::min(bounds.width, area.width);
                    bounds.height = std::min(bounds.height, area.height);
                    const Rect centered = Centered(area, bounds.width, bounds.height);
                    bounds.x = centered.x;
                    bounds.y = centered.y;
                    SetWindowPos(g_hwnd, nullptr, bounds.x, bounds.y, bounds.width, bounds.height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                }
            }

            // The game clips the mouse to its backbuffer rect at startup. Re-clip
            // to the actual client area so lower resolutions still use the full
            // window, including after a resolution change.
            if (GetForegroundWindow() == g_hwnd)
            {
                RECT clip{};
                if (WindowClipRect(clip))
                {
                    ClipCursor(&clip);
                }
            }

            spdlog::info("[display] mode applied mode={} style=0x{:X} bounds={},{},{}x{} render={}x{} monitor={}x{} work={}x{}",
                         ToString(mode),
                         static_cast<std::uintptr_t>(style),
                         bounds.x,
                         bounds.y,
                         bounds.width,
                         bounds.height,
                         g_renderWidth,
                         g_renderHeight,
                         monitor.full.width,
                         monitor.full.height,
                         monitor.work.width,
                         monitor.work.height);
        }

        /// @brief Returns the game window's client area in screen coordinates.
        [[nodiscard]] bool WindowClipRect(RECT& rect)
        {
            if (g_hwnd == nullptr || IsWindow(g_hwnd) == FALSE)
            {
                return false;
            }

            RECT client{};
            if (GetClientRect(g_hwnd, &client) == FALSE)
            {
                return false;
            }

            POINT origin{.x = 0, .y = 0};
            if (ClientToScreen(g_hwnd, &origin) == FALSE)
            {
                return false;
            }

            rect.left = origin.x;
            rect.top = origin.y;
            rect.right = origin.x + (client.right - client.left);
            rect.bottom = origin.y + (client.bottom - client.top);
            return true;
        }

        /// @brief Replaces the game's backbuffer-sized clip rect with the real
        ///        client area so the cursor covers the whole rendered window.
        // NOLINTNEXTLINE(misc-const-correctness) - safetyhook passes a mutable Context.
        void OnClipCursor(safetyhook::Context& ctx)
        {
            auto* rect = *reinterpret_cast<RECT**>(ctx.esp); // NOLINT(performance-no-int-to-ptr)
            if (rect == nullptr)
            {
                return;
            }

            RECT corrected{};
            if (!WindowClipRect(corrected))
            {
                return;
            }

            *rect = corrected;
            spdlog::debug("[display] clip cursor rect overridden left={} top={} right={} bottom={}",
                          corrected.left,
                          corrected.top,
                          corrected.right,
                          corrected.bottom);
        }

        /// @brief Installs the guarded ClipCursor fix on the DX9 game build.
        void InstallClipCursorFix()
        {
            if (g_clipCursorHook != nullptr)
            {
                return;
            }

            HMODULE module = GetModuleHandleW(nullptr);
            if (module == nullptr)
            {
                return;
            }

            auto* moduleBase = reinterpret_cast<std::uint8_t*>(module);
            const auto* signature = moduleBase + (kClipSignatureAddress - kImageBase);
            if (!std::equal(kClipSignature.begin(), kClipSignature.end(), signature))
            {
                spdlog::warn("[display] clip cursor fix skipped reason=signature-mismatch address=0x{:X}", reinterpret_cast<std::uintptr_t>(signature));
                return;
            }

            auto* target = moduleBase + (kClipCallAddress - kImageBase);
            auto created = safetyhook::MidHook::create(static_cast<void*>(target), &OnClipCursor);
            if (!created)
            {
                spdlog::warn("[display] clip cursor fix install failed target=0x{:X} safetyhook_error={}",
                             reinterpret_cast<std::uintptr_t>(target),
                             static_cast<int>(created.error().type));
                return;
            }

            auto* hook = new (std::nothrow) safetyhook::MidHook(std::move(*created));
            if (hook == nullptr)
            {
                spdlog::warn("[display] clip cursor fix install failed target=0x{:X} reason=out-of-memory", reinterpret_cast<std::uintptr_t>(target));
                return;
            }

            g_clipCursorHook = hook;
            spdlog::info("[display] clip cursor fix installed target=0x{:X} t=+{}ms",
                         reinterpret_cast<std::uintptr_t>(target),
                         AltairFix::Logging::ElapsedMilliseconds());
        }
    } // namespace

    Mode FromString(std::string_view value)
    {
        if (value == "borderless-fullscreen")
        {
            return Mode::BorderlessFullscreen;
        }
        if (value == "borderless-windowed")
        {
            return Mode::BorderlessWindowed;
        }
        if (value == "windowed")
        {
            return Mode::Windowed;
        }
        return Mode::Fullscreen;
    }

    std::string_view ToString(Mode mode)
    {
        switch (mode)
        {
        case Mode::Fullscreen:
            return "fullscreen";
        case Mode::BorderlessFullscreen:
            return "borderless-fullscreen";
        case Mode::BorderlessWindowed:
            return "borderless-windowed";
        case Mode::Windowed:
            return "windowed";
        }
        return "fullscreen";
    }

    void Initialize(IDirect3DDevice9* device, HWND hwnd, std::string_view configuredMode)
    {
        if (g_initialized || hwnd == nullptr)
        {
            return;
        }

        g_hwnd = hwnd;
        g_device = device;
        g_originalStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
        g_originalExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        CaptureRenderSize(device, hwnd);
        g_initialized = true;
        InstallClipCursorFix();

        const Mode mode = FromString(configuredMode);
        g_current = mode;
        spdlog::info("[display] initialized mode={} hwnd=0x{:X} render={}x{} style=0x{:X} t=+{}ms",
                     ToString(mode),
                     reinterpret_cast<std::uintptr_t>(hwnd),
                     g_renderWidth,
                     g_renderHeight,
                     static_cast<std::uintptr_t>(g_originalStyle),
                     AltairFix::Logging::ElapsedMilliseconds());
        ApplyMode(mode);
    }

    void Apply(Mode mode)
    {
        g_current = mode;
        ApplyMode(mode);
    }

    void Select(Mode mode)
    {
        const bool wasNative = g_current == Mode::BorderlessFullscreen;
        Apply(mode);
        if (wasNative != (g_current == Mode::BorderlessFullscreen))
        {
            g_pendingBackbufferSync = true;
        }
    }

    void ApplyPendingBackbufferSync()
    {
        if (!g_pendingBackbufferSync)
        {
            return;
        }

        g_pendingBackbufferSync = false;
        SyncBackbuffer();
    }

    bool IsBorderlessFullscreen()
    {
        return g_initialized && g_current == Mode::BorderlessFullscreen;
    }

    bool MonitorResolution(std::uint32_t& width, std::uint32_t& height)
    {
        if (g_hwnd == nullptr || IsWindow(g_hwnd) == FALSE)
        {
            return false;
        }

        const Monitor monitor = MonitorBounds(g_hwnd);
        if (monitor.full.width <= 0 || monitor.full.height <= 0)
        {
            return false;
        }

        width = static_cast<std::uint32_t>(monitor.full.width);
        height = static_cast<std::uint32_t>(monitor.full.height);
        return true;
    }

    void Refresh()
    {
        ApplyMode(g_current);
    }

    void OnFocusGained()
    {
        RECT clip{};
        if (WindowClipRect(clip))
        {
            ClipCursor(&clip);
            spdlog::debug("[display] clip cursor set left={} top={} right={} bottom={}", clip.left, clip.top, clip.right, clip.bottom);
        }
    }

    void OnFocusLost()
    {
        ClipCursor(nullptr);
    }

    void OnDeviceReset(IDirect3DDevice9* device)
    {
        if (!g_initialized)
        {
            return;
        }

        CaptureRenderSize(device, g_hwnd);
        spdlog::info("[display] device reset observed render={}x{} mode={}", g_renderWidth, g_renderHeight, ToString(g_current));
        ApplyMode(g_current);
    }

    Mode Current()
    {
        return g_current;
    }

    bool IsInitialized()
    {
        return g_initialized;
    }

    int RenderWidth()
    {
        return g_renderWidth;
    }

    int RenderHeight()
    {
        return g_renderHeight;
    }
} // namespace AltairFix::UI::DisplayMode
