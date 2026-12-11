/// @file Config.h
/// @brief TOML configuration loaded from beside the ASI.
///
/// AltairFix reads @c AltairFix.toml from the same directory as the loaded ASI.
/// When the file is missing it is created with the defaults below, so a fresh
/// installation has a documented configuration to edit. Missing tables or keys
/// keep their defaults, which allows partial files to remain valid.

#ifndef ALTAIRFIX_CONFIG_CONFIG_H
#define ALTAIRFIX_CONFIG_CONFIG_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <filesystem>
#include <string>
#include <string_view>

#ifndef ALTAIRFIX_VERSION
#define ALTAIRFIX_VERSION "0.0.0"
#endif

namespace AltairFix::Config
{
    /// Lowest accepted value for @c debug.log_level (trace).
    constexpr int MIN_LOG_LEVEL = 0;

    /// Highest accepted value for @c debug.log_level (off).
    constexpr int MAX_LOG_LEVEL = 6;

    /// Default logging verbosity (info), matching the legacy INI.
    constexpr int DEFAULT_LOG_LEVEL = 2;

    /// Default state for @c debug.enable_logging.
    constexpr bool DEFAULT_ENABLE_LOGGING = true;

    /// Default state for @c fixes.renderer_crash_guard.
    constexpr bool DEFAULT_RENDERER_CRASH_GUARD = true;

    /// Default state for @c fixes.cpu_core_limit.
    constexpr bool DEFAULT_CPU_CORE_LIMIT = true;

    /// Default state for @c fixes.render_unfocused.
    constexpr bool DEFAULT_RENDER_UNFOCUSED = false;

    /// Default state for @c fixes.mute_audio_background.
    constexpr bool DEFAULT_MUTE_AUDIO_BACKGROUND = false;

    /// Default value for @c fixes.telemetry_mode.
    constexpr const char* DEFAULT_TELEMETRY_MODE = "off";

    /// Defaults for the @c [graphics] table.
    constexpr int DEFAULT_DISTANCE_LOD = 5;
    constexpr int DEFAULT_MAX_NPCS = 105;
    constexpr int DEFAULT_SHADOW_DISTANCE = 4;
    constexpr float DEFAULT_CULL_SMALL = 1.0F;
    constexpr float DEFAULT_CULL_MEDIUM = 1.0F;
    constexpr int DEFAULT_SHADOW_SIZE = 1024;
    constexpr bool DEFAULT_MSAA_ALL_RESOLUTIONS = false;

    /// Default state for @c fixes.skip_intro.
    constexpr bool DEFAULT_SKIP_INTRO = false;

    /// Default value for @c fixes.physics_mode.
    constexpr const char* DEFAULT_PHYSICS_MODE = "off";

    /// Default state for @c fixes.xinput_controllers.
    constexpr bool DEFAULT_XINPUT_CONTROLLERS = false;

    /// Default state for @c fixes.controller_hotplug.
    constexpr bool DEFAULT_CONTROLLER_HOTPLUG = false;

    /// Default state for @c fixes.ps3_controls.
    constexpr bool DEFAULT_PS3_CONTROLS = false;

    /// Default state for @c fixes.achievement_toasts.
    constexpr bool DEFAULT_ACHIEVEMENT_TOASTS = false;

    /// Default state for @c fixes.achievement_defender_fix.
    constexpr bool DEFAULT_ACHIEVEMENT_DEFENDER_FIX = false;

    /// Default window mode for @c [display].
    constexpr const char* DEFAULT_DISPLAY_MODE = "fullscreen";

    /// Contents of the @c [metadata] table.
    struct Metadata
    {
        /// Mod version recorded in the configuration file. Informational.
        std::string version = ALTAIRFIX_VERSION;
    };

    /// Contents of the @c [debug] table.
    struct Debug
    {
        /// Whether file logging is enabled.
        bool enableLogging = DEFAULT_ENABLE_LOGGING;

        /// Verbosity from @c MIN_LOG_LEVEL (trace) to @c MAX_LOG_LEVEL (off).
        int logLevel = DEFAULT_LOG_LEVEL;
    };

    /// Contents of the @c [fixes] table.
    struct Fixes
    {
        /// Whether to guard the known DX9 renderer cleanup crash.
        bool rendererCrashGuard = DEFAULT_RENDERER_CRASH_GUARD;

        /// Whether to report at most 31 CPU cores to the game.
        bool cpuCoreLimit = DEFAULT_CPU_CORE_LIMIT;

