#ifndef IRMH_MOD_LOADER_H
#define IRMH_MOD_LOADER_H

#include "download/download_handler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    enum class ModLoaderType
    {
        VANILLA,
        FABRIC,
        QUILT,
        FORGE
    };

    struct LoaderProfile
    {
        std::string mainClass;
        std::vector<DownloadRequest> libraryDownloads;
        std::vector<std::filesystem::path> libraryPaths;
        std::vector<std::string> extraJvmArguments;
        std::vector<std::string> extraGameArguments;
    };

    class ModLoaderHandler
    {
    public:
        explicit ModLoaderHandler(DownloadHandler& downloadHandler);

        static ModLoaderType parseLoaderType(const std::string& loaderName);
        static std::string loaderTypeToString(ModLoaderType loaderType);

        std::optional<LoaderProfile> resolveLoaderProfile(
            ModLoaderType loaderType,
            const std::string& minecraftVersion,
            const std::string& loaderVersion,
            IntegrityMode integrityMode = IntegrityMode::NONE,
            IntegrityReport* outReport = nullptr
        );

    private:
        DownloadHandler& _downloadHandler;

        static std::string mavenCoordinateToRelativePath(const std::string& coordinate);

        std::optional<LoaderProfile> resolveFabricOrQuilt(
            const std::string& metaBaseUrl,
            const std::string& minecraftVersion,
            const std::string& loaderVersion,
            const std::string& cachePrefix,
            bool forceRefreshMetadata
        );

        std::optional<LoaderProfile> resolveForge(
            const std::string& minecraftVersion,
            const std::string& forgeVersion,
            IntegrityMode integrityMode,
            IntegrityReport* outReport
        );
    };
}

#endif
