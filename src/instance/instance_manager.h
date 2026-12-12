#ifndef IRMH_INSTANCE_MANAGER_H
#define IRMH_INSTANCE_MANAGER_H

#include "minecraft/mod_loader.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    struct InstanceConfig
    {
        std::uint32_t id = 0;
        std::string name;
        std::string minecraftVersion;
        ModLoaderType loaderType = ModLoaderType::VANILLA;
        std::string loaderVersion = "latest";
        std::string playerName = "Player";
        int maxMemoryMb = 4096;
        std::filesystem::path gameDirectory;
    };

    class InstanceManager
    {
    public:
        bool loadAll();
        std::uint32_t createInstance(
            const std::string& name,
            const std::string& minecraftVersion,
            ModLoaderType loaderType,
            const std::string& loaderVersion,
            const std::string& defaultPlayerName = "Player",
            int defaultMaxMemoryMb = 4096
        );
        bool deleteInstance(std::uint32_t instanceId);
        bool saveInstance(const InstanceConfig& config);

        std::optional<InstanceConfig> getInstanceById(std::uint32_t instanceId) const;
        std::optional<InstanceConfig> getInstanceByName(const std::string& name) const;
        std::vector<InstanceConfig> listInstances() const;

    private:
        std::uint32_t allocateLowestFreeId() const;
        void sortInstancesById();

        std::vector<InstanceConfig> _instances;
    };
}

#endif
