#ifndef IRMH_APPLICATION_H
#define IRMH_APPLICATION_H

#include "config/launcher_config.h"
#include "download/download_handler.h"
#include "instance/instance_manager.h"
#include "minecraft/minecraft_manager.h"
#include "modpack/mod_compat_checker.h"
#include "modpack/mod_updater.h"
#include "modpack/modrinth_client.h"
#include "modpack/mrpack_installer.h"
#include "modpack/shared_instance_client.h"
#include "runtime/jre_provider.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    struct InstanceModEntry
    {
        std::filesystem::path path;
        std::string displayName;
        bool enabled = true;
        std::uintmax_t sizeBytes = 0;
    };

    struct RepairResult
    {
        bool success = false;
        IntegrityReport gameFiles;
        IntegrityReport runtimeFiles;
        std::string errorMessage;

        std::size_t totalChecked() const { return gameFiles.checkedCount + runtimeFiles.checkedCount; }
        std::size_t totalValid() const { return gameFiles.validCount + runtimeFiles.validCount; }
        std::size_t totalMissing() const { return gameFiles.missingCount + runtimeFiles.missingCount; }
        std::size_t totalCorrupted() const { return gameFiles.corruptedCount + runtimeFiles.corruptedCount; }
        std::size_t totalRepaired() const { return gameFiles.repairedCount + runtimeFiles.repairedCount; }
        std::size_t totalFailed() const { return gameFiles.failedCount + runtimeFiles.failedCount; }
    };

    using RepairProgressCallback = std::function<void(float progress, const std::string& status)>;

    class Application
    {
    public:
        struct InteractionCallbacks
        {
            std::function<bool(const std::vector<std::string>& conflictingJars)> promptDisableAuthlibMods;
            ModCompatPromptCallback promptModCompatAction;
            ConfirmUpdatePlanCallback promptConfirmUpdatePlan;
            ResolveUpdateConflictCallback promptUpdateConflict;
            ConfirmJoinSharedCallback promptConfirmJoinShared;
            SharedProgressCallback onSharedProgress;
            std::function<void(std::uint32_t instanceId)> onGameStarted;
            bool isGuiMode = false;
        };

        Application();
        ~Application();

        Application(const Application&) = delete;
        Application& operator=(const Application&) = delete;

        void setInteractionCallbacks(InteractionCallbacks callbacks);

        GlobalLauncherSettings& settings() { return _globalSettings; }
        const GlobalLauncherSettings& settings() const { return _globalSettings; }
        bool saveSettings(const GlobalLauncherSettings& newSettings);

        DownloadHandler& downloads() { return _downloads; }
        InstanceManager& instances() { return _instances; }
        const InstanceManager& instances() const { return _instances; }
        ModrinthClient& modrinth() { return _modrinthClient; }
        MrpackInstaller& mrpackInstaller() { return _mrpackInstaller; }
        SharedInstanceClient& sharedInstances() { return _sharedInstances; }

        int runCommand(const std::vector<std::string>& args);

        std::uint32_t createInstance(
            const std::string& name,
            const std::string& minecraftVersion,
            const std::string& loaderName,
            const std::string& loaderVersion
        );
        std::optional<std::uint32_t> importModpack(
            const std::filesystem::path& mrpackPath,
            const std::string& customName = ""
        );
        bool editInstance(std::uint32_t instanceId, const std::string& field, const std::string& value);
        bool updateInstance(
            std::uint32_t instanceId,
            const std::string& name,
            const std::string& minecraftVersion,
            const std::string& loaderName,
            const std::string& loaderVersion,
            const std::string& playerName,
            int maxMemoryMb
        );
        bool deleteInstance(std::uint32_t instanceId);
        bool launchInstance(std::uint32_t instanceId);
        RepairResult repairInstance(
            std::uint32_t instanceId,
            bool fullHashCheck = true,
            const RepairProgressCallback& progressCallback = nullptr
        );

        std::vector<InstanceModEntry> listInstanceMods(std::uint32_t instanceId) const;
        bool toggleInstanceMod(std::uint32_t instanceId, const std::string& modDisplayName, bool enable);
        bool removeInstanceMod(std::uint32_t instanceId, const std::string& modDisplayName);
        bool checkInstanceMods(std::uint32_t instanceId);
        bool updateInstanceMods(std::uint32_t instanceId, const std::string& targetMcVersion = "");
        bool installModrinthProject(const ModrinthSearchHit& project, std::uint32_t instanceId);

        bool sharedLogin(const std::string& token);
        bool sharedLogout();
        SharedAccountInfo sharedAccountInfo() const;
        std::optional<std::uint32_t> joinSharedInstance(const std::string& inviteReference);
        bool createSharedInstance(std::uint32_t instanceId);
        bool pushSharedInstance(std::uint32_t instanceId);
        std::optional<std::string> createSharedInvite(std::uint32_t instanceId);
        bool syncSharedInstance(std::uint32_t instanceId);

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
        SharedInstanceClient _sharedInstances;
        std::unique_ptr<JreProvider> _jreProvider;
        InteractionCallbacks _callbacks;
    };
}

#endif
