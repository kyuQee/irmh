#include "mojang_jre_provider.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <cstdint>

namespace
{
    constexpr const char* TAG = "MojangJreProvider";
    constexpr const char* MOJANG_RUNTIME_MANIFEST_URL =
        "https://launchermeta.mojang.com/v1/products/java-runtime/2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json";
}

namespace irmh
{
    MojangJreProvider::MojangJreProvider(DownloadHandler& downloadHandler)
        : _downloadHandler(downloadHandler)
    {
    }

    std::string MojangJreProvider::detectMojangPlatformKey()
    {
#if defined(_WIN32)
        return "windows-x64";
#elif defined(__APPLE__)
#if defined(__aarch64__)
        return "mac-os-arm64";
#else
        return "mac-os";
#endif
#else
        return "linux";
#endif
    }

    std::optional<std::filesystem::path> MojangJreProvider::ensureRuntimeInstalled(
        const std::string& runtimeComponentName,
        IntegrityMode integrityMode,
        IntegrityReport* outReport)
    {
        std::filesystem::path runtimeInstallDir =
            StorageHandler::getRuntimePath() / "mojang" / runtimeComponentName;

#ifdef _WIN32
        std::filesystem::path javaExecutable = runtimeInstallDir / "bin" / "javaw.exe";
#else
        std::filesystem::path javaExecutable = runtimeInstallDir / "bin" / "java";
#endif

        if (integrityMode == IntegrityMode::NONE && std::filesystem::exists(javaExecutable))
        {
            Console::info(TAG, "Using cached JRE: %s", javaExecutable.string().c_str());
            return javaExecutable;
        }

        const bool forceRefresh = (integrityMode == IntegrityMode::FULL);

        auto allRuntimesJson = _downloadHandler.fetchJson(
            MOJANG_RUNTIME_MANIFEST_URL,
            StorageHandler::getCachePath() / "mojang_runtimes.json",
            forceRefresh
        );

        if (!allRuntimesJson.has_value())
        {
            // Offline fallback in FAST mode if executable is already present
            if (integrityMode == IntegrityMode::FAST && std::filesystem::exists(javaExecutable))
            {
                Console::warn(TAG, "Could not fetch JRE manifest; using existing JRE: %s", javaExecutable.string().c_str());
                return javaExecutable;
            }
            return std::nullopt;
        }

        std::string platformKey = detectMojangPlatformKey();

        if (!allRuntimesJson->contains(platformKey) ||
            !(*allRuntimesJson)[platformKey].contains(runtimeComponentName) ||
            (*allRuntimesJson)[platformKey][runtimeComponentName].empty())
        {
            Console::error(TAG, "Runtime '%s' not found for platform '%s'",
                           runtimeComponentName.c_str(), platformKey.c_str());
            return std::nullopt;
        }

        const auto& manifestEntry = (*allRuntimesJson)[platformKey][runtimeComponentName][0]["manifest"];
        std::string componentManifestUrl = manifestEntry["url"].get<std::string>();
        std::string componentManifestSha1 = manifestEntry.value("sha1", "");

        auto componentManifest = _downloadHandler.fetchJson(
            componentManifestUrl,
            StorageHandler::getCachePath() / ("jre_" + runtimeComponentName + ".json"),
            false,
            integrityMode == IntegrityMode::FULL ? componentManifestSha1 : ""
        );

        if (!componentManifest.has_value() || !componentManifest->contains("files"))
            return std::nullopt;

        std::vector<DownloadRequest> downloadRequests;
        std::vector<std::filesystem::path> executableFiles;

        for (const auto& [relativePath, fileInfo] : (*componentManifest)["files"].items())
        {
            std::filesystem::path targetPath = runtimeInstallDir / relativePath;
            std::string entryType = fileInfo.value("type", "");

            if (entryType == "directory")
            {
                std::error_code ec;
                std::filesystem::create_directories(targetPath, ec);
            }
            else if (entryType == "file" && fileInfo.contains("downloads") && fileInfo["downloads"].contains("raw"))
            {
                const auto& rawInfo = fileInfo["downloads"]["raw"];
                DownloadRequest req;
                req.url = rawInfo["url"].get<std::string>();
                req.destination = targetPath;
                req.overwriteExisting = false;
                req.expectedSha1 = rawInfo.value("sha1", "");
                req.expectedSize = rawInfo.value<std::uintmax_t>("size", 0);

                downloadRequests.push_back(std::move(req));

                if (fileInfo.value("executable", false))
                    executableFiles.push_back(targetPath);
            }
        }

        if (!_downloadHandler.downloadBatchAndWait(
                downloadRequests,
                "JRE:" + runtimeComponentName,
                integrityMode,
                outReport))
        {
            Console::error(TAG, "Failed to verify/download JRE component: %s", runtimeComponentName.c_str());
            return std::nullopt;
        }

#ifndef _WIN32
        for (const auto& executablePath : executableFiles)
        {
            std::error_code ec;
            std::filesystem::permissions(
                executablePath,
                std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
                std::filesystem::perm_options::add,
                ec
            );
        }
#endif

        return javaExecutable;
    }
}
