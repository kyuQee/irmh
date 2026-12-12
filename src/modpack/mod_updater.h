#ifndef IRMH_MOD_UPDATER_H
#define IRMH_MOD_UPDATER_H

#include "download/download_handler.h"
#include "instance/instance_manager.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace irmh
{
    struct PlannedModChange
    {
        std::string modName;
        std::string currentVersion;
        std::string targetVersion;
        bool isNewDependency = false;
    };

    enum class UpdateConflictAction
    {
        UseOption,
        Skip,
        ForceLatest
    };

    struct UpdateConflictDecision
    {
        UpdateConflictAction action = UpdateConflictAction::Skip;
        std::size_t optionIndex = 0;
    };

    using ConfirmUpdatePlanCallback = std::function<bool(
        const std::vector<PlannedModChange>& changes,
        const std::string& targetMinecraftVersion,
        bool isMigration
    )>;

    using ResolveUpdateConflictCallback = std::function<UpdateConflictDecision(
        const std::vector<std::string>& conflictReasons,
        const std::vector<std::string>& resolutionOptions
    )>;

    class ModUpdater
    {
    public:
        static bool updateInstanceMods(
            const InstanceConfig& instance,
            DownloadHandler& downloadHandler,
            const std::string& targetMinecraftVersion = "",
            const ConfirmUpdatePlanCallback& confirmPlanCallback = nullptr,
            const ResolveUpdateConflictCallback& resolveConflictCallback = nullptr
        );
    };
}

#endif