        /// Whether the game keeps rendering while its window is unfocused.
        bool renderUnfocused = DEFAULT_RENDER_UNFOCUSED;

        /// Whether game audio is muted while the window is unfocused.
        bool muteAudioBackground = DEFAULT_MUTE_AUDIO_BACKGROUND;

        /// Telemetry blocking mode: off, dns or flag.
        std::string telemetryMode = DEFAULT_TELEMETRY_MODE;

        /// Whether the startup .bik movies are skipped.
        bool skipIntro = DEFAULT_SKIP_INTRO;

        /// High-FPS physics fix: off, pacer, leap or variable.
        std::string physicsMode = DEFAULT_PHYSICS_MODE;

        /// Whether XInput controller pads are enabled at runtime.
        bool xinputControllers = DEFAULT_XINPUT_CONTROLLERS;

        /// Whether newly connected controllers are detected each frame.
        bool controllerHotplug = DEFAULT_CONTROLLER_HOTPLUG;

        /// Whether PS3-style trigger/bumper controls are applied.
        bool ps3Controls = DEFAULT_PS3_CONTROLS;

        /// Whether completed achievements are shown as overlay toasts.
        bool achievementToasts = DEFAULT_ACHIEVEMENT_TOASTS;

        /// Whether the Defender of the People event fix is applied.
        bool achievementDefenderFix = DEFAULT_ACHIEVEMENT_DEFENDER_FIX;
    };

    /// Contents of the @c [graphics] table.
    struct Graphics
    {
        int distanceLod = DEFAULT_DISTANCE_LOD;
        int maxNpcs = DEFAULT_MAX_NPCS;
        int shadowDistance = DEFAULT_SHADOW_DISTANCE;
        float cullSmall = DEFAULT_CULL_SMALL;
        float cullMedium = DEFAULT_CULL_MEDIUM;
        int shadowSize = DEFAULT_SHADOW_SIZE;
        bool msaaAllResolutions = DEFAULT_MSAA_ALL_RESOLUTIONS;
    };

    /// Contents of the @c [display] table.
    struct Display
    {
        /// One of fullscreen, borderless-fullscreen, borderless-windowed, windowed.
        std::string mode = DEFAULT_DISPLAY_MODE;
    };

    /// All settings exposed by @c AltairFix.toml.
    struct Settings
    {
        Metadata metadata;
        Debug debug;
        Fixes fixes;
        Graphics graphics;
        Display display;
    };

    /// Outcome of loading @c AltairFix.toml.
    struct LoadResult
    {
        /// Parsed settings. Missing or invalid values keep their defaults.
        Settings settings;

        /// Resolved configuration path, or empty when the ASI path failed.
        std::filesystem::path path;

        /// Non-fatal problem to report after logging is initialized. Empty
        /// when the file was read cleanly.
        std::string warning;

        /// True when the file did not exist and the defaults were written.
        bool createdDefaultFile = false;

        /// True when missing known settings were added to an existing file.
        bool addedMissingDefaults = false;
    };

    /// @brief Loads settings from @c AltairFix.toml next to the ASI.
    ///
    /// Creates the file with documented defaults when it does not exist. A
    /// missing table or key keeps the corresponding default and is written back
    /// to an existing file, so partial files are upgraded while comments and
    /// unknown settings are preserved. A parse or I/O failure leaves settings at
    /// their defaults and fills @c LoadResult::warning.
    ///
    /// @param module ASI module used to locate the configuration file.
    /// @return Parsed settings, the resolved path, and any non-fatal warning.
    [[nodiscard]] LoadResult Load(HMODULE module);

    /// @brief Sets a boolean setting in the configuration file beside the ASI.
    ///
    /// The file is edited in place; other settings and comments are preserved.
    /// Missing tables or keys are added with the given value.
    ///
    /// @param table Table name without brackets.
    /// @param key Key name within the table.
    /// @param value New value to write.
    /// @return @c true when the file was updated successfully.
    [[nodiscard]] bool SetBool(std::string_view table, std::string_view key, bool value);

    /// @brief Reads a string setting from the configuration file beside the ASI.
    /// @return The stored value, or an empty string when unavailable.
    [[nodiscard]] std::string GetText(std::string_view table, std::string_view key);

    /// @brief Sets a string setting, quoting and escaping it as TOML.
    /// @return @c true when the file was updated successfully.
    [[nodiscard]] bool SetText(std::string_view table, std::string_view key, std::string_view value);
} // namespace AltairFix::Config

#endif // ALTAIRFIX_CONFIG_CONFIG_H