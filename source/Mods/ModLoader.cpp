#include "Mods/ModLoader.h"

#include "Config/Config.h"
#include "Logging/Logging.h"
#include "Mods/DdsTexture.h"
#include "Mods/ModArchive.h"
#include "Mods/ModForgeHook.h"
#include "Mods/ModTextureHash.h"
#include "Mods/ModTextureHook.h"
#include "Paths/Paths.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace AltairFix::Game::ModLoader
{
    namespace
    {
        constexpr std::string_view ENABLED_DELIMITER = "|";

        HMODULE g_module = nullptr;
        IDirect3DDevice9* g_device = nullptr;
        std::vector<ModInfo> g_mods;
        std::unordered_map<std::uint64_t, const ModArchive::Entry*> g_active;
        std::unordered_map<std::uint64_t, IDirect3DTexture9*> g_textureCache;

        /// Forge entry patches used by the temporary-forge packer, keyed by
        /// lower-case archive file name. Rebuilt whenever a package is toggled.
        std::unordered_map<std::string, std::vector<ForgePacker::Patch>> g_forgeArchivePatches;
        std::mutex g_forgeMutex;
        std::atomic_bool g_hasForgeArchivePatches{false};

        /// Full-forge replacements used by the early CreateFileA redirect.
        std::unordered_map<std::string, std::filesystem::path> g_forgeFileRedirects;
        std::mutex g_redirectMutex;
        std::atomic_bool g_hasForgeFileRedirects{false};
        std::atomic_bool g_forgeInitialized{false};

        std::atomic<std::uint64_t> g_forgeRevision{0};

        /// True when an active mod uses 64-bit hashes and needs CRC64 computed.
        bool g_needCrc64 = false;

        /// Hash stored on the texture object itself, so it dies with the object.
        struct TextureHashData
        {
            std::uint64_t crc64 = 0;
            std::uint32_t crc32 = 0;
            bool crc64Computed = false;
        };
        constexpr GUID TEXTURE_HASH_GUID = {.Data1 = 0x8B3A5F1C, .Data2 = 0x9D42, .Data3 = 0x4E7A, .Data4 = {0xA1, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}};

        [[nodiscard]] bool GetStoredHash(IDirect3DBaseTexture9* texture, TextureHashData& data)
        {
            DWORD size = sizeof(data);
            return SUCCEEDED(texture->GetPrivateData(TEXTURE_HASH_GUID, &data, &size)) && size == sizeof(data) && data.crc64Computed == g_needCrc64;
        }
        std::unordered_map<std::uint64_t, const ModArchive::Entry*> g_replacementSource;
        std::unordered_map<const ModArchive::Entry*, int> g_failedAttempts;

        /// Decoded replacements produced by the background worker.
        struct ReadyImage
        {
            std::uint64_t hash = 0;
            const ModArchive::Entry* source = nullptr;
            DdsTexture::DecodedImage image;
        };
        std::mutex g_readyMutex;
        std::condition_variable g_readyCv;
        std::deque<ReadyImage> g_ready;
        std::thread g_worker;
        std::atomic_bool g_stopWorker{false};

        constexpr std::size_t MAX_READY = 16;
        constexpr std::size_t UPLOADS_PER_FRAME = 1;
        constexpr std::size_t MAX_PRELOADED = 64;
        constexpr std::size_t HASHES_PER_FRAME = 2;
        constexpr std::size_t MAX_HASH_PENDING = 4096;

        void RescanInternal(bool forgeOnly);

        /// First-sight textures awaiting their one-time hash computation.
        std::vector<IDirect3DBaseTexture9*> g_pendingHashes;
        std::unordered_set<IDirect3DBaseTexture9*> g_hashSources;

        void ClearPendingHashes()
        {
            for (IDirect3DBaseTexture9* const texture : g_pendingHashes)
            {
                texture->Release();
            }
            g_pendingHashes.clear();
            g_hashSources.clear();
        }

        /// Set by the render thread once enough replacements are cached.
        std::atomic_bool g_preloadFull{false};

        /// Entries the game has bound but the worker has not decoded yet.
        /// Guarded by g_readyMutex together with the ready queue.
        std::deque<const ModArchive::Entry*> g_requested;

        void RequestPriority(const ModArchive::Entry* entry)
        {
            {
                const std::scoped_lock lock(g_readyMutex);
                if (std::ranges::find(g_requested, entry) != g_requested.end())
                {
                    return;
                }
                g_requested.push_back(entry);
            }
            g_readyCv.notify_all();
        }

        [[nodiscard]] IDirect3DTexture9* UploadDecoded(const DdsTexture::DecodedImage& image)
        {
            return DdsTexture::CreateFromDecoded(g_device, image);
        }

        void StopWorker()
        {
            if (!g_worker.joinable())
            {
                return;
            }
            g_stopWorker.store(true);
            g_readyCv.notify_all();
            g_worker.join();
            g_worker = std::thread{};
        }

        // NOLINTNEXTLINE(performance-unnecessary-value-param) - thread owns the snapshot
        void WorkerLoop(std::vector<const ModArchive::Entry*> entries)
        {
            std::deque<const ModArchive::Entry*> queue(entries.begin(), entries.end());
            std::unique_lock<std::mutex> lock(g_readyMutex);
            while (!g_stopWorker.load())
            {
                const ModArchive::Entry* entry = nullptr;
                if (!g_requested.empty())
                {
                    entry = g_requested.front();
                    g_requested.pop_front();
                    const auto queued = std::ranges::find(queue, entry);
                    if (queued != queue.end())
                    {
                        queue.erase(queued);
                    }
                }
                else if (!g_preloadFull.load() && !queue.empty())
                {
                    entry = queue.front();
                    queue.pop_front();
                }
                else
                {
                    g_readyCv.wait(lock, [&queue] { return g_stopWorker.load() || !g_requested.empty() || (!g_preloadFull.load() && !queue.empty()); });
                    continue;
                }

                lock.unlock();
                try
                {
                    std::vector<std::uint8_t> bytes;
                    if (ModArchive::Extract(*entry, bytes) && !bytes.empty())
                    {
                        DdsTexture::DecodedImage image;
                        if (DdsTexture::Decode(bytes.data(), bytes.size(), image))
                        {
                            lock.lock();
                            g_readyCv.wait(lock, [] { return g_ready.size() < MAX_READY || g_stopWorker.load(); });
                            if (!g_stopWorker.load())
                            {
                                g_ready.push_back(ReadyImage{.hash = entry->hash, .source = entry, .image = std::move(image)});
                            }
                            lock.unlock();
                            g_readyCv.notify_all();
                            lock.lock();
                        }
                    }
                }
                catch (const std::exception& exception)
                {
                    spdlog::warn("[mods] worker decode failed hash=0x{:016X} reason={}", entry->hash, exception.what());
                }
            }
        }

        void StartWorker()
        {
            StopWorker();
            g_stopWorker.store(false);
            g_preloadFull.store(false);
            std::vector<const ModArchive::Entry*> entries;
            entries.reserve(g_active.size());
            for (const auto& [hash, entry] : g_active)
            {
                entries.push_back(entry);
            }
            {
                const std::scoped_lock lock(g_readyMutex);
                g_ready.clear();
                g_requested.clear();
            }
            g_readyCv.notify_all();
            if (!entries.empty())
            {
                g_worker = std::thread(WorkerLoop, std::move(entries));
            }
        }

        [[nodiscard]] std::string LowerCaseAscii(std::string_view value)
        {
            std::string result(value);
            std::ranges::transform(result,
                                   result.begin(),
                                   [](unsigned char character)
                                   {
                                       return character >= static_cast<unsigned char>('A') && character <= static_cast<unsigned char>('Z')
                                                  ? static_cast<char>(character - static_cast<unsigned char>('A') + static_cast<unsigned char>('a'))
                                                  : static_cast<char>(character);
                                   });
            return result;
        }

        [[nodiscard]] bool IsForgeFile(const std::filesystem::path& path)
        {
            return LowerCaseAscii(path.extension().string()) == ".forge";
        }

        [[nodiscard]] bool IsForgeDirectory(const std::filesystem::path& path)
        {
            return IsForgeFile(path);
        }

        [[nodiscard]] bool ParseNumericPrefix(std::string_view fileName, std::uint32_t& index, std::string& extension)
        {
            const std::size_t separator = fileName.find("_-_");
            if (separator == std::string_view::npos || separator == 0U)
            {
                return false;
            }

            // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage) - view is terminated by the separator
            const auto result = std::from_chars(fileName.data(), fileName.data() + separator, index);
            if (result.ec != std::errc{} || result.ptr != fileName.data() + separator)
            {
                return false;
            }

            const std::string_view name = fileName.substr(separator + 3U);
            extension = LowerCaseAscii(std::filesystem::path(name).extension().string());
            return true;
        }

        [[nodiscard]] bool IsSupportedFile(const std::filesystem::path& path)
        {
            const std::string lower = LowerCaseAscii(path.extension().string());
            constexpr std::array<std::string_view, 9> supported = {".forge", ".tpf", ".zip", ".dds", ".png", ".tga", ".bmp", ".jpg", ".jpeg"};
            return std::ranges::any_of(supported, [&lower](std::string_view candidate) { return lower == candidate; });
        }

        [[nodiscard]] std::unordered_set<std::string> ReadEnabledNames()
        {
            std::unordered_set<std::string> enabled;
            const std::string value = Config::GetText("mods", "enabled");
            std::size_t start = 0;
            while (start <= value.size())
            {
                const std::size_t end = value.find(ENABLED_DELIMITER, start);
                const std::string name = value.substr(start, end == std::string::npos ? std::string::npos : end - start);
                if (!name.empty())
                {
                    enabled.insert(name);
                }
                if (end == std::string::npos)
                {
                    break;
                }
                start = end + ENABLED_DELIMITER.size();
            }
            return enabled;
        }

        void PersistEnabledNames()
        {
            std::string value;
            for (const ModInfo& mod : g_mods)
            {
                if (!mod.enabled)
                {
                    continue;
                }
                if (!value.empty())
                {
                    value += ENABLED_DELIMITER;
                }
                value += mod.name;
            }
            const bool saved = Config::SetText("mods", "enabled", value);
            spdlog::info("[mods] enabled state saved={}", saved);
        }

        void RebuildTextureMap()
        {
            g_active.clear();
            g_needCrc64 = false;
            for (const ModInfo& mod : g_mods)
            {
                if (!mod.enabled || mod.kind == ModKind::Forge)
                {
                    continue;
                }
                for (const ModArchive::Entry& entry : mod.entries)
                {
                    g_active[entry.hash] = &entry;
                    g_needCrc64 = g_needCrc64 || entry.hash > 0xFFFFFFFFULL;
                }
            }

            // Drop cached replacements whose source entry is no longer the
            // active one, so toggling a mod cannot leave a stale image bound.
            for (auto it = g_textureCache.begin(); it != g_textureCache.end();)
            {
                const auto active = g_active.find(it->first);
                const auto source = g_replacementSource.find(it->first);
                if (active == g_active.end() || source == g_replacementSource.end() || source->second != active->second)
                {
                    if (it->second != nullptr)
                    {
                        it->second->Release();
                    }
                    if (source != g_replacementSource.end())
                    {
                        g_replacementSource.erase(source);
                    }
                    it = g_textureCache.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - forge precedence and fallback paths
        void RebuildForgeMaps()
        {
            const std::filesystem::path gameDirectory = Paths::GetModulePath(GetModuleHandleW(nullptr)).parent_path();
            std::unordered_map<std::string, ForgeArchive::Package> basePackages;

            const auto basePackage = [&](const std::string& archive) -> const ForgeArchive::Package&
            {
                auto found = basePackages.find(archive);
                if (found == basePackages.end())
                {
                    found = basePackages.emplace(archive, ForgeArchive::Parse(gameDirectory / archive)).first;
                }
                return found->second;
            };

            const auto isFullReplacement = [&](const ModInfo& mod) -> bool
            {
                const ForgeArchive::Package& base = basePackage(mod.targetArchive);
                if (!base.error.empty() || base.entries.empty())
                {
                    return false;
                }
                std::unordered_set<std::uint32_t> modIds;
                for (const ForgeArchive::Entry& entry : mod.forgeEntries)
                {
                    if (entry.length > 0U)
                    {
                        modIds.insert(entry.id);
                    }
                }
                return std::ranges::all_of(base.entries, [&modIds](const ForgeArchive::Entry& entry) { return modIds.contains(entry.id); });
            };

            std::unordered_map<std::string, std::vector<ForgePacker::Patch>> archivePatches;
            std::unordered_map<std::string, std::filesystem::path> redirects;

            for (const ModInfo& mod : g_mods)
            {
                if (!mod.enabled || mod.kind == ModKind::Texture || mod.targetArchive.empty())
                {
                    continue;
                }

                if (mod.kind == ModKind::Forge)
                {
                    if (isFullReplacement(mod))
                    {
                        redirects[mod.targetArchive] = mod.sourcePath;
                        // A complete replacement from a later package supersedes
                        // every earlier partial or unpacked patch.
                        archivePatches[mod.targetArchive].clear();
                        spdlog::info("[mods] forge redirect archive={} mod={}", mod.targetArchive, Paths::ToUtf8(mod.sourcePath.wstring()));
                        continue;
                    }

                    const ForgeArchive::Package& base = basePackage(mod.targetArchive);
                    if (!base.error.empty())
                    {
                        continue;
                    }
                    std::unordered_set<std::uint32_t> baseIds;
                    for (const ForgeArchive::Entry& entry : base.entries)
                    {
                        baseIds.insert(entry.id);
                    }
                    for (const ForgeArchive::Entry& entry : mod.forgeEntries)
                    {
                        if (entry.length == 0U || !baseIds.contains(entry.id))
                        {
                            continue;
                        }
                        archivePatches[mod.targetArchive].push_back(
                            {.entryIndex = entry.index, .entryId = entry.id, .sourceForge = mod.sourcePath, .sourceEntry = entry});
                    }
                    continue;
                }

                const ForgeArchive::Package& base = basePackage(mod.targetArchive);
                if (!base.error.empty())
                {
                    continue;
                }
                for (const UnpackedEntry& entry : mod.unpackedEntries)
                {
                    const auto found =
                        std::ranges::find_if(base.entries, [&entry](const ForgeArchive::Entry& candidate) { return candidate.index == entry.index; });
                    if (found == base.entries.end())
                    {
                        spdlog::warn("[mods] unpacked entry skipped archive={} index={} reason=base-entry-not-found", mod.targetArchive, entry.index);
                        continue;
                    }

                    if (!entry.containerPath.empty())
                    {
                        std::error_code sizeError;
                        const std::uintmax_t fileSize = std::filesystem::file_size(entry.containerPath, sizeError);
                        if (sizeError || fileSize == 0U || fileSize > std::numeric_limits<std::uint32_t>::max())
                        {
                            spdlog::warn("[mods] unpacked entry skipped archive={} index={} reason=invalid-data-file", mod.targetArchive, entry.index);
                            continue;
                        }
                    }

                    if (entry.containerPath.empty() && entry.resources.empty())
                    {
                        continue;
                    }

                    archivePatches[mod.targetArchive].push_back(
                        {.entryIndex = entry.index, .entryId = found->id, .dataFile = entry.containerPath, .resources = entry.resources});
                }
            }

            for (auto it = archivePatches.begin(); it != archivePatches.end();)
            {
                if (it->second.empty())
                {
                    it = archivePatches.erase(it);
                }
                else
                {
                    ++it;
                }
            }

            {
                const std::scoped_lock lock(g_forgeMutex);
                g_forgeArchivePatches = std::move(archivePatches);
                g_hasForgeArchivePatches.store(!g_forgeArchivePatches.empty(), std::memory_order_release);
                g_forgeRevision.fetch_add(1, std::memory_order_relaxed);
            }
            {
                const std::scoped_lock lock(g_redirectMutex);
                g_forgeFileRedirects = std::move(redirects);
                g_hasForgeFileRedirects.store(!g_forgeFileRedirects.empty(), std::memory_order_release);
            }
        }

        void RebuildActiveMap()
        {
            RebuildTextureMap();
            RebuildForgeMaps();
        }

        [[nodiscard]] ModInfo DescribeMod(const std::filesystem::path& path, std::string name, const std::unordered_set<std::string>& enabled)
        {
            ModInfo info;
            info.name = std::move(name);
            info.path = Paths::ToUtf8(path.wstring());
            info.sourcePath = path;
            info.enabled = enabled.contains(info.name);

            if (IsForgeFile(path))
            {
                ForgeArchive::Package package = ForgeArchive::Parse(path);
                info.kind = ModKind::Forge;
                info.targetArchive = ForgeArchiveName(info.name);
                info.forgeEntryCount = package.entries.size();
                info.error = std::move(package.error);
                info.forgeEntries = std::move(package.entries);
                if (info.error.empty() && !ForgeArchive::GameArchiveExists(info.targetArchive))
                {
                    info.error = "no game archive named " + info.targetArchive;
                }
            }
            else
            {
                ModArchive::Package package = ModArchive::Parse(path);
                info.textureCount = package.entries.size();
                info.error = std::move(package.error);
                info.entries = std::move(package.entries);
            }
            return info;
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - directory layout variants
        [[nodiscard]] ModInfo DescribeUnpackedArchive(const std::filesystem::path& archivePath, std::string name, bool enabled)
        {
            ModInfo info;
            info.name = std::move(name);
            info.path = Paths::ToUtf8(archivePath.wstring());
            info.sourcePath = archivePath;
            info.enabled = enabled;
            info.kind = ModKind::Unpacked;
            info.targetArchive = LowerCaseAscii(archivePath.filename().string());
            if (!ForgeArchive::GameArchiveExists(info.targetArchive))
            {
                info.error = "no game archive named " + info.targetArchive;
            }

            const auto addContainer =
                [&info](const std::filesystem::path& containerPath, std::uint32_t containerIndex, std::vector<ForgeDataFile::ResourcePatch> resources)
            {
                if (resources.empty() && containerPath.empty())
                {
                    return;
                }
                UnpackedEntry entry;
                entry.index = containerIndex;
                entry.containerPath = containerPath;
                entry.resources = std::move(resources);
                info.unpackedEntries.push_back(std::move(entry));
            };

            std::error_code error;
            const auto scanDataDirectory = [&addContainer](const std::filesystem::path& dataDirectory, std::uint32_t containerIndex)
            {
                std::vector<ForgeDataFile::ResourcePatch> resources;
                std::error_code resourceError;
                for (const auto& child : std::filesystem::directory_iterator(dataDirectory, resourceError))
                {
                    if (!child.is_regular_file())
                    {
                        continue;
                    }
                    std::uint32_t resourceIndex = 0;
                    std::string extension;
                    if (ParseNumericPrefix(child.path().filename().string(), resourceIndex, extension))
                    {
                        resources.push_back({.index = resourceIndex, .path = child.path()});
                    }
                }
                std::ranges::sort(resources, [](const auto& left, const auto& right) { return left.index < right.index; });
                addContainer({}, containerIndex, std::move(resources));
            };

            for (const auto& child : std::filesystem::directory_iterator(archivePath, error))
            {
                std::uint32_t containerIndex = 0;
                std::string extension;
                if (!ParseNumericPrefix(child.path().filename().string(), containerIndex, extension))
                {
                    if (child.is_directory() && LowerCaseAscii(child.path().filename().string()) == "extracted")
                    {
                        std::error_code extractedError;
                        for (const auto& extracted : std::filesystem::directory_iterator(child.path(), extractedError))
                        {
                            std::uint32_t extractedIndex = 0;
                            std::string extractedExtension;
                            if (!ParseNumericPrefix(extracted.path().filename().string(), extractedIndex, extractedExtension) || extractedExtension != ".data")
                            {
                                continue;
                            }
                            if (extracted.is_directory())
                            {
                                scanDataDirectory(extracted.path(), extractedIndex);
                            }
                            else if (extracted.is_regular_file())
                            {
                                addContainer(extracted.path(), extractedIndex, {});
                            }
                        }
                    }
                    continue;
                }

                if (extension != ".data")
                {
                    continue;
                }
                if (child.is_directory())
                {
                    scanDataDirectory(child.path(), containerIndex);
                }
                else if (child.is_regular_file())
                {
                    addContainer(child.path(), containerIndex, {});
                }
            }

            std::ranges::sort(info.unpackedEntries, [](const UnpackedEntry& left, const UnpackedEntry& right) { return left.index < right.index; });
            info.forgeEntryCount = info.unpackedEntries.size();
            if (info.unpackedEntries.empty())
            {
                info.error = "no unpacked .data entries found";
            }
            return info;
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - directory scan and package kinds
        void RescanInternal(bool forgeOnly)
        {
            // The worker holds pointers into g_mods; join it before replacing them.
            StopWorker();
            const std::filesystem::path directory = ModsDirectory();
            const auto enabled = ReadEnabledNames();

            std::vector<ModInfo> discovered;
            std::error_code error;
            if (directory.empty() || !std::filesystem::exists(directory, error))
            {
                if (!directory.empty())
                {
                    std::filesystem::create_directories(directory, error);
                }
                spdlog::info("[mods] directory ready={} path={}", !error, Paths::ToUtf8(directory.wstring()));
            }
            else
            {
                auto iterator = std::filesystem::recursive_directory_iterator(directory, error);
                const std::filesystem::recursive_directory_iterator end;
                while (iterator != end)
                {
                    const auto& entry = *iterator;
                    try
                    {
                        if (entry.is_directory())
                        {
                            if (IsForgeDirectory(entry.path()))
                            {
                                // An unpacked archive folder is a package leaf.
                                iterator.disable_recursion_pending();
                                std::string name = Paths::ToUtf8(std::filesystem::relative(entry.path(), directory).wstring());
                                std::ranges::replace(name, '\\', '/');
                                const bool isEnabled = enabled.contains(name);
                                ModInfo info = DescribeUnpackedArchive(entry.path(), std::move(name), isEnabled);
                                if (info.unpackedEntries.empty())
                                {
                                    spdlog::warn("[mods] package warning name={} reason={}", info.name, info.error);
                                }
                                else
                                {
                                    spdlog::debug("[mods] unpacked archive={} entries={}", info.targetArchive, info.unpackedEntries.size());
                                    discovered.push_back(std::move(info));
                                }
                            }
                        }
                        else if (entry.is_regular_file() && IsSupportedFile(entry.path()) && (!forgeOnly || IsForgeFile(entry.path())))
                        {
                            // Store a path relative to the mods folder so nested files
                            // have unique names and keep their identity across rescans.
                            std::string name = Paths::ToUtf8(std::filesystem::relative(entry.path(), directory).wstring());
                            std::ranges::replace(name, '\\', '/');
                            ModInfo info = DescribeMod(entry.path(), std::move(name), enabled);
                            if (!info.error.empty())
                            {
                                spdlog::warn("[mods] package warning name={} reason={}", info.name, info.error);
                            }
                            discovered.push_back(std::move(info));
                        }
                    }
                    catch (const std::exception& exception)
                    {
                        spdlog::warn("[mods] package skipped reason={}", exception.what());
                    }
                    iterator.increment(error);
                }
                std::ranges::sort(discovered, [](const ModInfo& left, const ModInfo& right) { return left.name < right.name; });
            }

            ClearPendingHashes();
            g_mods = std::move(discovered);
            RebuildActiveMap();
            StartWorker();
            spdlog::info("[mods] rescan directory={} mods={} active_textures={} forge_only={} t=+{}ms",
                         Paths::ToUtf8(directory.wstring()),
                         g_mods.size(),
                         g_active.size(),
                         forgeOnly,
                         Logging::ElapsedMilliseconds());
        }

    } // namespace

    void Initialize(HMODULE module)
    {
        g_module = module;
    }

    std::string ForgeArchiveName(std::string_view archivePath)
    {
        const std::size_t separator = archivePath.find_last_of("/\\");
        const std::string_view fileName = separator == std::string_view::npos ? archivePath : archivePath.substr(separator + 1U);
        return LowerCaseAscii(fileName);
    }

    void InitializeForgeRedirects()
    {
        RescanInternal(true);
        ModForgeHook::InstallFileRedirect();
        g_forgeInitialized.store(true, std::memory_order_release);
    }

    bool ResolveForgeFileRedirect(std::string_view gamePath, std::filesystem::path& redirectPath)
    {
        if (gamePath.empty() || !g_hasForgeFileRedirects.load(std::memory_order_acquire))
        {
            return false;
        }

        const std::string archive = ForgeArchiveName(gamePath);
        const std::scoped_lock lock(g_redirectMutex);
        const auto found = g_forgeFileRedirects.find(archive);
        if (found == g_forgeFileRedirects.end())
        {
            return false;
        }
        redirectPath = found->second;
        return true;
    }

    bool GetForgeArchivePatches(std::string_view archivePath, ForgePatchSnapshot& snapshot)
    {
        if (archivePath.empty())
        {
            return false;
        }

        const std::string archive = ForgeArchiveName(archivePath);
        const std::scoped_lock lock(g_forgeMutex);
        const auto found = g_forgeArchivePatches.find(archive);
        if (found == g_forgeArchivePatches.end() || found->second.empty())
        {
            return false;
        }
        snapshot.patches = found->second;
        snapshot.revision = g_forgeRevision.load(std::memory_order_relaxed);
        return true;
    }

    std::filesystem::path ModsDirectory()
    {
        if (g_module == nullptr)
        {
            return {};
        }
        const std::filesystem::path modulePath = Paths::GetModulePath(g_module);
        if (modulePath.empty())
        {
            return {};
        }
        return modulePath.parent_path() / "mods";
    }

    void InstallForge()
    {
        ModForgeHook::InstallFileRedirect();
        if (!g_forgeInitialized.load(std::memory_order_acquire))
        {
            RescanInternal(true);
            g_forgeInitialized.store(true, std::memory_order_release);
        }
    }

    void Install(IDirect3DDevice9* device)
    {
        g_device = device;
        ModTextureHook::Install(device);
        Rescan();
    }

    void Rescan()
    {
        RescanInternal(false);
    }

    const std::vector<ModInfo>& Mods()
    {
        return g_mods;
    }

    void SetEnabled(std::string_view name, bool enabled)
    {
        for (ModInfo& mod : g_mods)
        {
            if (mod.name != name)
            {
                continue;
            }
            mod.enabled = enabled;
            if (mod.kind == ModKind::Texture)
            {
                RebuildTextureMap();
                // Hashes and created textures remain valid across toggles, so
                // enabling a mod does not force a wave of rehashing and decoding.
                StartWorker();
            }
            else
            {
                RebuildForgeMaps();
            }
            PersistEnabledNames();
            spdlog::info("[mods] toggled name={} enabled={} active_textures={}", mod.name, enabled, g_active.size());
            return;
        }
    }

    void SetFolderEnabled(std::string_view folder, bool enabled, bool forgeMods)
    {
        bool changed = false;
        for (ModInfo& mod : g_mods)
        {
            const bool modIsForge = mod.kind == ModKind::Forge || mod.kind == ModKind::Unpacked;
            if (modIsForge != forgeMods)
            {
                continue;
            }
            if (mod.name.starts_with(folder) && mod.name.size() > folder.size() && mod.name[folder.size()] == '/')
            {
                mod.enabled = enabled;
                changed = true;
            }
        }
        if (!changed)
        {
            return;
        }
        if (forgeMods)
        {
            RebuildForgeMaps();
        }
        else
        {
            RebuildTextureMap();
            StartWorker();
        }
        PersistEnabledNames();
        spdlog::info("[mods] folder toggled folder={} enabled={} forge={} active_textures={}", folder, enabled, forgeMods, g_active.size());
    }

    bool HasActiveMods()
    {
        return !g_active.empty() || g_hasForgeFileRedirects.load(std::memory_order_acquire) || g_hasForgeArchivePatches.load(std::memory_order_acquire);
    }

    void LogStatus()
    {
        std::size_t enabled = 0;
        std::size_t forgeMods = 0;
        for (const ModInfo& mod : g_mods)
        {
            enabled += mod.enabled ? 1U : 0U;
            forgeMods += (mod.kind == ModKind::Forge || mod.kind == ModKind::Unpacked) ? 1U : 0U;
        }

        std::size_t forgePatches = 0;
        {
            const std::scoped_lock lock(g_forgeMutex);
            for (const auto& [archive, patches] : g_forgeArchivePatches)
            {
                forgePatches += patches.size();
            }
        }
        spdlog::info("[mods] status directory={} mods={} enabled={} active_textures={} forge_mods={} forge_patches={}",
                     Paths::ToUtf8(ModsDirectory().wstring()),
                     g_mods.size(),
                     enabled,
                     g_active.size(),
                     forgeMods,
                     forgePatches);
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity) - lookup and queueing
    IDirect3DBaseTexture9* ResolveTexture(IDirect3DBaseTexture9* texture)
    {
        if (texture == nullptr || g_active.empty() || g_device == nullptr)
        {
            return texture;
        }

        if (texture->GetType() != D3DRTYPE_TEXTURE)
        {
            return texture;
        }
        TextureHashData stored;
        if (!GetStoredHash(texture, stored))
        {
            // LockRect + CRC is spread across frames; keep the texture alive
            // so its pointer stays valid until the hash is computed.
            if (!g_hashSources.contains(texture) && g_pendingHashes.size() < MAX_HASH_PENDING)
            {
                texture->AddRef();
                g_hashSources.insert(texture);
                g_pendingHashes.push_back(texture);
            }
            return texture;
        }

        const ModArchive::Entry* replacement = nullptr;
        if (stored.crc64 != 0U)
        {
            const auto byCrc64 = g_active.find(stored.crc64);
            if (byCrc64 != g_active.end())
            {
                replacement = byCrc64->second;
            }
        }
        if (replacement == nullptr && stored.crc32 != 0U)
        {
            const auto byCrc32 = g_active.find(stored.crc32);
            if (byCrc32 != g_active.end())
            {
                replacement = byCrc32->second;
            }
        }
        if (replacement == nullptr)
        {
            return texture;
        }

        auto created = g_textureCache.find(replacement->hash);
        if (created == g_textureCache.end())
        {
            DdsTexture::DecodedImage readyImage;
            bool haveReady = false;
            {
                const std::scoped_lock lock(g_readyMutex);
                const auto found = std::ranges::find_if(g_ready, [&replacement](const ReadyImage& item) { return item.source == replacement; });
                if (found != g_ready.end())
                {
                    readyImage = std::move(found->image);
                    g_ready.erase(found);
                    haveReady = true;
                }
            }
            if (haveReady)
            {
                g_readyCv.notify_all();
                IDirect3DTexture9* const uploaded = UploadDecoded(readyImage);
                if (uploaded == nullptr)
                {
                    if (++g_failedAttempts[replacement] < 3)
                    {
                        RequestPriority(replacement);
                        return texture;
                    }
                    g_textureCache.emplace(replacement->hash, nullptr);
                    return texture;
                }
                spdlog::info("[mods] replacement applied name={} hash=0x{:016X} bytes={}", replacement->name, replacement->hash, readyImage.data.size());
                created = g_textureCache.emplace(replacement->hash, uploaded).first;
                g_replacementSource[replacement->hash] = replacement;
            }
            else
            {
                // Decoding a large texture here stalls rendering for hundreds
                // of milliseconds. Ask the worker to prioritise it instead and
                // use the original texture for this one frame.
                RequestPriority(replacement);
                return texture;
            }
        }
        return created->second != nullptr ? static_cast<IDirect3DBaseTexture9*>(created->second) : texture;
    }

    void Tick()
    {
        const std::size_t hashes = std::min(HASHES_PER_FRAME, g_pendingHashes.size());
        for (std::size_t i = 0; i < hashes; ++i)
        {
            IDirect3DBaseTexture9* const texture = g_pendingHashes.front();
            g_pendingHashes.erase(g_pendingHashes.begin());
            g_hashSources.erase(texture);

            TextureHashData data;
            ModTextureHash::Hash computed;
            if (texture->GetType() == D3DRTYPE_TEXTURE && ModTextureHash::Compute(static_cast<IDirect3DTexture9*>(texture), computed, g_needCrc64))
            {
                data.crc64 = computed.crc64;
                data.crc32 = computed.crc32;
            }
            data.crc64Computed = g_needCrc64;
            texture->SetPrivateData(TEXTURE_HASH_GUID, &data, sizeof(data), 0);
            texture->Release();
        }

        // Stop speculative decoding once the cache is full, but keep consuming
        // requested images: dropping them would leave their textures unmodded.
        g_preloadFull.store(g_textureCache.size() >= MAX_PRELOADED);

        std::vector<ReadyImage> batch;
        {
            const std::scoped_lock lock(g_readyMutex);
            const std::size_t count = std::min(UPLOADS_PER_FRAME, g_ready.size());
            for (std::size_t i = 0; i < count; ++i)
            {
                batch.push_back(std::move(g_ready.front()));
                g_ready.pop_front();
            }
        }
        if (!batch.empty())
        {
            g_readyCv.notify_all();
        }
        for (const ReadyImage& item : batch)
        {
            const auto active = g_active.find(item.hash);
            if (active == g_active.end() || active->second != item.source || g_textureCache.contains(item.hash))
            {
                continue;
            }
            IDirect3DTexture9* const texture = UploadDecoded(item.image);
            if (texture == nullptr)
            {
                spdlog::warn("[mods] upload failed hash=0x{:016X}", item.hash);
                if (++g_failedAttempts[item.source] < 3)
                {
                    RequestPriority(item.source);
                }
                else
                {
                    g_textureCache.emplace(item.hash, nullptr);
                    g_replacementSource[item.hash] = item.source;
                }
                continue;
            }
            spdlog::info("[mods] replacement applied hash=0x{:016X} bytes={}", item.hash, item.image.data.size());
            g_textureCache.emplace(item.hash, texture);
            g_replacementSource[item.hash] = item.source;
        }
    }

    void OnDeviceReset()
    {
        // Hashes live on the texture objects; pending references are the only
        // state that must be dropped before the device is reset.
        ClearPendingHashes();
    }

    void UpdateDevice(IDirect3DDevice9* device)
    {
        if (device == nullptr || device == g_device)
        {
            return;
        }
        for (auto& [hash, texture] : g_textureCache)
        {
            if (texture != nullptr)
            {
                texture->Release();
            }
        }
        g_textureCache.clear();
        g_replacementSource.clear();
        g_failedAttempts.clear();
        g_device = device;
    }

    void Shutdown()
    {
        ModForgeHook::Shutdown();
        ClearPendingHashes();
        g_stopWorker.store(true);
        g_readyCv.notify_all();
        if (g_worker.joinable())
        {
            g_worker.join();
        }
        {
            const std::scoped_lock lock(g_readyMutex);
            g_ready.clear();
            g_requested.clear();
        }
        for (auto& [hash, texture] : g_textureCache)
        {
            if (texture != nullptr)
            {
                texture->Release();
            }
        }
        g_textureCache.clear();
        g_replacementSource.clear();
        g_failedAttempts.clear();
        {
            const std::scoped_lock lock(g_forgeMutex);
            g_forgeArchivePatches.clear();
            g_hasForgeArchivePatches.store(false, std::memory_order_release);
        }
        {
            const std::scoped_lock lock(g_redirectMutex);
            g_forgeFileRedirects.clear();
            g_hasForgeFileRedirects.store(false, std::memory_order_release);
        }
    }
} // namespace AltairFix::Game::ModLoader
