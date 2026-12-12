#include "mod_loader.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <algorithm>
#include <sstream>

namespace
{
    constexpr const char* TAG = "ModLoaderHandler";
}

namespace irmh
{
    ModLoaderHandler::ModLoaderHandler(DownloadHandler& downloadHandler)
        : _downloadHandler(downloadHandler)
    {
    }

    ModLoaderType ModLoaderHandler::parseLoaderType(const std::string& loaderName)
    {
        std::string lowered = loaderName;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), ::tolower);

        if (lowered == "fabric") return ModLoaderType::FABRIC;
        if (lowered == "quilt") return ModLoaderType::QUILT;
        if (lowered == "forge") return ModLoaderType::FORGE;
        return ModLoaderType::VANILLA;
    }

    std::string ModLoaderHandler::loaderTypeToString(ModLoaderType loaderType)
    {
        switch (loaderType)
        {
        case ModLoaderType::FABRIC: return "fabric";
        case ModLoaderType::QUILT: return "quilt";
        case ModLoaderType::FORGE: return "forge";
        default: return "vanilla";
        }
    }

    std::string ModLoaderHandler::mavenCoordinateToRelativePath(const std::string& coordinate)
    {
        std::stringstream stream(coordinate);
        std::string group, artifact, version;
        std::getline(stream, group, ':');
        std::getline(stream, artifact, ':');
        std::getline(stream, version, ':');

        std::replace(group.begin(), group.end(), '.', '/');
        return group + "/" + artifact + "/" + version + "/" + artifact + "-" + version + ".jar";
    }

    std::optional<LoaderProfile> ModLoaderHandler::resolveLoaderProfile(
        ModLoaderType loaderType,
        const std::string& minecraftVersion,
        const std::string& loaderVersion)
    {
        if (loaderType == ModLoaderType::VANILLA)
            return LoaderProfile{};

        if (loaderType == ModLoaderType::FABRIC)
        {
            return resolveFabricOrQuilt(
                "https://meta.fabricmc.net/v2/versions/loader",
                minecraftVersion,
                loaderVersion,
                "fabric"
            );
        }

        if (loaderType == ModLoaderType::QUILT)
        {
            return resolveFabricOrQuilt(
                "https://meta.quiltmc.org/v3/versions/loader",
                minecraftVersion,
                loaderVersion,
                "quilt"
            );
        }

        if (loaderType == ModLoaderType::FORGE)
            return resolveForge(minecraftVersion, loaderVersion);

        return std::nullopt;
    }

    std::optional<LoaderProfile> ModLoaderHandler::resolveFabricOrQuilt(
        const std::string& metaBaseUrl,
        const std::string& minecraftVersion,
        const std::string& loaderVersion,
        const std::string& cachePrefix)
    {
        std::string resolvedLoaderVersion = loaderVersion;

        if (resolvedLoaderVersion.empty() || resolvedLoaderVersion == "latest")
        {
            auto loaderListJson = _downloadHandler.fetchJson(
                metaBaseUrl + "/" + minecraftVersion,
                StorageHandler::getCachePath() / (cachePrefix + "_loaders_" + minecraftVersion + ".json")
            );

            if (!loaderListJson.has_value() || !loaderListJson->is_array() || loaderListJson->empty())
            {
                Console::error(TAG, "No %s loader found for MC %s", cachePrefix.c_str(), minecraftVersion.c_str());
                return std::nullopt;
            }

            resolvedLoaderVersion = (*loaderListJson)[0]["loader"]["version"].get<std::string>();
        }

        std::string profileUrl =
            metaBaseUrl + "/" + minecraftVersion + "/" + resolvedLoaderVersion + "/profile/json";

        auto profileJson = _downloadHandler.fetchJson(
            profileUrl,
            StorageHandler::getCachePath() / (cachePrefix + "_profile_" + minecraftVersion + "_" + resolvedLoaderVersion + ".json")
        );

        if (!profileJson.has_value())
            return std::nullopt;

        LoaderProfile profile;
        profile.mainClass = profileJson->value("mainClass", "");

        if (profileJson->contains("libraries") && (*profileJson)["libraries"].is_array())
        {
            for (const auto& lib : (*profileJson)["libraries"])
            {
                std::string name = lib.value("name", "");
                std::string baseUrl = lib.value("url", "https://libraries.minecraft.net/");
                if (!baseUrl.empty() && baseUrl.back() != '/')
                    baseUrl += '/';

                std::string relativePath = mavenCoordinateToRelativePath(name);
                std::filesystem::path destination = StorageHandler::getLibrariesPath() / relativePath;

                profile.libraryDownloads.push_back({baseUrl + relativePath, destination, false});
                profile.libraryPaths.push_back(destination);
            }
        }

        return profile;
    }

    std::optional<LoaderProfile> ModLoaderHandler::resolveForge(
        const std::string& minecraftVersion,
        const std::string& forgeVersion)
    {
        std::string fullVersion = minecraftVersion + "-" + forgeVersion;
        std::string installerUrl =
            "https://maven.minecraftforge.net/net/minecraftforge/forge/" +
            fullVersion + "/forge-" + fullVersion + "-installer.jar";

        std::filesystem::path installerPath =
            StorageHandler::getCachePath() / ("forge-" + fullVersion + "-installer.jar");

        bool downloaded = _downloadHandler.downloadBatchAndWait(
            {{installerUrl, installerPath, false}},
            "ForgeInstaller:" + fullVersion
        );

        if (!downloaded)
        {
            Console::error(TAG, "Failed to download Forge installer for %s", fullVersion.c_str());
            return std::nullopt;
        }

        LoaderProfile profile;
        profile.mainClass = "cpw.mods.bootstraplauncher.BootstrapLauncher";
        profile.libraryPaths.push_back(installerPath);
        Console::info(TAG, "Forge installer cached at %s", installerPath.string().c_str());
        return profile;
    }
}
