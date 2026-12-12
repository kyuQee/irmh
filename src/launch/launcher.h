#ifndef IRMH_LAUNCHER_H
#define IRMH_LAUNCHER_H

#include "instance/instance_manager.h"
#include "minecraft/minecraft_manager.h"

#include <filesystem>
#include <functional>
#include <string>

namespace irmh
{
    struct LaunchAccount
    {
        std::string username = "Player";
        std::string uuid;
        std::string accessToken = "0";
        std::string userType = "legacy";
        std::string authServerUrl;
        std::filesystem::path authlibInjectorJarPath;

        static LaunchAccount createOffline(const std::string& username);
    };

    class Launcher
    {
    public:
        static bool launch(
            const InstanceConfig& instance,
            const ResolvedMinecraftVersion& version,
            const std::filesystem::path& javaExecutable,
            const LaunchAccount& account,
            bool hideTerminalDuringSession = true,
            bool waitForProcessExit = false,
            const std::function<void()>& onProcessStarted = nullptr
        );
    };
}

#endif
