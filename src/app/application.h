#ifndef IRMH_APPLICATION_H
#define IRMH_APPLICATION_H

#include "config/launcher_config.h"
#include "download/download_handler.h"
#include "instance/instance_manager.h"
#include "minecraft/minecraft_manager.h"
#include "modpack/modrinth_client.h"
#include "modpack/mrpack_installer.h"
#include "runtime/jre_provider.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace irmh
{
    class Application
    {
    public:
        Application();
        ~Application();

        Application(const Application&) = delete;
        Application& operator=(const Application&) = delete;

        int runCommand(const std::vector<std::string>& args);

        std::uint32_t createInstance(
            const std::string& name,
            const std::string& minecraftVersion,
            const std::string& loaderName,
            const std::string& loaderVersion
        );
        bool editInstance(std::uint32_t instanceId, const std::string& field, const std::string& value);
        bool deleteInstance(std::uint32_t instanceId);
        bool launchInstance(std::uint32_t instanceId);
        bool manageInstanceMods(std::uint32_t instanceId, const std::vector<std::string>& subArgs);
        void searchModrinthInteractive(const std::string& query, const std::string& projectTypeFilter = "");
        void listInstances() const;
        void printConfig() const;
        void printHelp() const;

    private:
        GlobalLauncherSettings _globalSettings;
        DownloadHandler _downloads;
        InstanceManager _instances;
        MinecraftManager _minecraft;
        MrpackInstaller _mrpackInstaller;
        ModrinthClient _modrinthClient;
        std::unique_ptr<JreProvider> _jreProvider;
    };
}

#endif
