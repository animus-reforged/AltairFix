/// @file IntroSkip.h
/// @brief Startup intro-video skip applied before WinMain runs.

#ifndef ALTAIRFIX_GAME_INTROSKIP_H
#define ALTAIRFIX_GAME_INTROSKIP_H

namespace AltairFix::Game::IntroSkip
{
    /// @brief Enables or disables skipping the startup .bik movies.
    void SetEnabled(bool enabled);

    /// @brief Returns whether intro skipping is enabled.
    [[nodiscard]] bool IsEnabled();

    /// @brief Installs the startup-check hook once, from a worker thread.
    void InstallIntroSkip();

    /// @brief Logs the applied setting once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::IntroSkip

#endif // ALTAIRFIX_GAME_INTROSKIP_H
