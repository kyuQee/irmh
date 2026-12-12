#include "storage_handler.h"

#include <array>
#include <system_error>

namespace irmh
{
    std::filesystem::path StorageHandler::storagePath;
    bool StorageHandler::initialized = false;

    bool StorageHandler::initialize()
    {
        if (initialized)
            return true;

        if (storagePath.empty())
            return false;

        const std::array directories =
        {
            getConfigPath(),
            getAccountsPath(),
            getInstancesPath(),
            getAssetsPath(),
            getAssetsIndexesPath(),
            getAssetsObjectsPath(),
            getLibrariesPath(),
            getVersionsPath(),
            getLogsPath(),
            getCachePath(),
            getRuntimePath()
        };

        std::error_code errorCode;
        for (const auto& directory : directories)
        {
            std::filesystem::create_directories(directory, errorCode);
            if (errorCode)
                return false;
        }

        initialized = true;
        return true;
    }

    bool StorageHandler::isInitialized() { return initialized; }
    std::filesystem::path StorageHandler::getStoragePath() { return storagePath; }

    bool StorageHandler::setStoragePath(const std::filesystem::path& path)
    {
        if (path.empty())
            return false;

        storagePath = path.lexically_normal();
        initialized = false;
        return true;
    }

    std::filesystem::path StorageHandler::getConfigPath() { return storagePath / "config"; }
    std::filesystem::path StorageHandler::getAccountsPath() { return storagePath / "accounts"; }
    std::filesystem::path StorageHandler::getInstancesPath() { return storagePath / "instances"; }
    std::filesystem::path StorageHandler::getAssetsPath() { return storagePath / "assets"; }
    std::filesystem::path StorageHandler::getAssetsIndexesPath() { return getAssetsPath() / "indexes"; }
    std::filesystem::path StorageHandler::getAssetsObjectsPath() { return getAssetsPath() / "objects"; }
    std::filesystem::path StorageHandler::getLibrariesPath() { return storagePath / "libraries"; }
    std::filesystem::path StorageHandler::getVersionsPath() { return storagePath / "versions"; }
    std::filesystem::path StorageHandler::getLogsPath() { return storagePath / "logs"; }
    std::filesystem::path StorageHandler::getCachePath() { return storagePath / "cache"; }
    std::filesystem::path StorageHandler::getRuntimePath() { return storagePath / "runtime"; }
}
