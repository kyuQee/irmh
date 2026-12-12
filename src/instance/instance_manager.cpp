#include "instance_manager.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <unordered_set>

namespace
{
    constexpr const char* TAG = "InstanceManager";
}

namespace irmh
{
    std::uint32_t InstanceManager::allocateLowestFreeId() const
    {
        std::unordered_set<std::uint32_t> usedIds;
        usedIds.reserve(_instances.size());
        for (const auto& instance : _instances)
            usedIds.insert(instance.id);

        std::uint32_t candidateId = 1;
        while (usedIds.count(candidateId) > 0)
            ++candidateId;

        return candidateId;
    }

    void InstanceManager::sortInstancesById()
    {
        std::sort(_instances.begin(), _instances.end(),
                  [](const InstanceConfig& left, const InstanceConfig& right)
                  {
                      return left.id < right.id;
                  });
    }

    bool InstanceManager::loadAll()
    {
        _instances.clear();

        std::error_code errorCode;
        for (const auto& entry : std::filesystem::directory_iterator(StorageHandler::getInstancesPath(), errorCode))
        {
            if (!entry.is_directory())
                continue;

            std::filesystem::path metadataFile = entry.path() / "instance.json";
            if (!std::filesystem::exists(metadataFile))
                continue;

            std::ifstream inputFile(metadataFile);
            if (!inputFile.is_open())
                continue;

            try
            {
                nlohmann::json data;
                inputFile >> data;

                InstanceConfig config;
                config.id = data.value("id", 0u);
                config.name = data.value("name", "");
                config.minecraftVersion = data.value("minecraftVersion", "");
                config.loaderType = ModLoaderHandler::parseLoaderType(data.value("loaderType", "vanilla"));
                config.loaderVersion = data.value("loaderVersion", "latest");
                config.playerName = data.value("playerName", "Player");
                config.maxMemoryMb = data.value("maxMemoryMb", 4096);
                config.gameDirectory = entry.path() / ".minecraft";

                _instances.push_back(std::move(config));
            }
            catch (const std::exception& error)
            {
                Console::error(TAG, "Failed loading %s: %s", metadataFile.string().c_str(), error.what());
            }
        }

        sortInstancesById();
        Console::debug(TAG, "Loaded %zu instances", _instances.size());
        return true;
    }

    std::uint32_t InstanceManager::createInstance(
        const std::string& name,
        const std::string& minecraftVersion,
        ModLoaderType loaderType,
        const std::string& loaderVersion,
        const std::string& defaultPlayerName,
        int defaultMaxMemoryMb)
    {
        InstanceConfig config;
        config.id = allocateLowestFreeId();
        config.name = name;
        config.minecraftVersion = minecraftVersion;
        config.loaderType = loaderType;
        config.loaderVersion = loaderVersion;
        config.playerName = defaultPlayerName;
        config.maxMemoryMb = defaultMaxMemoryMb;
        config.gameDirectory = StorageHandler::getInstancesPath() / std::to_string(config.id) / ".minecraft";

        std::error_code errorCode;
        std::filesystem::create_directories(config.gameDirectory / "mods", errorCode);

        if (!saveInstance(config))
            return 0;

        _instances.push_back(config);
        sortInstancesById();

        Console::success(
            "Created instance #%u '%s' (MC %s, %s %s)",
            config.id,
            name.c_str(),
            minecraftVersion.c_str(),
            ModLoaderHandler::loaderTypeToString(loaderType).c_str(),
            loaderVersion.c_str()
        );
        return config.id;
    }

    bool InstanceManager::saveInstance(const InstanceConfig& config)
    {
        std::filesystem::path instanceDirectory =
            StorageHandler::getInstancesPath() / std::to_string(config.id);
        std::error_code errorCode;
        std::filesystem::create_directories(instanceDirectory, errorCode);

        nlohmann::json data = {
            {"id", config.id},
            {"name", config.name},
            {"minecraftVersion", config.minecraftVersion},
            {"loaderType", ModLoaderHandler::loaderTypeToString(config.loaderType)},
            {"loaderVersion", config.loaderVersion},
            {"playerName", config.playerName},
            {"maxMemoryMb", config.maxMemoryMb}
        };

        std::ofstream outputFile(instanceDirectory / "instance.json");
        if (!outputFile.is_open())
            return false;

        outputFile << data.dump(4) << '\n';
        return true;
    }

    bool InstanceManager::deleteInstance(std::uint32_t instanceId)
    {
        auto foundIterator = std::remove_if(
            _instances.begin(),
            _instances.end(),
            [instanceId](const InstanceConfig& config) { return config.id == instanceId; }
        );

        if (foundIterator == _instances.end())
            return false;

        _instances.erase(foundIterator, _instances.end());

        std::error_code errorCode;
        std::filesystem::remove_all(StorageHandler::getInstancesPath() / std::to_string(instanceId), errorCode);
        Console::debug(TAG, "Deleted instance #%u (lowest free ID is now #%u)", instanceId, allocateLowestFreeId());
        return !errorCode;
    }

    std::optional<InstanceConfig> InstanceManager::getInstanceById(std::uint32_t instanceId) const
    {
        for (const auto& instance : _instances)
            if (instance.id == instanceId)
                return instance;
        return std::nullopt;
    }

    std::optional<InstanceConfig> InstanceManager::getInstanceByName(const std::string& name) const
    {
        for (const auto& instance : _instances)
            if (instance.name == name)
                return instance;
        return std::nullopt;
    }

    std::vector<InstanceConfig> InstanceManager::listInstances() const
    {
        return _instances;
    }
}
