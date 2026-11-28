/// @file RendererHook.h
/// @brief SafetyHook integration for renderer detection and crash guards.
///
/// The executable import table identifies the DX9 or DX10 build before the game
/// creates a device. This module adds a safetyhook inline hook to the matching
/// device creation API so the first call confirms the runtime renderer and
/// provides a ready hook point for future renderer work. It also guards a
/// known null-pointer crash in the retail DX9 renderer reset path.

#ifndef ALTAIRFIX_GAME_RENDERERHOOK_H
#define ALTAIRFIX_GAME_RENDERERHOOK_H

#include "Game/Executable.h"

#include <cstdint>

namespace AltairFix::Game
{
    /// @brief Hooks the detected renderer's device creation function.
    ///
    /// Installs a safetyhook inline hook on @c Direct3DCreate9 for DX9 or
    /// @c D3D10CreateDevice for DX10. The hook logs the first device creation
    /// call and forwards to the original function unchanged.
    ///
    /// @param renderer Renderer detected from the executable import table.
    ///
    /// @note Call this after @c DLL_PROCESS_ATTACH has returned so safetyhook
    ///       does not suspend threads while the loader lock is held. DllMain
    ///       starts a worker thread for that reason.
    /// @note Installed hooks live for the process lifetime; the mod does not
    ///       support unloading a hooked ASI.
    void InstallRendererConfirmationHook(Renderer renderer);

    /// @brief Guards a known DX9 renderer cleanup crash in the retail game.
    ///
    /// The renderer reset path computes `renderer->display + 0x670` and stores
    /// it in a display cleanup slot without checking whether `display` is null.
    /// When it is null, the cleanup later treats 0x670 as an object pointer and
    /// faults. This guard turns the bogus store into a null store, clears the
    /// slot's active flag, and skips the cleanup loop entirely when its count is
    /// implausible for a display container.
    ///
    /// The hooks are signature-gated and do nothing on unknown builds.
    ///
    /// @param renderer Renderer detected from the executable import table.
    ///
    /// @note Call this after @c DLL_PROCESS_ATTACH has returned for the same
    ///       loader-lock reasons as @c InstallRendererConfirmationHook.
    void InstallRendererDisplayCleanupGuard(Renderer renderer);

    /// @brief Returns whether the display cleanup guards are active.
    [[nodiscard]] bool IsRendererCrashGuardEnabled();

    /// @brief Enables or disables the display cleanup guards at runtime.
    void SetRendererCrashGuardEnabled(bool enabled);

    /// @brief Reads the resolution currently selected in the game's display options.
    ///
    /// @param width Receives the selected width, or 0 when unavailable.
    /// @param height Receives the selected height, or 0 when unavailable.
    /// @return @c true when the values are plausible and were returned.
    [[nodiscard]] bool GetConfiguredResolution(std::uint32_t& width, std::uint32_t& height);
} // namespace AltairFix::Game

#endif // ALTAIRFIX_GAME_RENDERERHOOK_H
