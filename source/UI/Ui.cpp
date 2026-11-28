#include "UI/Ui.h"

#include "Config/Config.h"
#include "Game/BackgroundAudio.h"
#include "Game/BackgroundRender.h"
#include "Game/ControllerFixes.h"
#include "Game/CpuCoreLimit.h"
#include "Game/GraphicsTweaks.h"
#include "Game/IntroSkip.h"
#include "Game/PhysicsFix.h"
#include "Game/RendererHook.h"
#include "Game/TelemetryBlock.h"
#include "Logging/Logging.h"
#include "Paths/Paths.h"
#include "UI/DisplayMode.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace AltairFix::UI
{
    namespace
    {
        ImGuiWindowFlags WelcomeWindowFlags()
        {
            std::uint32_t flags = 0;
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoDecoration);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_AlwaysAutoResize);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoSavedSettings);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoFocusOnAppearing);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoNav);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoInputs);
            flags |= static_cast<std::uint32_t>(ImGuiWindowFlags_NoMove);
            return static_cast<ImGuiWindowFlags>(flags);
        }

        void DrawDisplayTab()
        {
            ImGui::Text("Render resolution: %dx%d", DisplayMode::RenderWidth(), DisplayMode::RenderHeight());
            ImGui::Separator();

            constexpr std::array<const char*, 4> labels = {
                "Fullscreen",
                "Borderless Fullscreen",
                "Borderless Windowed",
                "Windowed",
            };

            int selected = static_cast<int>(DisplayMode::Current());
            if (ImGui::Combo("Window Style", &selected, labels.data(), static_cast<int>(labels.size())))
            {
                const auto mode = static_cast<DisplayMode::Mode>(selected);
                DisplayMode::Select(mode);
                const bool saved = AltairFix::Config::SetText("display", "mode", DisplayMode::ToString(mode));
                spdlog::info("[display] mode selected={} saved={} t=+{}ms", DisplayMode::ToString(mode), saved, Logging::ElapsedMilliseconds());
            }

            ImGui::Separator();
            ImGui::TextDisabled("Borderless Fullscreen renders at native monitor resolution.");
            ImGui::TextDisabled("Other modes use the in-game render resolution.");
        }

        void DrawFixesTab()
        {
            ImGui::Text("CPU cores: %u (game sees %u)",
                        static_cast<unsigned int>(Game::GetActualProcessorCount()),
                        static_cast<unsigned int>(Game::GetEffectiveProcessorCount()));
            bool limitCores = Game::IsCpuCoreLimitEnabled();
            if (ImGui::Checkbox("Limit CPU cores to 31", &limitCores))
            {
                Game::SetCpuCoreLimitEnabled(limitCores);
                const bool saved = AltairFix::Config::SetBool("fixes", "cpu_core_limit", limitCores);
                spdlog::info("[cpu] core limit toggled enabled={} saved={} t=+{}ms", limitCores, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::TextDisabled("Must be enabled before launch for the startup check.");

            ImGui::Separator();
            bool rendererGuard = Game::IsRendererCrashGuardEnabled();
            if (ImGui::Checkbox("Guard renderer cleanup crash", &rendererGuard))
            {
                Game::SetRendererCrashGuardEnabled(rendererGuard);
                const bool saved = AltairFix::Config::SetBool("fixes", "renderer_crash_guard", rendererGuard);
                spdlog::info("[renderer] cleanup guard toggled enabled={} saved={} t=+{}ms", rendererGuard, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::TextDisabled("Changes apply now and are saved to AltairFix.toml.");

            ImGui::Separator();
            bool renderUnfocused = Game::IsRenderUnfocused();
            if (ImGui::Checkbox("Render when unfocused", &renderUnfocused))
            {
                Game::SetRenderUnfocused(renderUnfocused);
                const bool saved = AltairFix::Config::SetBool("fixes", "render_unfocused", renderUnfocused);
                spdlog::info("[render] unfocused toggled enabled={} saved={} t=+{}ms", renderUnfocused, saved, Logging::ElapsedMilliseconds());
            }

            bool muteBackground = Game::IsMuteAudioInBackground();
            if (ImGui::Checkbox("Mute audio in background", &muteBackground))
            {
                Game::SetMuteAudioInBackground(muteBackground);
                const bool saved = AltairFix::Config::SetBool("fixes", "mute_audio_background", muteBackground);
                spdlog::info("[audio] background mute toggled enabled={} saved={} t=+{}ms", muteBackground, saved, Logging::ElapsedMilliseconds());
            }

            constexpr std::array<const char*, 3> telemetryLabels = {"Off", "DNS", "Flag"};
            int telemetry = static_cast<int>(Game::Current());
            if (ImGui::Combo("Telemetry", &telemetry, telemetryLabels.data(), static_cast<int>(telemetryLabels.size())))
            {
                const auto mode = static_cast<Game::Mode>(telemetry);
                Game::SetMode(mode);
                const bool saved = AltairFix::Config::SetText("fixes", "telemetry_mode", Game::ToString(mode));
                spdlog::info("[telemetry] mode selected={} saved={} t=+{}ms", Game::ToString(mode), saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip(
                "Off: no blocking.\nDNS: fail gconnect.ubi.com lookups only.\nFlag: set the game's /notracking flag (also disables analytics).");

            bool skipIntro = Game::IntroSkip::IsEnabled();
            if (ImGui::Checkbox("Skip intro videos", &skipIntro))
            {
                Game::IntroSkip::SetEnabled(skipIntro);
                const bool saved = AltairFix::Config::SetBool("fixes", "skip_intro", skipIntro);
                spdlog::info("[intro] skip toggled enabled={} saved={} t=+{}ms", skipIntro, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Skips the .bik movies played on startup and goes straight to the main menu.");

            constexpr std::array<const char*, 2> physicsLabels = {
                "Off",
                "Frame Pacer (60 FPS)",
            };
            int physics = static_cast<int>(Game::PhysicsFix::Current());
            if (ImGui::Combo("Physics Fix", &physics, physicsLabels.data(), static_cast<int>(physicsLabels.size())))
            {
                const auto mode = static_cast<Game::PhysicsFix::Mode>(physics);
                Game::PhysicsFix::SetMode(mode);
                const bool saved = AltairFix::Config::SetText("fixes", "physics_mode", Game::PhysicsFix::ToString(mode));
                spdlog::info("[physics] mode selected={} saved={} t=+{}ms", Game::PhysicsFix::ToString(mode), saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Off: no fix.\nFrame Pacer: caps rendering at 60 FPS so the game's built-in physics floor stops firing.");

            ImGui::Separator();

            bool xinput = Game::ControllerFixes::IsXInputEnabled();
            if (ImGui::Checkbox("XInput controllers", &xinput))
            {
                Game::ControllerFixes::SetXInputEnabled(xinput);
                const bool saved = AltairFix::Config::SetBool("fixes", "xinput_controllers", xinput);
                spdlog::info("[input] xinput toggled enabled={} saved={} t=+{}ms", xinput, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Adds XInput pads for connected controllers using the game's own pad objects.");

            bool hotplug = Game::ControllerFixes::IsHotplugEnabled();
            if (ImGui::Checkbox("Controller hotplug", &hotplug))
            {
                Game::ControllerFixes::SetHotplugEnabled(hotplug);
                const bool saved = AltairFix::Config::SetBool("fixes", "controller_hotplug", hotplug);
                spdlog::info("[input] hotplug toggled enabled={} saved={} t=+{}ms", hotplug, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Scans XInput ports every frame and adds controllers connected after startup.");

            bool ps3 = Game::ControllerFixes::IsPs3Controls();
            if (ImGui::Checkbox("PS3-style controls", &ps3))
            {
                Game::ControllerFixes::SetPs3Controls(ps3);
                const bool saved = AltairFix::Config::SetBool("fixes", "ps3_controls", ps3);
                spdlog::info("[input] PS3 controls toggled enabled={} saved={} t=+{}ms", ps3, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Swaps trigger and bumper controls to the PS3 layout.");
        }

        void PersistGraphics(const Game::GraphicsTweaks::Settings& settings)
        {
            (void)Config::SetText("graphics", "distance_lod", std::to_string(settings.distanceLod));
            (void)Config::SetText("graphics", "max_npcs", std::to_string(settings.maxNpcs));
            (void)Config::SetText("graphics", "shadow_distance", std::to_string(settings.shadowDistance));
            (void)Config::SetText("graphics", "cull_small", std::to_string(settings.cullSmall));
            (void)Config::SetText("graphics", "cull_medium", std::to_string(settings.cullMedium));
            (void)Config::SetText("graphics", "shadow_size", std::to_string(settings.shadowSize));
            (void)Config::SetBool("graphics", "msaa_all_resolutions", settings.msaaAllResolutions);
        }

        void DrawGraphicsTab()
        {
            auto settings = Game::GraphicsTweaks::Current();

            if (ImGui::SliderInt("Distance LOD", &settings.distanceLod, 0, 8))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] distance_lod={}", settings.distanceLod);
            }
            ImGui::SetItemTooltip("Level of detail distance (0-8). Higher values show distant detail farther out.");

            if (ImGui::SliderInt("Max NPCs", &settings.maxNpcs, 60, 200))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] max_npcs={}", settings.maxNpcs);
            }
            ImGui::SetItemTooltip("Maximum NPC count. Values above the original 105 limit are experimental.");

            if (ImGui::SliderInt("Shadow Distance", &settings.shadowDistance, 0, 4))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] shadow_distance={}", settings.shadowDistance);
            }
            ImGui::SetItemTooltip("Shadow distance level (0-4). Values above 4 remove all shadows.");

            if (ImGui::SliderFloat("Small cull modifier", &settings.cullSmall, 1.0F, 2.0F, "%.2f"))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] cull_small={:.2f}", settings.cullSmall);
            }
            ImGui::SetItemTooltip("Divides small-object cull distances; higher values show more small objects.");

            if (ImGui::SliderFloat("Medium cull modifier", &settings.cullMedium, 1.0F, 2.0F, "%.2f"))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] cull_medium={:.2f}", settings.cullMedium);
            }
            ImGui::SetItemTooltip("Divides medium-object cull distances; higher values show more medium objects.");

            constexpr std::array<int, 6> shadowSizes = {512, 640, 768, 1024, 2048, 4096};
            int shadowIndex = 0;
            const int* const found = std::ranges::find(shadowSizes, settings.shadowSize);
            if (found != shadowSizes.end())
            {
                shadowIndex = static_cast<int>(std::distance(shadowSizes.begin(), found));
            }

            if (ImGui::Combo("Shadow Resolution",
                             &shadowIndex,
                             "512\0"
                             "640\0"
                             "768\0"
                             "1024\0"
                             "2048\0"
                             "4096\0"))
            {
                settings.shadowSize = shadowSizes[static_cast<std::size_t>(shadowIndex)];
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] shadow_size={}", settings.shadowSize);
            }
            ImGui::SetItemTooltip("Shadow map size. 2048/4096 are experimental and may not be fully applied by the game.");

            if (ImGui::Checkbox("MSAA at all resolutions", &settings.msaaAllResolutions))
            {
                Game::GraphicsTweaks::Apply(settings);
                PersistGraphics(settings);
                spdlog::info("[graphics] msaa_all_resolutions={}", settings.msaaAllResolutions);
            }
            ImGui::SetItemTooltip("Removes the resolution gate that disables MSAA. Set Multisampling in the game's options.");
        }
    } // namespace

    void Draw(Game::Renderer renderer, bool* visible)
    {
        if (!ImGui::Begin("AltairFix", visible))
        {
            ImGui::End();
            return;
        }

        if (ImGui::BeginTabBar("AltairFixTabs"))
        {
            if (ImGui::BeginTabItem("General"))
            {
                ImGui::Text("DirectX version: %s", Game::GetDirectXVersionLabel(renderer));
                ImGui::Text("Detected from: executable import table");
                ImGui::Text("Runtime: Direct3D 9 device active");
                ImGui::Separator();
                ImGui::Text("AltairFix %s", ALTAIRFIX_VERSION);
                ImGui::TextDisabled("Insert toggles this window.");
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Fixes"))
            {
                DrawFixesTab();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Graphics"))
            {
                DrawGraphicsTab();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Display"))
            {
                DrawDisplayTab();
                ImGui::EndTabItem();
            }

#ifndef NDEBUG
            if (ImGui::BeginTabItem("Log"))
            {
                static std::string logText = "Press Refresh to load the log.\n";
                static bool autoRefresh = true;
                static double lastRefresh = 0.0;
                const double now = ImGui::GetTime();
                if (ImGui::Button("Refresh") || (autoRefresh && now - lastRefresh >= 1.0))
                {
                    logText = AltairFix::Logging::ReadLogTail(200);
                    lastRefresh = now;
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto-refresh", &autoRefresh);

                const auto logPath = AltairFix::Logging::GetLogPath();
                ImGui::TextDisabled("Log: %s", AltairFix::Paths::ToUtf8(logPath.wstring()).c_str());
                ImGui::BeginChild("LogView", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
                ImGui::TextUnformatted(logText.c_str());
                if (autoRefresh)
                {
                    ImGui::SetScrollY(ImGui::GetScrollMaxY());
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
#endif

            ImGui::EndTabBar();
        }
        ImGui::End();
    }

    void DrawWelcomeNotification(Game::Renderer renderer, float alpha)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.DisplaySize.x <= 0.0F || io.DisplaySize.y <= 0.0F)
        {
            return;
        }

        constexpr float kMargin = 18.0F;
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - kMargin, kMargin), ImGuiCond_Always, ImVec2(1.0F, 0.0F));
        ImGui::SetNextWindowBgAlpha(0.88F);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);

        const ImGuiWindowFlags flags = WelcomeWindowFlags();
        if (ImGui::Begin("##AltairFixLoaded", nullptr, flags))
        {
            ImGui::TextUnformatted("AltairFix");
            ImGui::SameLine();
            ImGui::TextDisabled("%s", ALTAIRFIX_VERSION);
            ImGui::SameLine();
            ImGui::TextDisabled("| %s", Game::GetDirectXVersionLabel(renderer));
            ImGui::TextColored(ImVec4(0.45F, 0.85F, 0.55F, 1.0F), "Mod loaded successfully");
            ImGui::TextDisabled("Insert toggles this menu");
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
} // namespace AltairFix::UI
