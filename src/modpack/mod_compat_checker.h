#ifndef IRMH_MOD_COMPAT_CHECKER_H
#define IRMH_MOD_COMPAT_CHECKER_H

#include "instance/instance_manager.h"

#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace irmh
{
    enum class ModCompatAction
    {
        Disable,
        Keep,
        Abort
    };

    using ModCompatPromptCallback = std::function<ModCompatAction(
        const std::string& modId,
        const std::string& jarFileName,
        const std::vector<std::string>& issues
    )>;

    struct ScannedModInfo
    {
        std::string modId;
        std::string version;
        std::filesystem::path jarFilePath;
        bool isNestedJar = false;
        std::vector<std::string> providedIds;
        std::unordered_map<std::string, std::string> dependencies;
        std::unordered_map<std::string, std::string> conflicts;
    };

    class ModCompatChecker
    {
    public:
        static bool verifyAndResolveInstanceMods(
            const InstanceConfig& instance,
            const ModCompatPromptCallback& promptCallback = nullptr
        );

    private:
        static std::string readFileFromJar(
            const std::filesystem::path& jarPath,
            const std::string& internalFilePath
        );

        static void parseFabricModJson(
            const std::string& jsonText,
            const std::filesystem::path& jarPath,
            bool isNestedJar,
            std::vector<ScannedModInfo>& outMods
        );

        static std::vector<ScannedModInfo> scanModsDirectory(
            const std::filesystem::path& modsDirectory
        );

        static bool disableModFile(const std::filesystem::path& jarFilePath);
    };
}

#endif
