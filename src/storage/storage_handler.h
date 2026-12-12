
#ifndef IRMH_STORAGE_HANDLER_H
#define IRMH_STORAGE_HANDLER_H

#include <filesystem>

namespace irmh
{
    class StorageHandler
    {
    public:
        static bool initialize();
        static bool isInitialized();

        static std::filesystem::path getConfigPath();
        static std::filesystem::path getAccountsPath();
        static std::filesystem::path getInstancesPath();
        static std::filesystem::path getAssetsPath();
        static std::filesystem::path getLogsPath();
        static std::filesystem::path getCachePath();
        static std::filesystem::path getRuntimePath();

        static std::filesystem::path getStoragePath();
        static bool setStoragePath(const std::filesystem::path& path);

    
        static std::filesystem::path getLibrariesPath();
        static std::filesystem::path getVersionsPath();
        static std::filesystem::path getAssetsIndexesPath();
        static std::filesystem::path getAssetsObjectsPath();

private:
        static std::filesystem::path storagePath;
        static bool initialized;
    };
}

#endif
