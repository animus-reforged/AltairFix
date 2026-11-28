/// @file BackgroundAudio.h
/// @brief Mutes the game's WASAPI audio session while the window is unfocused.

#ifndef ALTAIRFIX_GAME_BACKGROUNDAUDIO_H
#define ALTAIRFIX_GAME_BACKGROUNDAUDIO_H

namespace AltairFix::Game
{
    /// @brief Enables or disables muting while the game is in the background.
    void SetMuteAudioInBackground(bool enabled);

    /// @brief Returns whether background muting is enabled.
    [[nodiscard]] bool IsMuteAudioInBackground();

    /// @brief Restores audio when the game window gains focus.
    void OnAudioFocusGained();

    /// @brief Mutes audio when the game window loses focus and the option is on.
    void OnAudioFocusLost();
} // namespace AltairFix::Game

#endif // ALTAIRFIX_GAME_BACKGROUNDAUDIO_H
