#include "minecraft_manager.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

namespace
{
    constexpr const char* TAG = "MinecraftManager";
    constexpr const char* VERSION_MANIFEST_URL =
        "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";
}

namespace irmh
{
    MinecraftManager::MinecraftManager(DownloadHandler& downloadHandler)
        : _downloadHandler(downloadHandler),
          _modLoaderHandler(downloadHandler)
    {
    }

    bool MinecraftManager::isLibraryAllowedOnCurrentOs(const nlohmann::json& libraryJson)
    {
        if (!libraryJson.contains("rules"))
            return true;

#if defined(_WIN32)
        const std::string currentOs = "windows";
#elif defined(__APPLE__)
        const std::string currentOs = "osx";
#else
        const std::string currentOs = "linux";
#endif

        bool allowed = false;
        for (const auto& rule : libraryJson["rules"])
        {
            bool applies = true;
            if (rule.contains("os") && rule["os"].contains("name"))
                applies = (rule["os"]["name"].get<std::string>() == currentOs);

            if (applies)
                allowed = (rule.value("action", "allow") == "allow");
        }

        return allowed;
    }

    std::optional<ResolvedMinecraftVersion> MinecraftManager::installVersion(
        const std::string& minecraftVersion,
        ModLoaderType loaderType,
        const std::string& loaderVersion)
    {
        auto manifestJson = _downloadHandler.fetchJson(
            VERSION_MANIFEST_URL,
            StorageHandler::getCachePath() / "version_manifest_v2.json"
        );

        if (!manifestJson.has_value() || !manifestJson->contains("versions"))
            return std::nullopt;

        std::string versionJsonUrl;
        for (const auto& entry : (*manifestJson)["versions"])
        {
            if (entry.value("id", "") == minecraftVersion)
            {
                versionJsonUrl = entry.value("url", "");
                break;
            }
        }

        if (versionJsonUrl.empty())
        {
            Console::error(TAG, "Minecraft version not found: %s", minecraftVersion.c_str());
            return std::nullopt;
        }

        std::filesystem::path versionDir = StorageHandler::getVersionsPath() / minecraftVersion;
        auto versionJson = _downloadHandler.fetchJson(
            versionJsonUrl,
            versionDir / (minecraftVersion + ".json")
        );

        if (!versionJson.has_value())
            return std::nullopt;

        ResolvedMinecraftVersion resolved;
        resolved.versionId = minecraftVersion;
        resolved.mainClass = versionJson->value("mainClass", "net.minecraft.client.main.Main");

        if (versionJson->contains("javaVersion"))
        {
            resolved.javaRuntimeComponent =
                (*versionJson)["javaVersion"].value("component", "java-runtime-gamma");
            resolved.requiredJavaMajor =
                (*versionJson)["javaVersion"].value("majorVersion", 17);
        }

        std::vector<DownloadRequest> coreDownloads;

        resolved.clientJarPath = versionDir / (minecraftVersion + ".jar");
        if (versionJson->contains("downloads") && (*versionJson)["downloads"].contains("client"))
        {
            coreDownloads.push_back({
                (*versionJson)["downloads"]["client"]["url"].get<std::string>(),
                resolved.clientJarPath,
                false
            });
        }

        if (versionJson->contains("libraries"))
        {
            for (const auto& lib : (*versionJson)["libraries"])
            {
                if (!isLibraryAllowedOnCurrentOs(lib))
                    continue;

                if (lib.contains("downloads") && lib["downloads"].contains("artifact"))
                {
                    const auto& artifact = lib["downloads"]["artifact"];
                    std::filesystem::path libPath =
                        StorageHandler::getLibrariesPath() / artifact["path"].get<std::string>();

                    coreDownloads.push_back({artifact["url"].get<std::string>(), libPath, false});
                    resolved.classpathEntries.push_back(libPath);
                }
            }
        }

        auto loaderProfile = _modLoaderHandler.resolveLoaderProfile(
            loaderType, minecraftVersion, loaderVersion
        );

        if (!loaderProfile.has_value())
            return std::nullopt;

        if (!loaderProfile->mainClass.empty())
            resolved.mainClass = loaderProfile->mainClass;

        for (const auto& req : loaderProfile->libraryDownloads)
            coreDownloads.push_back(req);
        for (const auto& path : loaderProfile->libraryPaths)
            resolved.classpathEntries.push_back(path);

        resolved.classpathEntries.push_back(resolved.clientJarPath);

        if (!_downloadHandler.downloadBatchAndWait(coreDownloads, "Client+Libraries:" + minecraftVersion))
            return std::nullopt;

        if (versionJson->contains("assetIndex"))
        {
            resolved.assetIndexId = (*versionJson)["assetIndex"]["id"].get<std::string>();
            std::string assetIndexUrl = (*versionJson)["assetIndex"]["url"].get<std::string>();

            auto assetIndexJson = _downloadHandler.fetchJson(
                assetIndexUrl,
                StorageHandler::getAssetsIndexesPath() / (resolved.assetIndexId + ".json")
            );

            if (assetIndexJson.has_value() && assetIndexJson->contains("objects"))
            {
                std::vector<DownloadRequest> assetDownloads;
                for (const auto& [assetName, objectInfo] : (*assetIndexJson)["objects"].items())
                {
                    std::string hash = objectInfo["hash"].get<std::string>();
                    std::string prefix = hash.substr(0, 2);

                    std::string url =
                        "https://resources.download.minecraft.net/" + prefix + "/" + hash;
                    std::filesystem::path destination =
                        StorageHandler::getAssetsObjectsPath() / prefix / hash;

                    assetDownloads.push_back({url, destination, false});
                }

                if (!_downloadHandler.downloadBatchAndWait(assetDownloads, "Assets:" + resolved.assetIndexId))
                    return std::nullopt;
            }
        }

        return resolved;
    }
}
