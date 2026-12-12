#include "launcher_config.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace
{
    constexpr const char* TAG = "LauncherConfig";
}

namespace irmh
{
    std::filesystem::path LauncherConfigManager::getConfigFilePath()
    {
        return StorageHandler::getConfigPath() / "launcher.json";
    }

    GlobalLauncherSettings LauncherConfigManager::load()
    {
        GlobalLauncherSettings settings;
        std::filesystem::path configFile = getConfigFilePath();

        if (!std::filesystem::exists(configFile))
        {
            save(settings);
            return settings;
        }

        std::ifstream inputFile(configFile);
        if (!inputFile.is_open())
        {
            Console::warn(TAG, "Could not open global config, using defaults");
            return settings;
        }

        try
        {
            nlohmann::json json;
            inputFile >> json;

            settings.defaultPlayerName = json.value("defaultPlayerName", settings.defaultPlayerName);
            settings.defaultMaxMemoryMb = json.value("defaultMaxMemoryMb", settings.defaultMaxMemoryMb);
            settings.downloadWorkerCount = json.value("downloadWorkerCount", settings.downloadWorkerCount);
            settings.jreVendor = json.value("jreVendor", settings.jreVendor);
            settings.useColorOutput = json.value("useColorOutput", settings.useColorOutput);
            settings.hideTerminalOnLaunch = json.value("hideTerminalOnLaunch", settings.hideTerminalOnLaunch);
        }
        catch (const std::exception& error)
        {
            Console::error(TAG, "Failed to parse global config: %s", error.what());
        }

        return settings;
    }

    bool LauncherConfigManager::save(const GlobalLauncherSettings& settings)
    {
        nlohmann::json json = {
            {"defaultPlayerName", settings.defaultPlayerName},
            {"defaultMaxMemoryMb", settings.defaultMaxMemoryMb},
            {"downloadWorkerCount", settings.downloadWorkerCount},
            {"jreVendor", settings.jreVendor},
            {"useColorOutput", settings.useColorOutput},
            {"hideTerminalOnLaunch", settings.hideTerminalOnLaunch}
        };

        std::ofstream outputFile(getConfigFilePath());
        if (!outputFile.is_open())
        {
            Console::error(TAG, "Failed to write global config");
            return false;
        }

        outputFile << json.dump(4) << '\n';
        Console::debug(TAG, "Saved global config to %s", getConfigFilePath().string().c_str());
        return true;
    }
}
