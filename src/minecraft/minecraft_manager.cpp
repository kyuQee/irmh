#include "minecraft_manager.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <cstdint>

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
        const std::string& loaderVersion,
        IntegrityMode integrityMode,
        IntegrityReport* outReport)
    {
        const bool forceRefreshManifest = (integrityMode == IntegrityMode::FULL);

        auto manifestJson = _downloadHandler.fetchJson(
            VERSION_MANIFEST_URL,
            StorageHandler::getCachePath() / "version_manifest_v2.json",
            forceRefreshManifest
        );

        if (!manifestJson.has_value() || !manifestJson->contains("versions"))
            return std::nullopt;

        std::string versionJsonUrl;
        std::string versionJsonSha1;
        for (const auto& entry : (*manifestJson)["versions"])
        {
            if (entry.value("id", "") == minecraftVersion)
            {
                versionJsonUrl = entry.value("url", "");
                versionJsonSha1 = entry.value("sha1", "");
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
            versionDir / (minecraftVersion + ".json"),
            false,
            integrityMode == IntegrityMode::FULL ? versionJsonSha1 : ""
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
            const auto& clientInfo = (*versionJson)["downloads"]["client"];
            DownloadRequest req;
            req.url = clientInfo["url"].get<std::string>();
            req.destination = resolved.clientJarPath;
            req.overwriteExisting = false;
            req.expectedSha1 = clientInfo.value("sha1", "");
            req.expectedSize = clientInfo.value<std::uintmax_t>("size", 0);
            coreDownloads.push_back(std::move(req));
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

                    DownloadRequest req;
                    req.url = artifact["url"].get<std::string>();
                    req.destination = libPath;
                    req.overwriteExisting = false;
                    req.expectedSha1 = artifact.value("sha1", "");
                    req.expectedSize = artifact.value<std::uintmax_t>("size", 0);

                    coreDownloads.push_back(std::move(req));
                    resolved.classpathEntries.push_back(libPath);
                }
            }
        }

        auto loaderProfile = _modLoaderHandler.resolveLoaderProfile(
            loaderType, minecraftVersion, loaderVersion, integrityMode, outReport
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

        if (!_downloadHandler.downloadBatchAndWait(
                coreDownloads,
                "Client+Libraries:" + minecraftVersion,
                integrityMode,
                outReport))
        {
            return std::nullopt;
        }

        if (versionJson->contains("assetIndex"))
        {
            const auto& assetIndexInfo = (*versionJson)["assetIndex"];
            resolved.assetIndexId = assetIndexInfo["id"].get<std::string>();
            std::string assetIndexUrl = assetIndexInfo["url"].get<std::string>();
            std::string assetIndexSha1 = assetIndexInfo.value("sha1", "");

            auto assetIndexJson = _downloadHandler.fetchJson(
                assetIndexUrl,
                StorageHandler::getAssetsIndexesPath() / (resolved.assetIndexId + ".json"),
                false,
                integrityMode == IntegrityMode::FULL ? assetIndexSha1 : ""
            );

            if (assetIndexJson.has_value() && assetIndexJson->contains("objects"))
            {
                std::vector<DownloadRequest> assetDownloads;
                assetDownloads.reserve((*assetIndexJson)["objects"].size());

                for (const auto& [assetName, objectInfo] : (*assetIndexJson)["objects"].items())
                {
                    (void)assetName;
                    std::string hash = objectInfo["hash"].get<std::string>();
                    if (hash.size() < 2)
                        continue;

                    std::string prefix = hash.substr(0, 2);
                    DownloadRequest req;
                    req.url = "https://resources.download.minecraft.net/" + prefix + "/" + hash;
                    req.destination = StorageHandler::getAssetsObjectsPath() / prefix / hash;
                    req.overwriteExisting = false;
                    req.expectedSha1 = hash;
                    req.expectedSize = objectInfo.value<std::uintmax_t>("size", 0);

                    assetDownloads.push_back(std::move(req));
                }

                if (!_downloadHandler.downloadBatchAndWait(
                        assetDownloads,
                        "Assets:" + resolved.assetIndexId,
                        integrityMode,
                        outReport))
                {
                    return std::nullopt;
                }
            }
        }

        return resolved;
    }
}
