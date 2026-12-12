#ifndef IRMH_MRPACK_INSTALLER_H
#define IRMH_MRPACK_INSTALLER_H

#include "config/launcher_config.h"
#include "download/download_handler.h"
#include "instance/instance_manager.h"
#include "modpack/mod_compat_checker.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace irmh
{
    class MrpackInstaller
    {
    public:
        MrpackInstaller(DownloadHandler& downloadHandler, InstanceManager& instanceManager);

        std::optional<std::uint32_t> installFromFile(
            const std::filesystem::path& mrpackFilePath,
            const GlobalLauncherSettings& globalSettings,
            const std::string& customInstanceName = "",
            const ModCompatPromptCallback& compatPromptCallback = nullptr
        );

    private:
        DownloadHandler& _downloadHandler;
        InstanceManager& _instanceManager;

        static bool extractZipArchive(
            const std::filesystem::path& archivePath,
            const std::filesystem::path& destinationDirectory
        );

        static void copyOverridesDirectory(
            const std::filesystem::path& sourceDirectory,
            const std::filesystem::path& gameDirectory
        );
    };
}

#endif
