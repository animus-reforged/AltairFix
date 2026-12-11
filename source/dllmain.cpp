/// @file dllmain.cpp
/// @brief ASI entry point for AltairFix.
///
/// Ultimate ASI Loader loads this DLL into the game process. DllMain keeps the
/// loader-lock window short:
///
/// 1. Load AltairFix.toml and detect the DX9 or DX10 executable.
/// 2. Initialize file logging next to the ASI (see Logging/Logging.h).
/// 3. Disable per-thread loader notifications, which the mod does not need.
/// 4. Hand the safetyhook and overlay installers to a worker thread, so thread
///    suspension never runs under the loader lock.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "Config/Config.h"
#include "Game/AchievementToasts.h"
#include "Game/BackgroundAudio.h"
#include "Game/BackgroundRender.h"
#include "Game/ControllerFixes.h"
#include "Game/CpuCoreLimit.h"
#include "Game/Executable.h"
#include "Game/GraphicsTweaks.h"
#include "Game/IntroSkip.h"
#include "Game/PhysicsFix.h"
#include "Game/RendererHook.h"
#include "Game/TelemetryBlock.h"
#include "Game/WindowedDevice.h"
#include "Logging/Logging.h"
#include "Mods/ModLoader.h"
#include "Mods/ModTextureHook.h"
#include "Paths/Paths.h"
#include "UI/Direct3D9Overlay.h"

#include <spdlog/spdlog.h>
#include <windows.h>

namespace
{
    /// Renderer detected during DLL_PROCESS_ATTACH. The hook worker starts after
    /// DllMain releases the loader lock and reads this value.
    AltairFix::Game::Renderer g_detectedRenderer = AltairFix::Game::Renderer::Unknown;

    /// Controller settings are applied from the worker thread, after the game's
    /// allocator and pad manager exist.
    bool g_xinputConfig = false;
    bool g_hotplugConfig = false;
    bool g_ps3Config = false;

    /// Graphics tweaks are applied from the worker thread.
    AltairFix::Game::GraphicsTweaks::Settings g_graphicsConfig{};

    /// @brief Worker-thread entry point that installs the renderer hook and
    ///        the in-game overlay.
    ///
    /// safetyhook suspends other threads while patching code. Running it from
    /// DllMain would do that while the loader lock is held, so the hooks are
    /// installed from a dedicated thread after DllMain returns.
    ///
    /// @param unused Unused thread parameter required by the
    ///               @c LPTHREAD_START_ROUTINE signature.
    /// @return Always 0.
    DWORD WINAPI InstallRendererHook(LPVOID /*unused*/)
    {
        spdlog::info("[core] hook worker started t=+{}ms", AltairFix::Logging::ElapsedMilliseconds());

        // Forge assets such as fonts are read during engine startup, before the
        // DX9 device exists. The early DllMain scan has already prepared forge
        // redirects and patch maps; make sure the import hook is installed and
        // rescan only if initialization was skipped. Texture scanning still
        // waits for the device.
        if (g_detectedRenderer == AltairFix::Game::Renderer::Direct3D9)
        {
            AltairFix::Game::ModLoader::InstallForge();
        }

        AltairFix::Game::LogCpuCoreLimitStatus();
        AltairFix::Game::PhysicsFix::InstallLeapHooks(g_detectedRenderer);
        AltairFix::Game::PhysicsFix::LogStatus();
        AltairFix::Game::ControllerFixes::Install();
        AltairFix::Game::ControllerFixes::SetXInputEnabled(g_xinputConfig);
        AltairFix::Game::ControllerFixes::SetHotplugEnabled(g_hotplugConfig);
        AltairFix::Game::ControllerFixes::SetPs3Controls(g_ps3Config);
        AltairFix::Game::GraphicsTweaks::Apply(g_graphicsConfig);
        AltairFix::Game::GraphicsTweaks::LogStatus();
        AltairFix::Game::ControllerFixes::LogStatus();
        AltairFix::Game::IntroSkip::InstallIntroSkip();
        AltairFix::Game::IntroSkip::LogStatus();
        AltairFix::Game::AchievementToasts::Install(g_detectedRenderer);
        AltairFix::Game::AchievementToasts::LogStatus();
        AltairFix::Game::InstallTelemetryBlock();
        // Force a windowed device before the game creates its window, so the
        // overlay can switch display modes without resetting the device.
        AltairFix::Game::InstallWindowedDeviceHook(g_detectedRenderer);
        AltairFix::Game::InstallRendererConfirmationHook(g_detectedRenderer);

        AltairFix::Game::InstallRendererDisplayCleanupGuard(g_detectedRenderer);
        spdlog::info("[renderer] display cleanup guard enabled={}", AltairFix::Game::IsRendererCrashGuardEnabled());

        if (g_detectedRenderer == AltairFix::Game::Renderer::Direct3D9)
        {
            AltairFix::UI::InstallDirect3D9Overlay(g_detectedRenderer);
        }
        else if (g_detectedRenderer == AltairFix::Game::Renderer::Direct3D10)
        {
            spdlog::info("[overlay] unavailable renderer=Direct3D 10 reason=not-implemented");
        }

        spdlog::info("[core] hook worker complete t=+{}ms", AltairFix::Logging::ElapsedMilliseconds());
        return 0;
    }
} // namespace

