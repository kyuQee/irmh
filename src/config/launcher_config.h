#ifndef IRMH_LAUNCHER_CONFIG_H
#define IRMH_LAUNCHER_CONFIG_H

#include <cstddef>
#include <filesystem>
#include <string>

namespace irmh
{
    struct GlobalLauncherSettings
    {
        std::string defaultPlayerName = "Player";
        int defaultMaxMemoryMb = 4096;
        std::size_t downloadWorkerCount = 8;
        std::string jreVendor = "mojang";
        bool useColorOutput = true;
        bool hideTerminalOnLaunch = true;
    };

    class LauncherConfigManager
    {
    public:
        static GlobalLauncherSettings load();
        static bool save(const GlobalLauncherSettings& settings);
        static std::filesystem::path getConfigFilePath();
    };
}

#endif
