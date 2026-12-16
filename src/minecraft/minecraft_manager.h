#ifndef IRMH_MINECRAFT_MANAGER_H
#define IRMH_MINECRAFT_MANAGER_H

#include "download/download_handler.h"
#include "minecraft/mod_loader.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    struct ResolvedMinecraftVersion
    {
        std::string versionId;
        std::string mainClass;
        std::string javaRuntimeComponent = "java-runtime-gamma";
        int requiredJavaMajor = 17;
        std::string assetIndexId;
        std::filesystem::path clientJarPath;
        std::vector<std::filesystem::path> classpathEntries;
    };

    class MinecraftManager
    {
    public:
        explicit MinecraftManager(DownloadHandler& downloadHandler);

        std::optional<ResolvedMinecraftVersion> installVersion(
            const std::string& minecraftVersion,
            ModLoaderType loaderType,
            const std::string& loaderVersion,
            IntegrityMode integrityMode = IntegrityMode::FAST,
            IntegrityReport* outReport = nullptr
        );

    private:
        DownloadHandler& _downloadHandler;
        ModLoaderHandler _modLoaderHandler;

        static bool isLibraryAllowedOnCurrentOs(const nlohmann::json& libraryJson);
    };
}

#endif
