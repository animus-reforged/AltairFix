#include "Mods/ModForgeHook.h"

#include "Logging/Logging.h"
#include "Mods/ForgePacker.h"
#include "Mods/ModLoader.h"
#include "Paths/Paths.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

namespace AltairFix::Game::ModForgeHook
{
    namespace
    {
        struct CreateFileAImport
        {
            ULONG_PTR* slot = nullptr;
            ULONG_PTR original = 0;
        };

        using CreateFileAFn = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

        CreateFileAFn g_createFileA = nullptr;
        ULONG_PTR* g_createFileAIat = nullptr;
        ULONG_PTR g_createFileAOriginal = 0;

        [[nodiscard]] bool EqualsIgnoreCase(std::string_view left, std::string_view right)
        {
            if (left.size() != right.size())
            {
                return false;
            }
            for (std::size_t index = 0; index < left.size(); ++index)
            {
                const auto l = static_cast<unsigned char>(left[index]);
                const auto r = static_cast<unsigned char>(right[index]);
                if (std::tolower(l) != std::tolower(r))
                {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool HasForgeExtension(std::string_view path)
        {
            return path.size() >= 6U && EqualsIgnoreCase(path.substr(path.size() - 6U), ".forge");
        }

        [[nodiscard]] std::string_view ImportName(const std::uint8_t* base, std::size_t imageSize, std::uint32_t rva)
        {
            if (rva >= imageSize)
            {
                return {};
            }
            const char* text = reinterpret_cast<const char*>(base + rva);
            const std::size_t maxLength = imageSize - rva;
            std::size_t length = 0;
            while (length < maxLength && text[length] != '\0')
            {
                ++length;
            }
            return length == maxLength ? std::string_view{} : std::string_view{text, length};
        }

        [[nodiscard]] CreateFileAImport FindCreateFileAImport(std::uint8_t* module, std::size_t imageSize, const IMAGE_IMPORT_DESCRIPTOR* imports,
                                                              std::size_t descriptorCount)
        {
            for (std::size_t index = 0; index < descriptorCount; ++index)
            {
                if (imports[index].Name == 0)
                {
                    break;
                }
                if (!EqualsIgnoreCase(ImportName(module, imageSize, imports[index].Name), "KERNEL32.dll") || imports[index].OriginalFirstThunk == 0 ||
                    imports[index].FirstThunk == 0)
                {
                    continue;
                }

                const auto* const originalThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(module + imports[index].OriginalFirstThunk);
                auto* const firstThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(module + imports[index].FirstThunk);
                for (std::size_t thunk = 0; originalThunk[thunk].u1.AddressOfData != 0; ++thunk)
                {
                    if (IMAGE_SNAP_BY_ORDINAL32(originalThunk[thunk].u1.Ordinal))
                    {
                        continue;
                    }

                    const auto nameRva = static_cast<std::uint32_t>(originalThunk[thunk].u1.AddressOfData);
                    if (nameRva >= imageSize)
                    {
                        continue;
                    }
                    if (!EqualsIgnoreCase(ImportName(module, imageSize, nameRva + static_cast<std::uint32_t>(offsetof(IMAGE_IMPORT_BY_NAME, Name))),
                                          "CreateFileA"))
                    {
                        continue;
                    }

                    return {.slot = &firstThunk[thunk].u1.Function, .original = firstThunk[thunk].u1.Function};
                }
            }
            return {};
        }

        struct PatchedForgeCache
        {
            std::filesystem::path basePath;
            std::uint64_t revision = 0;
            std::filesystem::path tempPath;
        };

        std::mutex g_patchedForgeMutex;
        std::unordered_map<std::string, PatchedForgeCache> g_patchedForges;
        std::unordered_map<std::string, std::shared_ptr<std::mutex>> g_patchedForgeBuildMutexes;

        [[nodiscard]] std::shared_ptr<std::mutex> GetBuildMutex(const std::string& key)
        {
            const std::scoped_lock lock(g_patchedForgeMutex);
            auto& mutex = g_patchedForgeBuildMutexes[key];
            if (mutex == nullptr)
            {
                mutex = std::make_shared<std::mutex>();
            }
            return mutex;
        }

        [[nodiscard]] std::filesystem::path GetPatchedForge(std::string_view archiveName, const std::filesystem::path& basePath,
                                                            const ModLoader::ForgePatchSnapshot& snapshot, std::string& error)
        {
            const std::string key = ModLoader::ForgeArchiveName(archiveName);
            {
                const std::scoped_lock lock(g_patchedForgeMutex);
                const auto found = g_patchedForges.find(key);
                if (found != g_patchedForges.end() && found->second.revision == snapshot.revision && found->second.basePath == basePath &&
                    std::filesystem::exists(found->second.tempPath))
                {
                    return found->second.tempPath;
                }
            }

            const std::shared_ptr<std::mutex> buildMutex = GetBuildMutex(key);
            const std::scoped_lock buildLock(*buildMutex);

            {
                const std::scoped_lock lock(g_patchedForgeMutex);
                const auto found = g_patchedForges.find(key);
                if (found != g_patchedForges.end() && found->second.revision == snapshot.revision && found->second.basePath == basePath &&
                    std::filesystem::exists(found->second.tempPath))
                {
                    return found->second.tempPath;
                }
            }

            std::error_code directoryError;
            const std::filesystem::path cacheDirectory = std::filesystem::temp_directory_path(directoryError) / "AltairFix" / "ForgeCache";
            if (directoryError)
            {
                error = "could not resolve temporary directory";
                return {};
            }
            std::filesystem::create_directories(cacheDirectory, directoryError);
            if (directoryError)
            {
                error = "could not create temporary forge directory";
                return {};
            }

            std::filesystem::path tempPath =
                cacheDirectory / (key + "." + std::to_string(snapshot.revision) + "." + std::to_string(GetTickCount64()) + ".forge");
            if (!ForgePacker::BuildPatchedForge(basePath, snapshot.patches, tempPath, error))
            {
                std::error_code removeError;
                std::filesystem::remove(tempPath, removeError);
                return {};
            }

            {
                const std::scoped_lock lock(g_patchedForgeMutex);
                const auto found = g_patchedForges.find(key);
                if (found != g_patchedForges.end() && !found->second.tempPath.empty())
                {
                    std::error_code removeError;
                    std::filesystem::remove(found->second.tempPath, removeError);
                }
                g_patchedForges[key] = PatchedForgeCache{.basePath = basePath, .revision = snapshot.revision, .tempPath = tempPath};
            }
            spdlog::info("[mods] forge patch built archive={} base={} temp={}", key, basePath.string(), tempPath.filename().string());
            return tempPath;
        }

        [[nodiscard]] std::filesystem::path ResolveGameArchivePath(std::string_view fileName)
        {
            std::filesystem::path path(fileName);
            if (path.is_absolute())
            {
                return path;
            }
            const std::filesystem::path modulePath = Paths::GetModulePath(GetModuleHandleW(nullptr));
            return modulePath.empty() ? path : modulePath.parent_path() / path;
        }

        // NOLINTNEXTLINE(readability-function-cognitive-complexity) - redirect and fallback paths
        HANDLE WINAPI HookCreateFileA(LPCSTR fileName, DWORD desiredAccess, DWORD shareMode, LPSECURITY_ATTRIBUTES securityAttributes,
                                      DWORD creationDisposition, DWORD flagsAndAttributes, HANDLE templateFile)
        {
            if (fileName != nullptr && HasForgeExtension(fileName))
            {
                try
                {
                    std::filesystem::path redirect;
                    const bool hasRedirect = ModLoader::ResolveForgeFileRedirect(fileName, redirect) && !redirect.empty();
                    ModLoader::ForgePatchSnapshot snapshot;
                    const bool hasPatches = ModLoader::GetForgeArchivePatches(fileName, snapshot) && !snapshot.patches.empty();

                    if (hasRedirect || hasPatches)
                    {
                        const std::filesystem::path basePath = hasRedirect ? redirect : ResolveGameArchivePath(fileName);

                        if (hasPatches)
                        {
                            std::string buildError;
                            const std::filesystem::path temp = GetPatchedForge(fileName, basePath, snapshot, buildError);
                            if (!temp.empty())
                            {
                                HANDLE handle = CreateFileW(temp.c_str(),
                                                            desiredAccess,
                                                            shareMode,
                                                            securityAttributes,
                                                            creationDisposition,
                                                            flagsAndAttributes,
                                                            templateFile);
                                if (handle != INVALID_HANDLE_VALUE)
                                {
                                    spdlog::info("[mods] forge patch open archive={} temp={}", fileName, temp.filename().string());
                                    return handle;
                                }
                                spdlog::warn("[mods] forge patch open failed archive={} reason=open-failed", fileName);
                            }
                            else
                            {
                                spdlog::warn("[mods] forge patch build failed archive={} reason={}", fileName, buildError);
                            }
                        }

                        if (hasRedirect)
                        {
                            HANDLE handle = CreateFileW(redirect.c_str(),
                                                        desiredAccess,
                                                        shareMode,
                                                        securityAttributes,
                                                        creationDisposition,
                                                        flagsAndAttributes,
                                                        templateFile);
                            if (handle != INVALID_HANDLE_VALUE)
                            {
                                spdlog::info("[mods] forge redirect open archive={} mod={}", fileName, redirect.filename().string());
                                return handle;
                            }
                            spdlog::warn("[mods] forge redirect open failed archive={} mod={}", fileName, redirect.filename().string());
                        }
                    }
                }
                catch (...)
                {
                    spdlog::debug("[mods] forge redirect lookup failed");
                }
            }

            if (g_createFileA == nullptr)
            {
                return INVALID_HANDLE_VALUE;
            }
            HANDLE handle = g_createFileA(fileName, desiredAccess, shareMode, securityAttributes, creationDisposition, flagsAndAttributes, templateFile);
            if (fileName != nullptr && HasForgeExtension(fileName))
            {
                spdlog::debug("[mods] forge open path={}", fileName);
            }
            return handle;
        }
    } // namespace

    void InstallFileRedirect()
    {
        if (g_createFileAIat != nullptr)
        {
            return;
        }

        std::error_code cleanupError;
        std::filesystem::remove_all(std::filesystem::temp_directory_path(cleanupError) / "AltairFix" / "ForgeCache", cleanupError);

        auto* const module = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
        if (module == nullptr)
        {
            spdlog::warn("[mods] forge redirect skipped reason=missing-module");
            return;
        }

        const auto* const dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE || dosHeader->e_lfanew <= 0)
        {
            spdlog::warn("[mods] forge redirect skipped reason=invalid-dos-header");
            return;
        }

        const auto* const ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS32*>(module + dosHeader->e_lfanew);
        if (ntHeaders->Signature != IMAGE_NT_SIGNATURE || ntHeaders->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        {
            spdlog::warn("[mods] forge redirect skipped reason=invalid-nt-header");
            return;
        }

        const std::size_t imageSize = ntHeaders->OptionalHeader.SizeOfImage;
        const IMAGE_DATA_DIRECTORY& importDirectory = ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (importDirectory.VirtualAddress >= imageSize || importDirectory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
            importDirectory.Size > imageSize - importDirectory.VirtualAddress)
        {
            spdlog::warn("[mods] forge redirect skipped reason=invalid-import-directory");
            return;
        }

        const auto* const imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(module + importDirectory.VirtualAddress);
        const std::size_t descriptorCount = importDirectory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
        const CreateFileAImport import = FindCreateFileAImport(module, imageSize, imports, descriptorCount);
        if (import.slot == nullptr)
        {
            spdlog::warn("[mods] forge redirect skipped reason=CreateFileA-import-not-found");
            return;
        }

        // NOLINTNEXTLINE(performance-no-int-to-ptr) - IAT entries store function pointers as integers.
        g_createFileA = reinterpret_cast<CreateFileAFn>(import.original);
        g_createFileAIat = import.slot;
        g_createFileAOriginal = import.original;

        DWORD previousProtection = 0;
        if (VirtualProtect(g_createFileAIat, sizeof(ULONG_PTR), PAGE_READWRITE, &previousProtection) == FALSE)
        {
            g_createFileA = nullptr;
            g_createFileAIat = nullptr;
            g_createFileAOriginal = 0;
            spdlog::warn("[mods] forge redirect skipped reason=virtual-protect-failed");
            return;
        }
        *g_createFileAIat = reinterpret_cast<ULONG_PTR>(&HookCreateFileA);
        DWORD ignored = 0;
        VirtualProtect(g_createFileAIat, sizeof(ULONG_PTR), previousProtection, &ignored);
        spdlog::info("[mods] forge redirect hook installed target=CreateFileA slot=0x{:X} original=0x{:X}",
                     reinterpret_cast<std::uintptr_t>(g_createFileAIat),
                     g_createFileAOriginal);
    }

    void Shutdown()
    {
        if (g_createFileAIat != nullptr)
        {
            DWORD previousProtection = 0;
            if (VirtualProtect(g_createFileAIat, sizeof(ULONG_PTR), PAGE_READWRITE, &previousProtection) != FALSE)
            {
                if (*g_createFileAIat == reinterpret_cast<ULONG_PTR>(&HookCreateFileA))
                {
                    *g_createFileAIat = g_createFileAOriginal;
                }
                DWORD ignored = 0;
                VirtualProtect(g_createFileAIat, sizeof(ULONG_PTR), previousProtection, &ignored);
            }
            g_createFileA = nullptr;
            g_createFileAIat = nullptr;
            g_createFileAOriginal = 0;
        }
        std::error_code cleanupError;
        std::filesystem::remove_all(std::filesystem::temp_directory_path(cleanupError) / "AltairFix" / "ForgeCache", cleanupError);
    }
} // namespace AltairFix::Game::ModForgeHook
