/// @file GraphicsTweaks.h
/// @brief Runtime graphics sliders: LOD, NPCs, shadows and MSAA.

#ifndef ALTAIRFIX_GAME_GRAPHICSTWEAKS_H
#define ALTAIRFIX_GAME_GRAPHICSTWEAKS_H

namespace AltairFix::Game::GraphicsTweaks
{
    struct Settings
    {
        int distanceLod = 5;
        int maxNpcs = 105;
        int shadowDistance = 4;
        float cullSmall = 1.0F;
        float cullMedium = 1.0F;
        int shadowSize = 1024;
        bool msaaAllResolutions = false;
    };

    /// @brief Stores and applies a full set of graphics tweaks immediately.
    void Apply(const Settings& settings);

    /// @brief Returns the currently applied settings.
    [[nodiscard]] Settings Current();

    /// @brief Reapplies field values so the game's options UI cannot clobber them.
    void Refresh();

    /// @brief Logs the applied settings once logging is available.
    void LogStatus();
} // namespace AltairFix::Game::GraphicsTweaks

#endif // ALTAIRFIX_GAME_GRAPHICSTWEAKS_H
