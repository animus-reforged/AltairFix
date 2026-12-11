#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "UI/Ui.h"

#include "Config/Config.h"
#include "Game/AchievementToasts.h"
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
#include "Mods/ModLoader.h"
#include "Paths/Paths.h"
#include "UI/DisplayMode.h"

#include <imgui.h>
#include <shellapi.h>
#include <spdlog/spdlog.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

        /// @brief Small marker for options that need a game restart.
        void RestartMarker()
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70F, 0.13F, 0.10F, 1.0F));
            ImGui::TextUnformatted("*");
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("Requires a game restart to take effect.");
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

            ImGui::SetItemTooltip("Fullscreen: borderless window covering the monitor.\n"
                                  "Borderless Fullscreen: renders at native monitor resolution.\n"
                                  "Borderless Windowed / Windowed: use the in-game render resolution.");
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
            ImGui::SetItemTooltip("Spoofs GetSystemInfo and GetProcessAffinityMask to report at most 31 cores for the startup check.");
            RestartMarker();

            ImGui::Separator();
            bool rendererGuard = Game::IsRendererCrashGuardEnabled();
            if (ImGui::Checkbox("Guard renderer cleanup crash", &rendererGuard))
            {
                Game::SetRendererCrashGuardEnabled(rendererGuard);
                const bool saved = AltairFix::Config::SetBool("fixes", "renderer_crash_guard", rendererGuard);
                spdlog::info("[renderer] cleanup guard toggled enabled={} saved={} t=+{}ms", rendererGuard, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Skips invalid renderer cleanup pointers that cause the known DX9 reset crash.");

            ImGui::Separator();
            bool renderUnfocused = Game::IsRenderUnfocused();
            if (ImGui::Checkbox("Render when unfocused", &renderUnfocused))
            {
                Game::SetRenderUnfocused(renderUnfocused);
                const bool saved = AltairFix::Config::SetBool("fixes", "render_unfocused", renderUnfocused);
                spdlog::info("[render] unfocused toggled enabled={} saved={} t=+{}ms", renderUnfocused, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Hides focus-loss messages from the game so rendering continues while the window is inactive.");

            bool muteBackground = Game::IsMuteAudioInBackground();
            if (ImGui::Checkbox("Mute audio in background", &muteBackground))
            {
                Game::SetMuteAudioInBackground(muteBackground);
                const bool saved = AltairFix::Config::SetBool("fixes", "mute_audio_background", muteBackground);
                spdlog::info("[audio] background mute toggled enabled={} saved={} t=+{}ms", muteBackground, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Mutes the game's audio session while the window is unfocused and restores it on focus.");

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
            if (telemetry == static_cast<int>(Game::Mode::Flag))
            {
                RestartMarker();
            }

            bool skipIntro = Game::IntroSkip::IsEnabled();
            if (ImGui::Checkbox("Skip intro videos", &skipIntro))
            {
                Game::IntroSkip::SetEnabled(skipIntro);
                const bool saved = AltairFix::Config::SetBool("fixes", "skip_intro", skipIntro);
                spdlog::info("[intro] skip toggled enabled={} saved={} t=+{}ms", skipIntro, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Skips the .bik movies played on startup and goes straight to the main menu.");
            RestartMarker();

            constexpr std::array<const char*, 4> physicsLabels = {
                "Off",
                "Frame Pacer (60 FPS)",
                "Leap Real-Time (Experimental)",
                "Variable Timestep (Experimental)",
            };
            int physics = static_cast<int>(Game::PhysicsFix::Current());
            if (ImGui::Combo("Physics Fix", &physics, physicsLabels.data(), static_cast<int>(physicsLabels.size())))
            {
                const auto mode = static_cast<Game::PhysicsFix::Mode>(physics);
                Game::PhysicsFix::SetMode(mode);
                const bool saved = AltairFix::Config::SetText("fixes", "physics_mode", Game::PhysicsFix::ToString(mode));
                spdlog::info("[physics] mode selected={} saved={} t=+{}ms", Game::PhysicsFix::ToString(mode), saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Off: no fix.\nFrame Pacer: caps rendering at 60 FPS so the game's built-in physics floor stops firing.\nLeap Real-Time: "
                                  "keeps the frame rate uncapped and steps Havok with the real frame delta during a Leap of Faith, so the fall and the leap "
                                  "clip stay in sync.\nVariable Timestep: same real-time Havok step for all gameplay.");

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

            bool achievementToasts = Game::AchievementToasts::IsEnabled();
            if (ImGui::Checkbox("Achievement toasts", &achievementToasts))
            {
                Game::AchievementToasts::SetEnabled(achievementToasts);
                const bool saved = AltairFix::Config::SetBool("fixes", "achievement_toasts", achievementToasts);
                spdlog::info("[achievements] toasts toggled enabled={} saved={} t=+{}ms", achievementToasts, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Shows a toast with the game's own text when an achievement completes.");

            bool defenderFix = Game::AchievementToasts::IsDefenderEnabled();
            if (ImGui::Checkbox("Defender of the People fix", &defenderFix))
            {
                Game::AchievementToasts::SetDefenderEnabled(defenderFix);
                const bool saved = AltairFix::Config::SetBool("fixes", "achievement_defender_fix", defenderFix);
                spdlog::info("[achievements] defender toggled enabled={} saved={} t=+{}ms", defenderFix, saved, Logging::ElapsedMilliseconds());
            }
            ImGui::SetItemTooltip("Fixes the Acre/Jerusalem/Damascus rescue achievements, which never complete in the PC game.");
            RestartMarker();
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
            ImGui::SetItemTooltip("Maximum NPC count (60-200). Affects newly spawned NPCs; values above 105 are experimental.");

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
            ImGui::SetItemTooltip("Removes the resolution gate that disables MSAA. Set Multisampling in the game's options to change the sample count.");
        }

        /// @brief One node in the mods folder tree; leaves point at a package.
        struct ModTreeNode
        {
            std::string name;
            std::vector<ModTreeNode> children;
            const Game::ModLoader::ModInfo* mod = nullptr;
        };

        [[nodiscard]] ModTreeNode& FindOrAddChild(ModTreeNode& parent, std::string_view name)
        {
            const auto found = std::ranges::find_if(parent.children, [&name](const ModTreeNode& child) { return child.name == name; });
            if (found != parent.children.end())
            {
                return *found;
            }
            parent.children.push_back(ModTreeNode{.name = std::string(name)});
            return parent.children.back();
        }

        void BuildModTree(ModTreeNode& root, const std::vector<const Game::ModLoader::ModInfo*>& mods)
        {
            for (const Game::ModLoader::ModInfo* mod : mods)
            {
                ModTreeNode* node = &root;
                std::size_t start = 0;
                while (start <= mod->name.size())
                {
                    const std::size_t end = mod->name.find('/', start);
                    const std::string segment = mod->name.substr(start, end == std::string::npos ? std::string::npos : end - start);
                    node = &FindOrAddChild(*node, segment);
                    if (end == std::string::npos)
                    {
                        break;
                    }
                    start = end + 1U;
                }
                node->mod = mod;
            }
        }

        // NOLINTNEXTLINE(misc-no-recursion) - folder tree
        [[nodiscard]] bool ModTreeAllEnabled(const ModTreeNode& node)
        {
            if (node.mod != nullptr)
            {
                return node.mod->enabled;
            }
            // NOLINTNEXTLINE(readability-use-anyofallof) - recursive check
            for (const ModTreeNode& child : node.children)
            {
                if (!ModTreeAllEnabled(child))
                {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool IsForgeMod(const Game::ModLoader::ModInfo& mod)
        {
            return mod.kind == Game::ModLoader::ModKind::Forge || mod.kind == Game::ModLoader::ModKind::Unpacked;
        }

        void DrawModRow(const Game::ModLoader::ModInfo& mod)
        {
            const bool forge = IsForgeMod(mod);
            bool enabled = mod.enabled;
            ImGui::PushID(mod.name.c_str());
            if (ImGui::Checkbox("##mod-enabled", &enabled))
            {
                Game::ModLoader::SetEnabled(mod.name, enabled);
            }
            ImGui::SetItemTooltip(forge ? "Enable or disable this forge mod. Forge mods are loaded at game startup; restart the game to apply the change."
                                        : "Enable or disable this mod. Changes apply to textures bound after the toggle.");
            ImGui::SameLine();
            ImGui::TextUnformatted(mod.name.c_str());
            ImGui::SameLine();
            if (mod.kind == Game::ModLoader::ModKind::Unpacked)
            {
                const std::string target = std::filesystem::path(mod.name).filename().string();
                ImGui::TextDisabled("%zu entries (unpacked) -> %s", mod.forgeEntryCount, target.c_str());
            }
            else if (forge)
            {
                const std::string target = std::filesystem::path(mod.name).filename().string();
                ImGui::TextDisabled("%zu entries -> %s", mod.forgeEntryCount, target.c_str());
            }
            else
            {
                ImGui::TextDisabled("%zu textures", mod.textureCount);
            }
            if (!mod.error.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70F, 0.13F, 0.10F, 1.0F));
                ImGui::TextWrapped("%s", mod.error.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::PopID();
        }

        // NOLINTNEXTLINE(misc-no-recursion) - folder tree
        void DrawModTreeNode(const ModTreeNode& node, const std::string& path, bool forgeMods)
        {
            ImGui::PushID(path.c_str());
            if (node.mod != nullptr)
            {
                DrawModRow(*node.mod);
            }
            else
            {
                bool allEnabled = ModTreeAllEnabled(node);
                if (ImGui::Checkbox("##folder-enabled", &allEnabled))
                {
                    Game::ModLoader::SetFolderEnabled(path, allEnabled, forgeMods);
                }
                ImGui::SetItemTooltip(forgeMods ? "Enable or disable every forge mod in this folder." : "Enable or disable every texture mod in this folder.");
                ImGui::SameLine();
                if (ImGui::TreeNode(node.name.c_str()))
                {
                    for (const ModTreeNode& child : node.children)
                    {
                        DrawModTreeNode(child, path + '/' + child.name, forgeMods);
                    }
                    ImGui::TreePop();
                }
            }
            ImGui::PopID();
        }

        void DrawModList(const std::vector<const Game::ModLoader::ModInfo*>& mods, bool flat, bool forgeMods)
        {
            if (flat)
            {
                for (const Game::ModLoader::ModInfo* mod : mods)
                {
                    DrawModRow(*mod);
                }
                return;
            }

            ModTreeNode root;
            BuildModTree(root, mods);
            for (const ModTreeNode& child : root.children)
            {
                DrawModTreeNode(child, child.name, forgeMods);
            }
        }

        void DrawModSections(const std::vector<const Game::ModLoader::ModInfo*>& mods, bool searching)
        {
            std::vector<const Game::ModLoader::ModInfo*> textureMods;
            std::vector<const Game::ModLoader::ModInfo*> forgeMods;
            for (const Game::ModLoader::ModInfo* mod : mods)
            {
                if (IsForgeMod(*mod))
                {
                    forgeMods.push_back(mod);
                }
                else
                {
                    textureMods.push_back(mod);
                }
            }

            const bool showTextures = !textureMods.empty() || !searching;
            const bool showForge = !forgeMods.empty() || !searching;
            if (showTextures)
            {
                ImGui::PushID("texture-mods");
                ImGui::SeparatorText("Texture Mods");
                ImGui::TextDisabled("Applied immediately to textures bound after the toggle.");
                if (textureMods.empty())
                {
                    ImGui::TextDisabled("No texture mods.");
                }
                else
                {
                    DrawModList(textureMods, searching, false);
                }
                ImGui::PopID();
            }
            if (showForge)
            {
                if (showTextures)
                {
                    ImGui::Spacing();
                }
                ImGui::PushID("forge-mods");
                ImGui::SeparatorText("Forge Mods");
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70F, 0.13F, 0.10F, 1.0F));
                ImGui::TextWrapped("Forge mods are loaded when the game starts. Restart the game after enabling or disabling one.");
                ImGui::PopStyleColor();
                if (forgeMods.empty())
                {
                    ImGui::TextDisabled("No forge mods.");
                }
                else
                {
                    DrawModList(forgeMods, searching, true);
                }
                ImGui::PopID();
            }
        }

        void DrawModsTab()
        {
            const std::vector<Game::ModLoader::ModInfo>& mods = Game::ModLoader::Mods();
            ImGui::TextDisabled("Folder: %s", Paths::ToUtf8(Game::ModLoader::ModsDirectory().wstring()).c_str());
            static std::array<char, 256> search{};
            const ImGuiStyle& style = ImGui::GetStyle();
            const float refreshWidth = ImGui::CalcTextSize("Refresh").x + (2.0F * style.FramePadding.x);
            const float folderWidth = ImGui::CalcTextSize("Open Folder").x + (2.0F * style.FramePadding.x);
            const float searchWidth = std::max(80.0F, ImGui::GetContentRegionAvail().x - refreshWidth - folderWidth - (2.0F * style.ItemSpacing.x));
            ImGui::SetNextItemWidth(searchWidth);
            ImGui::InputTextWithHint("##mod-search", "Search mods by name...", search.data(), search.size());
            ImGui::SetItemTooltip("Filter mods by file or folder name.");
            ImGui::SameLine();
            if (ImGui::Button("Refresh"))
            {
                Game::ModLoader::Rescan();
                spdlog::info("[mods] manual refresh from overlay");
            }
            ImGui::SetItemTooltip("Rescan the mods folder and its subfolders for files added or removed since startup.");
            ImGui::SameLine();
            if (ImGui::Button("Open Folder"))
            {
                const std::filesystem::path directory = Game::ModLoader::ModsDirectory();
                if (!directory.empty())
                {
                    const auto* const result = ShellExecuteW(nullptr, L"open", directory.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    const bool opened = reinterpret_cast<std::uintptr_t>(result) > 32U;
                    spdlog::info("[mods] open folder={} opened={}", Paths::ToUtf8(directory.wstring()), opened);
                }
            }
            ImGui::SetItemTooltip("Open the mods folder in Windows Explorer.");
            ImGui::Separator();

            const std::string_view query(search.data());

            if (mods.empty())
            {
                ImGui::Text("No mods found. Put .forge, .tpf, .zip, image files or unpacked forge folders in the folder above or its subfolders.");
                ImGui::TextDisabled("Loose textures must end with _<hash>.dds (or .png/.jpg/.bmp), with a hexadecimal uMod hash.");
                ImGui::TextDisabled("Forge mods must use the same file name as the archive they replace, such as DataPC.forge.");
                ImGui::TextDisabled("Unpacked mods use a DataPC*.forge folder containing numbered .data files or folders.");
                return;
            }

            std::vector<const Game::ModLoader::ModInfo*> visible;
            visible.reserve(mods.size());
            if (query.empty())
            {
                for (const Game::ModLoader::ModInfo& mod : mods)
                {
                    visible.push_back(&mod);
                }
            }
            else
            {
                std::string needle(query);
                std::ranges::transform(needle, needle.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
                for (const Game::ModLoader::ModInfo& mod : mods)
                {
                    std::string name = mod.name;
                    std::ranges::transform(name, name.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
                    if (name.contains(needle))
                    {
                        visible.push_back(&mod);
                    }
                }
            }

            if (visible.empty())
            {
                ImGui::TextDisabled("No mods match \"%s\".", search.data());
                return;
            }

            ImGui::BeginChild("ModList", ImVec2(0, 0), ImGuiChildFlags_Borders);
            DrawModSections(visible, !query.empty());
            ImGui::EndChild();
        }

#ifndef NDEBUG
        /// @brief Returns a text color for one log record based on its level.
        [[nodiscard]] ImVec4 LogLineColor(std::string_view line)
        {
            if (line.contains("[error]") || line.contains("[critical]"))
            {
                return {0.90F, 0.25F, 0.20F, 1.0F};
            }
            if (line.contains("[warning]"))
            {
                return {0.62F, 0.38F, 0.06F, 1.0F};
            }
            if (line.contains("[debug]"))
            {
                return {0.24F, 0.27F, 0.28F, 1.0F};
            }
            return {0.08F, 0.08F, 0.08F, 1.0F};
        }

        void DrawLogTab()
        {
            static std::string logText = "Press Refresh to load the log.\n";
            static bool autoRefresh = true;
            static bool wordWrap = true;
            static double lastRefresh = 0.0;
            const double now = ImGui::GetTime();
            if (ImGui::Button("Refresh") || (autoRefresh && now - lastRefresh >= 1.0))
            {
                logText = AltairFix::Logging::ReadLogTail(200);
                lastRefresh = now;
            }
            ImGui::SetItemTooltip("Reload the last 200 log lines from disk.");
            ImGui::SameLine();
            ImGui::Checkbox("Auto-refresh", &autoRefresh);
            ImGui::SetItemTooltip("Reload the log automatically every second.");
            ImGui::SameLine();
            ImGui::Checkbox("Word wrap", &wordWrap);
            ImGui::SetItemTooltip("Wrap long log lines instead of scrolling horizontally.");

            const auto logPath = AltairFix::Logging::GetLogPath();
            ImGui::TextDisabled("Log: %s", AltairFix::Paths::ToUtf8(logPath.wstring()).c_str());
            const ImGuiWindowFlags childFlags = wordWrap ? ImGuiWindowFlags_None : ImGuiWindowFlags_HorizontalScrollbar;
            ImGui::BeginChild("LogView", ImVec2(0, 0), ImGuiChildFlags_Borders, childFlags);
            std::size_t start = 0;
            while (start < logText.size())
            {
                const std::size_t end = logText.find('\n', start);
                const std::string_view line(logText.data() + start, end == std::string::npos ? std::string_view::npos : end - start);
                ImGui::PushStyleColor(ImGuiCol_Text, LogLineColor(line));
                if (wordWrap)
                {
                    ImGui::TextWrapped("%.*s", static_cast<int>(line.size()), line.data());
                }
                else
                {
                    ImGui::TextUnformatted(line.data(), line.data() + line.size());
                }
                ImGui::PopStyleColor();
                if (end == std::string::npos)
                {
                    break;
                }
                start = end + 1;
            }
            if (autoRefresh)
            {
                ImGui::SetScrollY(ImGui::GetScrollMaxY());
            }
            ImGui::EndChild();
        }
#endif

        /// @brief Draws the numeric progress cell for one tracker row.
        void DrawAchievementProgress(const Game::AchievementToasts::TrackerRow& row)
        {
            const float ratio = row.target > 0 ? std::min(1.0F, static_cast<float>(row.current) / static_cast<float>(row.target)) : 0.0F;
            std::array<char, 64> overlay{};
            if (row.isTime)
            {
                std::snprintf(overlay.data(),
                              overlay.size(),
                              "%u:%02u / %u:%02u",
                              row.current / 60000U,
                              (row.current % 60000U) / 1000U,
                              row.target / 60000U,
                              (row.target % 60000U) / 1000U);
            }
            else
            {
                std::snprintf(overlay.data(), overlay.size(), "%u / %u", row.current, row.target);
            }

            ImGui::ProgressBar(ratio, ImVec2(160.0F, 0.0F), overlay.data());
        }

        /// @brief Draws one tracker row across the three table columns.
        void DrawAchievementRow(const Game::AchievementToasts::TrackerRow& row)
        {
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            if (row.state == 2)
            {
                ImGui::TextColored(ImVec4(0.35F, 0.85F, 0.35F, 1.0F), "[x]");
            }
            else
            {
                ImGui::TextDisabled("[ ]");
            }

            ImGui::TableSetColumnIndex(1);
            if (row.text.empty())
            {
                ImGui::TextDisabled("(slot %d)", row.slot);
            }
            else
            {
                ImGui::TextUnformatted(row.text.c_str());
            }

            ImGui::TableSetColumnIndex(2);
            if (row.state == 2)
            {
                ImGui::TextDisabled("Done");
            }
            else if (row.hasProgress)
            {
                DrawAchievementProgress(row);
            }
            else
            {
                ImGui::TextDisabled("-");
            }
        }

        /// @brief Draws the Achievements tracker tab.
        void DrawAchievementsTab(Game::Renderer renderer)
        {
            if (renderer != Game::Renderer::Direct3D9)
            {
                ImGui::TextDisabled("Achievement tracking is unavailable for this renderer.");
                return;
            }

            static std::vector<Game::AchievementToasts::TrackerRow> rows;
            static float nextRead = 0.0F;
            const auto now = static_cast<float>(ImGui::GetTime());
            if (now >= nextRead)
            {
                Game::AchievementToasts::GetTrackerRows(rows);
                nextRead = now + 0.25F;
            }

            if (rows.empty())
            {
                ImGui::TextDisabled("Load a save to view achievement progress.");
                return;
            }

            int earned = 0;
            for (const auto& row : rows)
            {
                if (row.state == 2)
                {
                    ++earned;
                }
            }

            ImGui::Text("Achievements: %d / %zu", earned, rows.size());
            ImGui::Separator();

            constexpr auto kTableFlags =
                static_cast<ImGuiTableFlags>(static_cast<std::uint32_t>(ImGuiTableFlags_RowBg) | static_cast<std::uint32_t>(ImGuiTableFlags_BordersInnerH) |
                                             static_cast<std::uint32_t>(ImGuiTableFlags_SizingFixedFit));
            if (ImGui::BeginTable("AchievementRows", 3, kTableFlags))
            {
                ImGui::TableSetupColumn("##Done", ImGuiTableColumnFlags_WidthFixed, 28.0F);
                ImGui::TableSetupColumn("Achievement", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Progress", ImGuiTableColumnFlags_WidthFixed, 170.0F);
                ImGui::TableHeadersRow();

                for (const auto& row : rows)
                {
                    DrawAchievementRow(row);
                }

                ImGui::EndTable();
            }
        }
    } // namespace

    void ApplyStyle()
    {
        ImGui::StyleColorsLight();
        ImGuiStyle& style = ImGui::GetStyle();

        style.WindowPadding = ImVec2(14.0F, 12.0F);
        style.FramePadding = ImVec2(8.0F, 4.0F);
        style.ItemSpacing = ImVec2(8.0F, 6.0F);
        style.ItemInnerSpacing = ImVec2(6.0F, 4.0F);
        style.IndentSpacing = 18.0F;
        style.ScrollbarSize = 12.0F;
        style.GrabMinSize = 8.0F;
        style.WindowRounding = 1.0F;
        style.FrameRounding = 1.0F;
        style.PopupRounding = 1.0F;
        style.ScrollbarRounding = 1.0F;
        style.GrabRounding = 1.0F;
        style.TabRounding = 1.0F;
        style.AntiAliasedLines = true;
        style.AntiAliasedFill = true;

        // Serif typeface and restrained palette to echo the AC1 front-end.
        const ImGuiIO& io = ImGui::GetIO();
        io.Fonts->Clear();
        if (io.Fonts->AddFontFromFileTTF(R"(C:\Windows\Fonts\georgia.ttf)", 18.0F) == nullptr)
        {
            io.Fonts->AddFontDefault();
        }

        ImVec4* const colors = style.Colors;
        colors[ImGuiCol_Text] = ImVec4(0.08F, 0.08F, 0.08F, 1.0F);
        colors[ImGuiCol_TextDisabled] = ImVec4(0.28F, 0.30F, 0.30F, 1.0F);
        colors[ImGuiCol_WindowBg] = ImVec4(0.54F, 0.59F, 0.62F, 0.93F);
        colors[ImGuiCol_ChildBg] = ImVec4(0.58F, 0.63F, 0.65F, 0.86F);
        colors[ImGuiCol_PopupBg] = ImVec4(0.59F, 0.64F, 0.66F, 0.96F);
        colors[ImGuiCol_Border] = ImVec4(0.86F, 0.88F, 0.89F, 0.40F);
        colors[ImGuiCol_FrameBg] = ImVec4(0.63F, 0.68F, 0.70F, 0.68F);
        colors[ImGuiCol_FrameBgHovered] = ImVec4(0.69F, 0.73F, 0.75F, 0.78F);
        colors[ImGuiCol_FrameBgActive] = ImVec4(0.74F, 0.77F, 0.79F, 0.88F);
        colors[ImGuiCol_TitleBg] = ImVec4(0.44F, 0.49F, 0.52F, 0.96F);
        colors[ImGuiCol_TitleBgActive] = ImVec4(0.48F, 0.53F, 0.56F, 0.98F);
        colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.44F, 0.49F, 0.52F, 0.80F);
        colors[ImGuiCol_ScrollbarBg] = ImVec4(0.46F, 0.51F, 0.54F, 0.60F);
        colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.34F, 0.38F, 0.40F, 0.80F);
        colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.44F, 0.48F, 0.50F, 0.90F);
        colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.70F, 0.15F, 0.12F, 0.90F);
        colors[ImGuiCol_CheckMark] = ImVec4(0.70F, 0.13F, 0.10F, 1.0F);
        colors[ImGuiCol_SliderGrab] = ImVec4(0.70F, 0.15F, 0.12F, 1.0F);
        colors[ImGuiCol_SliderGrabActive] = ImVec4(0.80F, 0.18F, 0.13F, 1.0F);
        colors[ImGuiCol_Button] = ImVec4(0.53F, 0.58F, 0.61F, 0.85F);
        colors[ImGuiCol_ButtonHovered] = ImVec4(0.62F, 0.66F, 0.69F, 0.95F);
        colors[ImGuiCol_ButtonActive] = ImVec4(0.68F, 0.72F, 0.74F, 1.0F);
        colors[ImGuiCol_Header] = ImVec4(0.53F, 0.58F, 0.61F, 0.80F);
        colors[ImGuiCol_HeaderHovered] = ImVec4(0.62F, 0.66F, 0.69F, 0.90F);
        colors[ImGuiCol_HeaderActive] = ImVec4(0.72F, 0.14F, 0.11F, 0.85F);
        colors[ImGuiCol_Separator] = ImVec4(0.90F, 0.92F, 0.92F, 0.42F);
        colors[ImGuiCol_Tab] = ImVec4(0.48F, 0.53F, 0.56F, 0.90F);
        colors[ImGuiCol_TabHovered] = ImVec4(0.58F, 0.63F, 0.65F, 0.95F);
        colors[ImGuiCol_TabSelected] = ImVec4(0.67F, 0.71F, 0.73F, 1.0F);
        colors[ImGuiCol_TabSelectedOverline] = ImVec4(0.70F, 0.13F, 0.10F, 1.0F);
        colors[ImGuiCol_TabDimmed] = ImVec4(0.40F, 0.45F, 0.48F, 0.80F);
        colors[ImGuiCol_TabDimmedSelected] = ImVec4(0.53F, 0.58F, 0.61F, 0.90F);
        colors[ImGuiCol_TextSelectedBg] = ImVec4(0.70F, 0.15F, 0.12F, 0.35F);
        colors[ImGuiCol_NavHighlight] = ImVec4(0.70F, 0.13F, 0.10F, 1.0F);
        colors[ImGuiCol_NavWindowingHighlight] = ImVec4(0.70F, 0.13F, 0.10F, 0.70F);
        colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.30F, 0.34F, 0.36F, 0.20F);
        colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.20F, 0.22F, 0.24F, 0.60F);
    }

    void Draw(Game::Renderer renderer, bool* visible)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.DisplaySize.x > 0.0F && io.DisplaySize.y > 0.0F)
        {
            // Give the tab bar and the Graphics controls room on first open,
            // while still letting the user resize the window afterwards.
            const float width = std::clamp(io.DisplaySize.x * 0.42F, 480.0F, 760.0F);
            const float height = std::clamp(io.DisplaySize.y * 0.72F, 520.0F, 900.0F);
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5F, io.DisplaySize.y * 0.5F), ImGuiCond_FirstUseEver, ImVec2(0.5F, 0.5F));
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSizeConstraints(ImVec2(420.0F, 460.0F), ImVec2(io.DisplaySize.x - 32.0F, io.DisplaySize.y - 32.0F));
        }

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

            if (ImGui::BeginTabItem("Mods"))
            {
                DrawModsTab();
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Achievements"))
            {
                DrawAchievementsTab(renderer);
                ImGui::EndTabItem();
            }

#ifndef NDEBUG
            if (ImGui::BeginTabItem("Log"))
            {
                DrawLogTab();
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
            ImGui::TextColored(ImVec4(0.70F, 0.13F, 0.10F, 1.0F), "Mod loaded successfully");
            ImGui::TextDisabled("Insert toggles this menu");
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    void DrawAchievementToasts()
    {
        struct Toast
        {
            std::string text;
            float shownAt = 0.0F;
        };

        static std::deque<Toast> active;

        std::vector<std::string> fresh;
        Game::AchievementToasts::TakePendingToasts(fresh);
        const auto now = static_cast<float>(ImGui::GetTime());
        for (auto& text : fresh)
        {
            active.push_back(Toast{.text = std::move(text), .shownAt = now});
        }

        constexpr float kToastLifetimeSeconds = 5.0F;
        while (!active.empty() && now - active.front().shownAt > kToastLifetimeSeconds)
        {
            active.pop_front();
        }

        if (active.empty())
        {
            return;
        }

        const ImGuiIO& io = ImGui::GetIO();
        if (io.DisplaySize.x <= 0.0F || io.DisplaySize.y <= 0.0F)
        {
            return;
        }

        constexpr float kMargin = 18.0F;
        constexpr float kTopOffset = 96.0F; // below the welcome notification
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - kMargin, kTopOffset), ImGuiCond_Always, ImVec2(1.0F, 0.0F));
        ImGui::SetNextWindowBgAlpha(0.88F);

        if (ImGui::Begin("##AltairFixAchievements", nullptr, WelcomeWindowFlags()))
        {
            for (std::size_t index = 0; index < active.size(); ++index)
            {
                const Toast& toast = active[index];
                const float age = now - toast.shownAt;
                float alpha = 1.0F;
                if (age < 0.25F)
                {
                    alpha = age / 0.25F;
                }
                else if (age > kToastLifetimeSeconds - 0.5F)
                {
                    alpha = std::max(0.0F, (kToastLifetimeSeconds - age) / 0.5F);
                }

                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
                ImGui::TextDisabled("Achievement unlocked");
                ImGui::TextUnformatted(toast.text.c_str());
                ImGui::PopStyleVar();
                if (index + 1 < active.size())
                {
                    ImGui::Separator();
                }
            }
        }

        ImGui::End();
    }
} // namespace AltairFix::UI
