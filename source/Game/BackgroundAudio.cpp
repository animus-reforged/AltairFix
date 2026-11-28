// Emit the WASAPI GUIDs in this translation unit; MinGW's uuid library does
// not provide the audio session GUIDs.
#define INITGUID
#include "Game/BackgroundAudio.h"

#include "Logging/Logging.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <spdlog/spdlog.h>
#include <windows.h>

namespace
{
    /// Simple volume of the game's default WASAPI session.
    ISimpleAudioVolume* g_volume = nullptr;

    /// Whether the option is enabled at runtime.
    bool g_enabled = false;

    /// Last focus state reported by the window subclass.
    bool g_focused = true;

    /// Whether this session is currently muted by AltairFix.
    bool g_muted = false;

    /// Whether initialization was already attempted and failed.
    bool g_initializationFailed = false;

    /// @brief Resolves the game's default render session volume once.
    [[nodiscard]] bool EnsureVolume()
    {
        if (g_volume != nullptr)
        {
            return true;
        }
        if (g_initializationFailed)
        {
            return false;
        }

        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com) && com != RPC_E_CHANGED_MODE)
        {
            spdlog::warn("[audio] COM init failed hr=0x{:08X}", static_cast<std::uint32_t>(com));
            g_initializationFailed = true;
            return false;
        }

        IMMDeviceEnumerator* enumerator = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr) || enumerator == nullptr)
        {
            spdlog::warn("[audio] device enumerator failed hr=0x{:08X}", static_cast<std::uint32_t>(hr));
            g_initializationFailed = true;
            return false;
        }

        IMMDevice* device = nullptr;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
        enumerator->Release();
        if (FAILED(hr) || device == nullptr)
        {
            spdlog::warn("[audio] default render endpoint failed hr=0x{:08X}", static_cast<std::uint32_t>(hr));
            g_initializationFailed = true;
            return false;
        }

        IAudioSessionManager* manager = nullptr;
        hr = device->Activate(IID_IAudioSessionManager, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&manager));
        device->Release();
        if (FAILED(hr) || manager == nullptr)
        {
            spdlog::warn("[audio] session manager failed hr=0x{:08X}", static_cast<std::uint32_t>(hr));
            g_initializationFailed = true;
            return false;
        }

        hr = manager->GetSimpleAudioVolume(nullptr, 0, &g_volume);
        manager->Release();
        if (FAILED(hr) || g_volume == nullptr)
        {
            spdlog::warn("[audio] simple audio volume failed hr=0x{:08X}", static_cast<std::uint32_t>(hr));
            g_initializationFailed = true;
            return false;
        }

        spdlog::info("[audio] session volume available t=+{}ms", AltairFix::Logging::ElapsedMilliseconds());
        return true;
    }

    /// @brief Sets the mute state, recording failures once per attempt.
    void SetMuted(bool muted)
    {
        if (g_muted == muted)
        {
            return;
        }

        if (!EnsureVolume())
        {
            return;
        }

        const HRESULT hr = g_volume->SetMute(muted ? TRUE : FALSE, nullptr);
        if (FAILED(hr))
        {
            spdlog::warn("[audio] set mute failed muted={} hr=0x{:08X}", muted, static_cast<std::uint32_t>(hr));
            return;
        }

        g_muted = muted;
        spdlog::info("[audio] mute changed muted={}", muted);
    }
} // namespace

namespace AltairFix::Game
{
    void SetMuteAudioInBackground(bool enabled)
    {
        g_enabled = enabled;
        spdlog::info("[audio] background mute toggled enabled={} focused={}", enabled, g_focused);
        if (!enabled)
        {
            SetMuted(false);
        }
        else if (!g_focused)
        {
            SetMuted(true);
        }
    }

    bool IsMuteAudioInBackground()
    {
        return g_enabled;
    }

    void OnAudioFocusGained()
    {
        g_focused = true;
        SetMuted(false);
    }

    void OnAudioFocusLost()
    {
        g_focused = false;
        if (g_enabled)
        {
            SetMuted(true);
        }
    }
} // namespace AltairFix::Game