/// @brief DLL entry point invoked by Ultimate ASI Loader.
///
/// On @c DLL_PROCESS_ATTACH the function loads @c AltairFix.toml, detects the
/// renderer build, prepares logging, and starts the renderer worker thread.
/// Other notifications are ignored except for @c DLL_PROCESS_DETACH, which
/// flushes and closes the log.
///
/// @param module Module handle of this ASI. It determines where the log file is
///               written.
/// @param reason Loader notification code.
/// @param reserved Reserved by Windows; unused.
/// @return Always @c TRUE so the loader keeps the ASI mapped.
extern "C" BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/)
{
    if (reason == DLL_PROCESS_DETACH)
    {
        // Stop the mod decoder and remove code hooks before the ASI unloads.
        AltairFix::Game::ModLoader::Shutdown();
        AltairFix::Game::ModTextureHook::Shutdown();
        // Flush pending records before the process releases the ASI.
        AltairFix::Logging::Shutdown();
        return TRUE;
    }

    if (reason != DLL_PROCESS_ATTACH)
    {
        return TRUE;
    }

    DisableThreadLibraryCalls(module);

    // Locate the mods directory beside the ASI. Package parsing happens later
    // on the render thread, after the DX9 device exists.
    AltairFix::Game::ModLoader::Initialize(module);

    // Read the configuration first: its [debug] table decides whether and at
    // what verbosity file logging is created.
    const AltairFix::Config::LoadResult config = AltairFix::Config::Load(module);
    const AltairFix::Logging::Options loggingOptions{.enabled = config.settings.debug.enableLogging, .verbosity = config.settings.debug.logLevel};
    const AltairFix::Game::Renderer renderer = AltairFix::Game::DetectRenderer(GetModuleHandleW(nullptr));
    AltairFix::Game::SetRendererCrashGuardEnabled(config.settings.fixes.rendererCrashGuard);
    AltairFix::Game::InstallCpuCoreLimit(config.settings.fixes.cpuCoreLimit);
    AltairFix::Game::SetRenderUnfocused(config.settings.fixes.renderUnfocused);
    AltairFix::Game::SetMuteAudioInBackground(config.settings.fixes.muteAudioBackground);
    AltairFix::Game::SetMode(AltairFix::Game::FromString(config.settings.fixes.telemetryMode));
    AltairFix::Game::IntroSkip::SetEnabled(config.settings.fixes.skipIntro);
    AltairFix::Game::AchievementToasts::SetEnabled(config.settings.fixes.achievementToasts);
    AltairFix::Game::AchievementToasts::SetDefenderEnabled(config.settings.fixes.achievementDefenderFix);
    AltairFix::Game::PhysicsFix::SetMode(AltairFix::Game::PhysicsFix::FromString(config.settings.fixes.physicsMode));
    g_xinputConfig = config.settings.fixes.xinputControllers;
    g_hotplugConfig = config.settings.fixes.controllerHotplug;
    g_ps3Config = config.settings.fixes.ps3Controls;
    g_graphicsConfig.distanceLod = config.settings.graphics.distanceLod;
    g_graphicsConfig.maxNpcs = config.settings.graphics.maxNpcs;
    g_graphicsConfig.shadowDistance = config.settings.graphics.shadowDistance;
    g_graphicsConfig.cullSmall = config.settings.graphics.cullSmall;
    g_graphicsConfig.cullMedium = config.settings.graphics.cullMedium;
    g_graphicsConfig.shadowSize = config.settings.graphics.shadowSize;
    g_graphicsConfig.msaaAllResolutions = config.settings.graphics.msaaAllResolutions;

    // Open the log before any other work so early failures and the exact ASI
    // location are captured for support reports.
    const bool loggingReady = AltairFix::Logging::Initialize(module, loggingOptions);
    if (loggingReady)
    {
        const std::string configPath = config.path.empty() ? "<unresolved>" : AltairFix::Paths::ToUtf8(config.path.wstring());
        spdlog::info("[core] AltairFix {} attached t=+{}ms", config.settings.metadata.version, AltairFix::Logging::ElapsedMilliseconds());
        spdlog::info("[config] path={} file_version={} defaults_created={} missing_defaults_added={} logging={} log_level={} renderer_crash_guard={} "
                     "cpu_core_limit={} render_unfocused={} mute_audio_background={} telemetry_mode={} skip_intro={} physics_mode={} "
                     "xinput_controllers={} controller_hotplug={} ps3_controls={} achievement_toasts={} achievement_defender_fix={} display_mode={}",
                     configPath,
                     config.settings.metadata.version,
                     config.createdDefaultFile,
                     config.addedMissingDefaults,
                     config.settings.debug.enableLogging,
                     config.settings.debug.logLevel,
                     config.settings.fixes.rendererCrashGuard,
                     config.settings.fixes.cpuCoreLimit,
                     config.settings.fixes.renderUnfocused,
                     config.settings.fixes.muteAudioBackground,
                     config.settings.fixes.telemetryMode,
                     config.settings.fixes.skipIntro,
                     config.settings.fixes.physicsMode,
                     config.settings.fixes.xinputControllers,
                     config.settings.fixes.controllerHotplug,
                     config.settings.fixes.ps3Controls,
                     config.settings.fixes.achievementToasts,
                     config.settings.fixes.achievementDefenderFix,
                     config.settings.display.mode);
        if (config.addedMissingDefaults)
        {
            spdlog::info("[config] added missing default settings path={}", configPath);
        }
        if (!config.warning.empty())
        {
            spdlog::warn("[config] warning={}", config.warning);
        }
        spdlog::info("[renderer] detected name={} dx={} source=executable-import-table",
                     AltairFix::Game::GetRendererName(renderer),
                     AltairFix::Game::GetDirectXVersionLabel(renderer));
        if (renderer == AltairFix::Game::Renderer::Unknown)
        {
            spdlog::warn("[renderer] detection failed; version-specific features disabled");
        }
        spdlog::debug("[config] debug logging active level={}", config.settings.debug.logLevel);
    }

    if (renderer == AltairFix::Game::Renderer::Direct3D9)
    {
        // Forge redirects and unpacked patch maps must be ready before the game
        // opens its first archive. The scan is limited to `.forge` packages and
        // their resource directories, then patches the CreateFileA import.
        AltairFix::Game::ModLoader::InitializeForgeRedirects();
    }

    if (renderer != AltairFix::Game::Renderer::Unknown)
    {
        // SafetyHook is installed after DllMain releases the loader lock.
        g_detectedRenderer = renderer;
        HANDLE hookThread = CreateThread(nullptr, 0, InstallRendererHook, nullptr, 0, nullptr);
        if (hookThread != nullptr)
        {
            CloseHandle(hookThread);
        }
        else if (loggingReady)
        {
            const DWORD error = GetLastError();
            spdlog::error("[core] hook worker thread creation failed win32=0x{:08X} ({})", error, AltairFix::Logging::Win32ErrorMessage(error));
        }
    }

    return TRUE;
}