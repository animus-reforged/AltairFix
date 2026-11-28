/// @file BackgroundRender.h
/// @brief Keeps the game rendering while its window is not focused.

#ifndef ALTAIRFIX_GAME_BACKGROUNDRENDER_H
#define ALTAIRFIX_GAME_BACKGROUNDRENDER_H

namespace AltairFix::Game
{
    /// @brief Enables or disables rendering while unfocused.
    void SetRenderUnfocused(bool enabled);

    /// @brief Returns whether focus-loss messages should be hidden from the game.
    [[nodiscard]] bool IsRenderUnfocused();
} // namespace AltairFix::Game

#endif // ALTAIRFIX_GAME_BACKGROUNDRENDER_H
