#include "mojang_jre_provider.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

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
        const std::string& runtimeComponentName)
    {
        std::filesystem::path runtimeInstallDir =
            StorageHandler::getRuntimePath() / "mojang" / runtimeComponentName;

#ifdef _WIN32
        std::filesystem::path javaExecutable = runtimeInstallDir / "bin" / "javaw.exe";
#else
        std::filesystem::path javaExecutable = runtimeInstallDir / "bin" / "java";
#endif

        if (std::filesystem::exists(javaExecutable))
        {
            Console::info(TAG, "Using cached JRE: %s", javaExecutable.string().c_str());
            return javaExecutable;
        }

        auto allRuntimesJson = _downloadHandler.fetchJson(
            MOJANG_RUNTIME_MANIFEST_URL,
            StorageHandler::getCachePath() / "mojang_runtimes.json"
        );

        if (!allRuntimesJson.has_value())
            return std::nullopt;

        std::string platformKey = detectMojangPlatformKey();

        if (!allRuntimesJson->contains(platformKey) ||
            !(*allRuntimesJson)[platformKey].contains(runtimeComponentName) ||
            (*allRuntimesJson)[platformKey][runtimeComponentName].empty())
        {
            Console::error(TAG, "Runtime '%s' not found for platform '%s'",
                           runtimeComponentName.c_str(), platformKey.c_str());
            return std::nullopt;
        }

        std::string componentManifestUrl =
            (*allRuntimesJson)[platformKey][runtimeComponentName][0]["manifest"]["url"].get<std::string>();

        auto componentManifest = _downloadHandler.fetchJson(
            componentManifestUrl,
            StorageHandler::getCachePath() / ("jre_" + runtimeComponentName + ".json")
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
                std::string fileUrl = fileInfo["downloads"]["raw"]["url"].get<std::string>();
                downloadRequests.push_back({fileUrl, targetPath, false});

                if (fileInfo.value("executable", false))
                    executableFiles.push_back(targetPath);
            }
        }

        if (!_downloadHandler.downloadBatchAndWait(downloadRequests, "JRE:" + runtimeComponentName))
        {
            Console::error(TAG, "Failed to download JRE component: %s", runtimeComponentName.c_str());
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
