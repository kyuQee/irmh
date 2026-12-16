#include "application.h"

#include "auth/account_manager.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

#include "cli/cli_handler.h"
#include "launch/launcher.h"
#include "modpack/mod_compat_checker.h"
#include "modpack/mod_updater.h"
#include "runtime/mojang_jre_provider.h"
#include "storage/storage_handler.h"
#include "version/version_compat.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <iostream>
#include <sstream>

namespace
{
    constexpr const char* TAG = "Application";

    std::string readHiddenPassword()
    {
        std::string password;
#ifdef _WIN32
        HANDLE hStdin = GetStdHandle(STD_INPUT_HANDLE);
        DWORD oldMode = 0;
        bool hasConsole = (hStdin != INVALID_HANDLE_VALUE && GetConsoleMode(hStdin, &oldMode));
        if (hasConsole)
            SetConsoleMode(hStdin, oldMode & ~ENABLE_ECHO_INPUT);
        std::getline(std::cin, password);
        if (hasConsole)
        {
            SetConsoleMode(hStdin, oldMode);
            std::cout << '\n';
        }
#else
        termios oldSettings{};
        tcgetattr(STDIN_FILENO, &oldSettings);
        termios newSettings = oldSettings;
        newSettings.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &newSettings);
        std::getline(std::cin, password);
        tcsetattr(STDIN_FILENO, TCSANOW, &oldSettings);
        std::cout << '\n';
#endif
        return password;
    }

    std::string formatDownloadCount(std::uint64_t count)
    {
        if (count >= 1'000'000)
            return std::to_string(count / 1'000'000) + "." + std::to_string((count % 1'000'000) / 100'000) + "M";
        if (count >= 1'000)
            return std::to_string(count / 1'000) + "K";
        return std::to_string(count);
    }

    std::string joinArgs(const std::vector<std::string>& args, std::size_t startIndex)
    {
        std::ostringstream joined;
        for (std::size_t i = startIndex; i < args.size(); ++i)
        {
            if (i > startIndex)
                joined << ' ';
            joined << args[i];
        }
        return joined.str();
    }

    std::optional<irmh::InstanceConfig> resolveInstanceTarget(
        const irmh::InstanceManager& instances,
        const std::string& target)
    {
        try
        {
            std::size_t pos = 0;
            unsigned long parsed = std::stoul(target, &pos);
            if (pos == target.size())
            {
                if (auto byId = instances.getInstanceById(static_cast<std::uint32_t>(parsed)))
                    return byId;
            }
        }
        catch (...) {}

        return instances.getInstanceByName(target);
    }
}

namespace irmh
{
    Application::Application()
        : _downloads(8),
          _minecraft(_downloads),
          _mrpackInstaller(_downloads, _instances),
          _modrinthClient(_downloads),
          _sharedInstances(_downloads),
          _jreProvider(std::make_unique<MojangJreProvider>(_downloads))
    {
        StorageHandler::setStoragePath(std::filesystem::current_path() / "irmh_data");
        StorageHandler::initialize();
        Console::initializeFileLogging(StorageHandler::getLogsPath());

        _globalSettings = LauncherConfigManager::load();
        Console::setColorEnabled(_globalSettings.useColorOutput);
        _instances.loadAll();

        Console::debug(TAG, "IRMH Launcher initialized (JRE vendor: %s)", _jreProvider->getVendorName().c_str());
    }

    Application::~Application()
    {
        _downloads.shutdown();
        Console::debug(TAG, "IRMH Launcher shutdown");
        Console::shutdownFileLogging();
    }

    std::uint32_t Application::createInstance(
        const std::string& name,
        const std::string& minecraftVersion,
        const std::string& loaderName,
        const std::string& loaderVersion)
    {
        auto loaderType = ModLoaderHandler::parseLoaderType(loaderName);
        return _instances.createInstance(
            name,
            minecraftVersion,
            loaderType,
            loaderVersion,
            _globalSettings.defaultPlayerName,
            _globalSettings.defaultMaxMemoryMb
        );
    }

    bool Application::editInstance(std::uint32_t instanceId, const std::string& field, const std::string& value)
    {
        auto instanceOpt = _instances.getInstanceById(instanceId);
        if (!instanceOpt.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        InstanceConfig updated = *instanceOpt;

        try
        {
            if (field == "name")
                updated.name = value;
            else if (field == "memory" || field == "ram")
                updated.maxMemoryMb = std::stoi(value);
            else if (field == "player" || field == "username")
                updated.playerName = value;
            else if (field == "mc" || field == "version")
                updated.minecraftVersion = value;
            else if (field == "loader")
                updated.loaderType = ModLoaderHandler::parseLoaderType(value);
            else if (field == "loader_ver")
                updated.loaderVersion = value;
            else
            {
                Console::error(TAG, "Unknown field '%s'. Valid: name, memory, player, mc, loader, loader_ver", field.c_str());
                return false;
            }
        }
        catch (const std::exception&)
        {
            Console::error(TAG, "Invalid value '%s' for field '%s'", value.c_str(), field.c_str());
            return false;
        }

        if (!_instances.saveInstance(updated))
        {
            Console::error(TAG, "Failed saving instance #%u", instanceId);
            return false;
        }

        _instances.loadAll();
        Console::success("Updated instance #%u: %s = %s", instanceId, field.c_str(), value.c_str());
        return true;
    }

    bool Application::updateInstance(
        std::uint32_t instanceId,
        const std::string& name,
        const std::string& minecraftVersion,
        const std::string& loaderName,
        const std::string& loaderVersion,
        const std::string& playerName,
        int maxMemoryMb)
    {
        auto instanceOpt = _instances.getInstanceById(instanceId);
        if (!instanceOpt.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        if (name.empty() || minecraftVersion.empty())
        {
            Console::error(TAG, "Instance name and Minecraft version cannot be empty");
            return false;
        }

        InstanceConfig updated = *instanceOpt;
        updated.name = name;
        updated.minecraftVersion = minecraftVersion;
        updated.loaderType = ModLoaderHandler::parseLoaderType(loaderName);
        updated.loaderVersion = (updated.loaderType == ModLoaderType::VANILLA || loaderVersion.empty())
            ? "latest"
            : loaderVersion;
        updated.playerName = playerName;
        updated.maxMemoryMb = std::clamp(maxMemoryMb, 512, 65536);

        if (!_instances.saveInstance(updated))
        {
            Console::error(TAG, "Failed saving instance #%u", instanceId);
            return false;
        }

        _instances.loadAll();
        Console::success("Updated instance #%u ('%s')", instanceId, updated.name.c_str());
        return true;
    }

    bool Application::deleteInstance(std::uint32_t instanceId)
    {
        return _instances.deleteInstance(instanceId);
    }

    void Application::searchModrinthInteractive(
        const std::string& query,
        const std::string& projectTypeFilter)
    {
        if (projectTypeFilter.empty())
            Console::section("Searching Modrinth for '%s'...", query.c_str());
        else
            Console::section("Searching Modrinth (%s) for '%s'...", projectTypeFilter.c_str(), query.c_str());

        auto hits = _modrinthClient.searchProjects(query, projectTypeFilter, 10);

        if (hits.empty())
        {
            Console::warn(TAG, "No results found for '%s'", query.c_str());
            return;
        }

        for (std::size_t i = 0; i < hits.size(); ++i)
        {
            const auto& hit = hits[i];
            std::string downloadsText = formatDownloadCount(hit.downloads);
            Console::plain(
                "  \033[1;35m%zu\033[0m \033[1;34mmodrinth/%s\033[0m \033[1;32m[%s]\033[0m \033[2m(%s downloads by %s)\033[0m",
                i + 1,
                hit.slug.c_str(),
                hit.projectType.c_str(),
                downloadsText.c_str(),
                hit.author.c_str()
            );
            Console::plain("      %s", hit.description.c_str());
        }

        std::cout << "\n\033[1;32m==>\033[0m Packages to install (eg: 1, or Enter to cancel): ";
        std::string selectionLine;
        std::getline(std::cin, selectionLine);
        if (selectionLine.empty())
            return;

        std::size_t choice = 0;
        try
        {
            choice = std::stoul(selectionLine);
        }
        catch (...)
        {
            Console::error(TAG, "Invalid selection");
            return;
        }

        if (choice == 0 || choice > hits.size())
        {
            Console::error(TAG, "Selection out of range");
            return;
        }

        const auto& selected = hits[choice - 1];

        if (selected.projectType == "modpack")
        {
            auto mrpackPath = _modrinthClient.downloadModpackFile(selected);
            if (mrpackPath.has_value())
                _mrpackInstaller.installFromFile(*mrpackPath, _globalSettings, selected.title);
            return;
        }

        listInstances();
        std::cout << "\033[1;32m==>\033[0m Target instance ID or name: ";
        std::string targetLine;
        std::getline(std::cin, targetLine);

        auto targetInstance = resolveInstanceTarget(_instances, targetLine);
        if (!targetInstance.has_value())
        {
            Console::error(TAG, "Instance '%s' not found", targetLine.c_str());
            return;
        }

        if (_modrinthClient.installModIntoInstance(selected, *targetInstance))
            ModCompatChecker::verifyAndResolveInstanceMods(*targetInstance);
    }

    void Application::listInstances() const
    {
        auto instances = _instances.listInstances();
        if (instances.empty())
        {
            Console::info(TAG, "No instances found. Run 'create' or 'import' to add one.");
            return;
        }

        Console::section("Installed Instances (%zu)", instances.size());
        Console::plain("  %-4s  %-22s  %-10s  %-18s  %s", "ID", "NAME", "MINECRAFT", "LOADER", "MEMORY");
        Console::plain("  %-4s  %-22s  %-10s  %-18s  %s", "----", "----------------------", "----------", "------------------", "------");

        for (const auto& instance : instances)
        {
            std::string loaderDisplay =
                ModLoaderHandler::loaderTypeToString(instance.loaderType) + " (" + instance.loaderVersion + ")";
            const auto sharedInfo = SharedInstanceClient::getAttachmentInfo(instance);
            std::string sharedBadge;
            if (sharedInfo.isAttached())
            {
                sharedBadge = "  [shared:" + sharedInfo.role;
                if (sharedInfo.appliedVersion >= 0)
                    sharedBadge += " v" + std::to_string(sharedInfo.appliedVersion);
                sharedBadge += "]";
            }
            Console::plain(
                "  #%-3u  %-22s  %-10s  %-18s  %d MB%s",
                instance.id,
                instance.name.c_str(),
                instance.minecraftVersion.c_str(),
                loaderDisplay.c_str(),
                instance.maxMemoryMb,
                sharedBadge.c_str()
            );
        }
    }

    void Application::printConfig() const
    {
        Console::section("Global Launcher Configuration");
        Console::plain("  defaultPlayerName    = %s", _globalSettings.defaultPlayerName.c_str());
        Console::plain("  defaultMaxMemoryMb   = %d", _globalSettings.defaultMaxMemoryMb);
        Console::plain("  downloadWorkerCount  = %zu", _globalSettings.downloadWorkerCount);
        Console::plain("  jreVendor            = %s", _globalSettings.jreVendor.c_str());
        Console::plain("  useColorOutput       = %s", _globalSettings.useColorOutput ? "true" : "false");
        Console::plain("  hideTerminalOnLaunch = %s", _globalSettings.hideTerminalOnLaunch ? "true" : "false");
    }

    void Application::printHelp() const
    {
        Console::section("IRMH Launcher - Commands");
        Console::plain("  list                                          List all instances");
        Console::plain("  create <name> <mc> [loader] [loader_ver]      Create a new instance");
        Console::plain("  edit <id|name> [field] [value]                Edit instance (name|memory|player|mc|loader|loader_ver)");
        Console::plain("  import <file.mrpack> [name]                   Import a Modrinth modpack");
        Console::plain("  search [-t mod|modpack|shader|resourcepack] <query>   Search & install from Modrinth");
        Console::plain("  mods <id|name> [list|disable|remove|enable <mod>]  Manage installed mods");
        Console::plain("  check <id|name>                               Check mod dependencies/conflicts & resolve");
        Console::plain("  update <id|name> [target_mc_ver]              Graph-solve, auto-install deps & update/migrate");
        Console::plain("  repair <id|name> [--quick]                    Verify & repair game/JRE files (keeps saves & settings)");
        Console::plain("  launch <id|name>                              Verify integrity, install & launch an instance");
        Console::plain("  delete <id|name>                              Delete an instance (reuses lowest ID)");
        Console::plain("  account [login <url> <email> | offline <user> | logout]  Manage auth account");
        Console::plain("  config [set <key> <value>]                    View or update global config");
        Console::plain("  compat <ver> <expr>                           Test a version constraint");
        Console::plain("  shared <login|logout|status|join|create|push|invite|sync>  Modrinth shared instances");
        Console::plain("  help | quit                                   Show help or leave (irmh) shell");
    }

    RepairResult Application::repairInstance(
        std::uint32_t instanceId,
        bool fullHashCheck,
        const RepairProgressCallback& progressCallback)
    {
        RepairResult result;
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            result.errorMessage = "Instance #" + std::to_string(instanceId) + " not found";
            Console::error(TAG, "%s", result.errorMessage.c_str());
            return result;
        }

        const auto startTime = std::chrono::steady_clock::now();
        const IntegrityMode mode = fullHashCheck ? IntegrityMode::FULL : IntegrityMode::FAST;

        Console::section(
            "Repairing '%s' (#%u) [%s integrity check]",
            instance->name.c_str(),
            instance->id,
            fullHashCheck ? "full SHA-1" : "quick"
        );
        Console::info(TAG, "User saves, settings, configs, and mods in %s will NOT be modified.",
                      instance->gameDirectory.string().c_str());

        if (progressCallback)
            progressCallback(0.05f, "Verifying client, libraries, and assets...");

        auto resolvedVersion = _minecraft.installVersion(
            instance->minecraftVersion,
            instance->loaderType,
            instance->loaderVersion,
            mode,
            &result.gameFiles
        );

        if (!resolvedVersion.has_value())
        {
            result.errorMessage = "Failed to verify/repair Minecraft " + instance->minecraftVersion;
            Console::error(TAG, "%s", result.errorMessage.c_str());
            return result;
        }

        if (progressCallback)
            progressCallback(0.65f, "Verifying Java runtime (" + resolvedVersion->javaRuntimeComponent + ")...");

        auto javaExecutable = _jreProvider->ensureRuntimeInstalled(
            resolvedVersion->javaRuntimeComponent,
            mode,
            &result.runtimeFiles
        );

        if (!javaExecutable.has_value())
        {
            result.errorMessage = "Failed to verify/repair JRE: " + resolvedVersion->javaRuntimeComponent;
            Console::error(TAG, "%s", result.errorMessage.c_str());
            return result;
        }

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime
        ).count();

        result.success = (result.totalFailed() == 0);

        if (progressCallback)
            progressCallback(1.0f, result.success ? "Repair complete" : "Repair finished with errors");

        if (result.totalRepaired() == 0 && result.totalFailed() == 0)
        {
            Console::success(
                "All %zu files verified intact in %.2fs (no repairs needed).",
                result.totalChecked(),
                static_cast<double>(elapsedMs) / 1000.0
            );
        }
        else if (result.success)
        {
            Console::success(
                "Repaired %zu file(s) (%zu missing, %zu corrupted) out of %zu checked in %.2fs. User data untouched.",
                result.totalRepaired(),
                result.totalMissing(),
                result.totalCorrupted(),
                result.totalChecked(),
                static_cast<double>(elapsedMs) / 1000.0
            );
        }
        else
        {
            result.errorMessage = "Some files failed to redownload during repair";
            Console::error(
                TAG,
                "Repair completed with %zu failed file(s) (%zu repaired / %zu checked).",
                result.totalFailed(),
                result.totalRepaired(),
                result.totalChecked()
            );
        }

        return result;
    }

    bool Application::launchInstance(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        Console::section("Preparing '%s' (#%u)", instance->name.c_str(), instance->id);

        if (SharedInstanceClient::role(*instance) == "member")
        {
            Console::step("Checking for shared-instance updates...");
            if (!_sharedInstances.sync(*instance, _instances))
                Console::warn(TAG, "Shared instance sync failed; continuing with local files");
        }

        IntegrityReport gameIntegrity;
        auto resolvedVersion = _minecraft.installVersion(
            instance->minecraftVersion,
            instance->loaderType,
            instance->loaderVersion,
            IntegrityMode::FAST,
            &gameIntegrity
        );

        if (!resolvedVersion.has_value())
        {
            Console::error(TAG, "Failed to install Minecraft %s", instance->minecraftVersion.c_str());
            return false;
        }

        IntegrityReport jreIntegrity;
        auto javaExecutable = _jreProvider->ensureRuntimeInstalled(
            resolvedVersion->javaRuntimeComponent,
            IntegrityMode::FAST,
            &jreIntegrity
        );
        if (!javaExecutable.has_value())
        {
            Console::error(TAG, "Failed to acquire JRE: %s", resolvedVersion->javaRuntimeComponent.c_str());
            return false;
        }

        const std::size_t corruptedBeforeLaunch =
            gameIntegrity.corruptedCount + jreIntegrity.corruptedCount;
        if (corruptedBeforeLaunch > 0)
        {
            Console::success(
                "Pre-launch integrity check auto-repaired %zu corrupted file(s).",
                corruptedBeforeLaunch
            );
        }

        LaunchAccount account;
        auto savedAccount = AccountManager::loadActiveAccount();

        if (savedAccount.has_value() && savedAccount->isCustomAuth())
        {
            account.username = savedAccount->username;
            account.uuid = savedAccount->uuid;
            account.accessToken = savedAccount->accessToken;
            account.userType = "mojang";
            account.authServerUrl = savedAccount->authServerUrl;

            std::vector<std::filesystem::path> conflictingAuthMods;
            std::error_code modsError;
            std::filesystem::path modsDirectory = instance->gameDirectory / "mods";
            if (std::filesystem::exists(modsDirectory, modsError))
            {
                for (const auto& entry : std::filesystem::directory_iterator(modsDirectory, modsError))
                {
                    if (!entry.is_regular_file() || entry.path().extension() != ".jar")
                        continue;

                    std::string lowerName = entry.path().filename().string();
                    for (char& ch : lowerName)
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

                    if (lowerName.find("authlib") != std::string::npos)
                        conflictingAuthMods.push_back(entry.path());
                }
            }

            bool useLauncherAuthHook = true;
            if (!conflictingAuthMods.empty())
            {
                std::vector<std::string> conflictingNames;
                conflictingNames.reserve(conflictingAuthMods.size());
                for (const auto& modPath : conflictingAuthMods)
                    conflictingNames.push_back(modPath.filename().string());

                bool shouldDisable = false;
                if (_callbacks.promptDisableAuthlibMods)
                {
                    shouldDisable = _callbacks.promptDisableAuthlibMods(conflictingNames);
                }
                else
                {
                    Console::warn(TAG, "Found existing authlib mod(s) in mods/:");
                    for (const auto& name : conflictingNames)
                        Console::plain("    - %s", name.c_str());

                    std::cout << "\033[1;33m::\033[0m Disable conflicting authlib mod(s) and use IRMH launcher auth? [Y/n] ";
                    std::string userChoice;
                    std::getline(std::cin, userChoice);
                    shouldDisable = userChoice.empty() || userChoice[0] == 'Y' || userChoice[0] == 'y';
                }

                if (shouldDisable)
                {
                    for (const auto& modPath : conflictingAuthMods)
                    {
                        std::filesystem::path disabledPath = modPath;
                        disabledPath += ".disabled";
                        std::error_code renameError;
                        std::filesystem::rename(modPath, disabledPath, renameError);
                        if (renameError)
                        {
                            Console::error(TAG, "Failed to disable %s: %s",
                                           modPath.filename().string().c_str(), renameError.message().c_str());
                        }
                        else
                        {
                            Console::success("Disabled %s", modPath.filename().string().c_str());
                        }
                    }
                }
                else
                {
                    useLauncherAuthHook = false;
                    account.authServerUrl.clear();
                    Console::info(TAG, "Keeping modpack authlib enabled; skipping launcher authlib-injector hook.");
                }
            }

            if (useLauncherAuthHook)
            {
                auto injectorJar = AccountManager::ensureAuthlibInjectorInstalled(_downloads);
                if (!injectorJar.has_value())
                    return false;
                account.authlibInjectorJarPath = *injectorJar;
            }
        }
        else
        {
            std::string activePlayer = (savedAccount.has_value() && !savedAccount->username.empty())
                ? savedAccount->username
                : (instance->playerName.empty() ? _globalSettings.defaultPlayerName : instance->playerName);
            account = LaunchAccount::createOffline(activePlayer);
        }

        const bool hideTerminal = _callbacks.isGuiMode ? false : _globalSettings.hideTerminalOnLaunch;
        const bool waitForExit = _callbacks.isGuiMode ? true : _globalSettings.hideTerminalOnLaunch;
        const std::uint32_t launchedId = instance->id;

        return Launcher::launch(
            *instance,
            *resolvedVersion,
            *javaExecutable,
            account,
            hideTerminal,
            waitForExit,
            [this, launchedId]()
            {
                if (_callbacks.onGameStarted)
                    _callbacks.onGameStarted(launchedId);
            }
        );
    }

    bool Application::manageInstanceMods(std::uint32_t instanceId, const std::vector<std::string>& subArgs)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        std::filesystem::path modsDir = instance->gameDirectory / "mods";
        std::error_code ec;
        if (!std::filesystem::exists(modsDir, ec))
        {
            Console::info(TAG, "No mods/ directory found for '%s'", instance->name.c_str());
            return true;
        }

        struct ModEntry
        {
            std::filesystem::path path;
            std::string displayName;
            bool enabled = true;
            std::uintmax_t sizeBytes = 0;
        };

        std::vector<ModEntry> mods;
        for (const auto& entry : std::filesystem::directory_iterator(modsDir, ec))
        {
            if (!entry.is_regular_file())
                continue;

            std::string fname = entry.path().filename().string();
            bool isEnabled = fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".jar") == 0;
            bool isDisabled = fname.size() > 13 && fname.compare(fname.size() - 13, 13, ".jar.disabled") == 0;
            if (!isEnabled && !isDisabled)
                continue;

            ModEntry item;
            item.path = entry.path();
            item.displayName = isDisabled ? fname.substr(0, fname.size() - 9) : fname;
            item.enabled = isEnabled;
            item.sizeBytes = entry.file_size(ec);
            mods.push_back(std::move(item));
        }

        std::sort(mods.begin(), mods.end(), [](const ModEntry& a, const ModEntry& b) {
            return a.displayName < b.displayName;
        });

        auto formatSize = [](std::uintmax_t bytes) -> std::string {
            if (bytes >= 1024 * 1024)
                return std::to_string(bytes / (1024 * 1024)) + "." + std::to_string((bytes % (1024 * 1024)) * 10 / (1024 * 1024)) + " MB";
            if (bytes >= 1024)
                return std::to_string(bytes / 1024) + " KB";
            return std::to_string(bytes) + " B";
        };

        std::string action = subArgs.empty() ? "list" : subArgs[0];

        if (action == "list" || action == "ls")
        {
            if (mods.empty())
            {
                Console::info(TAG, "No mods found in '%s'", instance->name.c_str());
                return true;
            }

            std::size_t enabledCount = 0;
            for (const auto& m : mods)
                if (m.enabled) ++enabledCount;

            Console::section("Mods in '%s' (%zu loaded, %zu disabled)",
                             instance->name.c_str(), enabledCount, mods.size() - enabledCount);
            Console::plain("  %-4s  %-8s  %-48s  %s", "#", "STATUS", "MOD FILE", "SIZE");
            Console::plain("  %-4s  %-8s  %-48s  %s", "----", "--------", "------------------------------------------------", "--------");

            for (std::size_t i = 0; i < mods.size(); ++i)
            {
                const auto& m = mods[i];
                const char* statusBadge = m.enabled ? "\033[1;32m[ON]\033[0m    " : "\033[1;33m[OFF]\033[0m   ";
                Console::plain("  %-4zu  %s  %-48s  %s",
                               i + 1, statusBadge, m.displayName.c_str(), formatSize(m.sizeBytes).c_str());
            }
            return true;
        }

        bool wantDisable = (action == "disable" || action == "remove" || action == "rm");
        bool wantEnable = (action == "enable");

        if (!wantDisable && !wantEnable)
        {
            Console::error(TAG, "Unknown mods action '%s'. Usage: mods <id|name> [list | disable|remove <mod> | enable <mod>]", action.c_str());
            return false;
        }

        if (subArgs.size() < 2)
        {
            Console::error(TAG, "Usage: mods <id|name> %s <index|name>", action.c_str());
            return false;
        }

        std::string query = joinArgs(subArgs, 1);
        std::vector<std::size_t> matches;

        try
        {
            std::size_t pos = 0;
            unsigned long idx = std::stoul(query, &pos);
            if (pos == query.size() && idx >= 1 && idx <= mods.size())
                matches.push_back(idx - 1);
        }
        catch (...) {}

        if (matches.empty())
        {
            std::string lowerQuery = query;
            for (char& ch : lowerQuery)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

            for (std::size_t i = 0; i < mods.size(); ++i)
            {
                std::string lowerName = mods[i].displayName;
                for (char& ch : lowerName)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

                if (lowerName.find(lowerQuery) != std::string::npos)
                    matches.push_back(i);
            }
        }

        if (matches.empty())
        {
            Console::error(TAG, "No mod matching '%s' found in '%s'", query.c_str(), instance->name.c_str());
            return false;
        }

        if (matches.size() > 1)
        {
            Console::warn(TAG, "Multiple mods match '%s'. Specify a more exact name or use its # index:", query.c_str());
            for (std::size_t idx : matches)
                Console::plain("  [%zu] %s (%s)", idx + 1, mods[idx].displayName.c_str(), mods[idx].enabled ? "ON" : "OFF");
            return false;
        }

        const auto& target = mods[matches[0]];
        if (wantDisable)
        {
            if (!target.enabled)
            {
                Console::info(TAG, "'%s' is already disabled.", target.displayName.c_str());
                return true;
            }
            std::filesystem::path disabledPath = target.path;
            disabledPath += ".disabled";
            std::filesystem::rename(target.path, disabledPath, ec);
            if (ec)
            {
                Console::error(TAG, "Failed to disable %s: %s", target.displayName.c_str(), ec.message().c_str());
                return false;
            }
            Console::success("Disabled %s (kept on disk as .jar.disabled)", target.displayName.c_str());
            return true;
        }
        else
        {
            if (target.enabled)
            {
                Console::info(TAG, "'%s' is already enabled.", target.displayName.c_str());
                return true;
            }
            std::filesystem::path enabledPath = target.path.parent_path() / target.displayName;
            std::filesystem::rename(target.path, enabledPath, ec);
            if (ec)
            {
                Console::error(TAG, "Failed to enable %s: %s", target.displayName.c_str(), ec.message().c_str());
                return false;
            }
            Console::success("Enabled %s", target.displayName.c_str());
            return true;
        }
    }

    int Application::runCommand(const std::vector<std::string>& args)
    {
        if (args.empty())
        {
            printHelp();
            return 0;
        }

        const std::string& command = args[0];

        if (command == "help" || command == "-h" || command == "--help")
        {
            printHelp();
            return 0;
        }

        if (command == "list" || command == "ls")
        {
            listInstances();
            return 0;
        }

        if (command == "create")
        {
            if (args.size() < 3)
            {
                Console::error(TAG, "Usage: create <name> <mc_ver> [loader] [loader_ver]");
                return 1;
            }
            std::string loader = (args.size() >= 4) ? args[3] : "vanilla";
            std::string loaderVer = (args.size() >= 5) ? args[4] : "latest";
            return createInstance(args[1], args[2], loader, loaderVer) != 0 ? 0 : 1;
        }

        if (command == "edit")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: edit <id|name> <name|memory|player|mc|loader|loader_ver> <value>");
                return 1;
            }

            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }

            std::string effectivePlayer = instance->playerName.empty()
                ? (_globalSettings.defaultPlayerName + " (default)")
                : instance->playerName;

            if (args.size() == 2)
            {
                Console::section("Instance #%u Settings (%s)", instance->id, instance->name.c_str());
                Console::plain("  name       = %s", instance->name.c_str());
                Console::plain("  memory     = %d", instance->maxMemoryMb);
                Console::plain("  player     = %s", effectivePlayer.c_str());
                Console::plain("  mc         = %s", instance->minecraftVersion.c_str());
                Console::plain("  loader     = %s", ModLoaderHandler::loaderTypeToString(instance->loaderType).c_str());
                Console::plain("  loader_ver = %s", instance->loaderVersion.c_str());
                Console::plain("  dir        = %s", instance->gameDirectory.string().c_str());
                Console::plain("");
                Console::plain("Usage: edit <id|name> <name|memory|player|mc|loader|loader_ver> <value>");
                return 0;
            }

            const std::string& field = args[2];
            if (args.size() == 3)
            {
                if (field == "name") Console::plain("  name = %s", instance->name.c_str());
                else if (field == "memory" || field == "ram") Console::plain("  memory = %d", instance->maxMemoryMb);
                else if (field == "player" || field == "username") Console::plain("  player = %s", effectivePlayer.c_str());
                else if (field == "mc" || field == "version") Console::plain("  mc = %s", instance->minecraftVersion.c_str());
                else if (field == "loader") Console::plain("  loader = %s", ModLoaderHandler::loaderTypeToString(instance->loaderType).c_str());
                else if (field == "loader_ver") Console::plain("  loader_ver = %s", instance->loaderVersion.c_str());
                else
                {
                    Console::error(TAG, "Unknown field '%s'", field.c_str());
                    return 1;
                }
                Console::plain("Usage: edit %s %s <value>", args[1].c_str(), field.c_str());
                return 0;
            }

            return editInstance(instance->id, field, joinArgs(args, 3)) ? 0 : 1;
        }

        if (command == "import")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: import <path/to/pack.mrpack> [custom_name]");
                return 1;
            }
            std::string customName = (args.size() >= 3) ? args[2] : "";
            return _mrpackInstaller.installFromFile(args[1], _globalSettings, customName).has_value() ? 0 : 1;
        }

        if (command == "search" || command == "-Ss")
        {
            std::string typeFilter;
            std::vector<std::string> queryTerms;

            for (std::size_t i = 1; i < args.size(); ++i)
            {
                if (args[i] == "-t" && i + 1 < args.size())
                    typeFilter = args[++i];
                else if (args[i] == "-Ss")
                    continue;
                else
                    queryTerms.push_back(args[i]);
            }

            if (queryTerms.empty())
            {
                Console::error(TAG, "Usage: search [-t mod|modpack|shader|resourcepack] <query>");
                return 1;
            }

            searchModrinthInteractive(joinArgs(queryTerms, 0), typeFilter);
            return 0;
        }

        if (command == "mods")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: mods <id|name> [list | disable|remove <mod> | enable <mod>]");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }
            std::vector<std::string> subArgs(args.begin() + 2, args.end());
            return manageInstanceMods(instance->id, subArgs) ? 0 : 1;
        }

        if (command == "check")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: check <id|name>");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }
            ModCompatChecker::verifyAndResolveInstanceMods(*instance);
            return 0;
        }

        if (command == "update")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: update <id|name> [target_mc_version]");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }

            std::string targetMcVersion = (args.size() >= 3) ? args[2] : "";
            bool updated = ModUpdater::updateInstanceMods(*instance, _downloads, targetMcVersion);
            if (updated && !targetMcVersion.empty() && targetMcVersion != instance->minecraftVersion)
            {
                InstanceConfig migrated = *instance;
                migrated.minecraftVersion = targetMcVersion;
                if (_instances.saveInstance(migrated))
                {
                    _instances.loadAll();
                    Console::success("Migrated instance #%u to Minecraft %s", instance->id, targetMcVersion.c_str());
                }
            }
            return updated ? 0 : 1;
        }

        if (command == "repair")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: repair <id|name> [--quick]");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }
            bool fullHashCheck = true;
            for (std::size_t i = 2; i < args.size(); ++i)
            {
                if (args[i] == "--quick" || args[i] == "-q")
                    fullHashCheck = false;
            }
            auto res = repairInstance(instance->id, fullHashCheck);
            return res.success ? 0 : 1;
        }

        if (command == "launch")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: launch <id|name>");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }
            return launchInstance(instance->id) ? 0 : 1;
        }

        if (command == "delete" || command == "rm")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: delete <id|name>");
                return 1;
            }
            auto instance = resolveInstanceTarget(_instances, args[1]);
            if (!instance.has_value())
            {
                Console::error(TAG, "Instance '%s' not found", args[1].c_str());
                return 1;
            }
            if (deleteInstance(instance->id))
            {
                Console::success("Deleted instance #%u ('%s')", instance->id, instance->name.c_str());
                return 0;
            }
            Console::error(TAG, "Could not delete instance #%u", instance->id);
            return 1;
        }

        if (command == "account")
        {
            if (args.size() >= 4 && args[1] == "login")
            {
                const std::string& serverUrl = args[2];
                const std::string& email = args[3];
                std::cout << "Password for " << email << ": ";
                std::string password = readHiddenPassword();
                return AccountManager::loginCustomYggdrasil(serverUrl, email, password).has_value() ? 0 : 1;
            }
            if (args.size() >= 3 && args[1] == "offline")
            {
                AuthAccount offline;
                offline.accountType = "offline";
                offline.username = args[2];
                AccountManager::saveActiveAccount(offline);
                Console::success("Switched to offline account '%s'", offline.username.c_str());
                return 0;
            }
            if (args.size() >= 2 && args[1] == "logout")
            {
                AccountManager::clearActiveAccount();
                Console::success("Logged out (reverted to default offline account)");
                return 0;
            }

            auto active = AccountManager::loadActiveAccount();
            Console::section("Active Account");
            if (active.has_value() && active->isCustomAuth())
            {
                Console::plain("  Mode     = Custom Auth Server");
                Console::plain("  Server   = %s", active->authServerUrl.c_str());
                Console::plain("  Username = %s", active->username.c_str());
                Console::plain("  UUID     = %s", active->uuid.c_str());
            }
            else
            {
                std::string user = active.has_value() ? active->username : _globalSettings.defaultPlayerName;
                Console::plain("  Mode     = Offline");
                Console::plain("  Username = %s", user.c_str());
            }
            return 0;
        }

        if (command == "config")
        {
            if (args.size() >= 4 && args[1] == "set")
            {
                const std::string& key = args[2];
                const std::string& value = args[3];
                if (key == "defaultPlayerName")
                    _globalSettings.defaultPlayerName = value;
                else if (key == "defaultMaxMemoryMb")
                    _globalSettings.defaultMaxMemoryMb = std::stoi(value);
                else if (key == "downloadWorkerCount")
                    _globalSettings.downloadWorkerCount = static_cast<std::size_t>(std::stoul(value));
                else if (key == "jreVendor")
                    _globalSettings.jreVendor = value;
                else if (key == "useColorOutput")
                {
                    _globalSettings.useColorOutput = (value == "true" || value == "1");
                    Console::setColorEnabled(_globalSettings.useColorOutput);
                }
                else if (key == "hideTerminalOnLaunch")
                {
                    _globalSettings.hideTerminalOnLaunch = (value == "true" || value == "1");
                }
                else
                {
                    Console::error(TAG, "Unknown config key: %s", key.c_str());
                    return 1;
                }

                LauncherConfigManager::save(_globalSettings);
                Console::success("Updated %s = %s", key.c_str(), value.c_str());
                return 0;
            }

            printConfig();
            return 0;
        }

        if (command == "compat")
        {
            if (args.size() < 3)
            {
                Console::error(TAG, "Usage: compat <version> <expression>");
                return 1;
            }
            std::string expr = joinArgs(args, 2);
            bool ok = CompatibilityResolver::satisfiesExpression(args[1], expr);
            Console::info(TAG, "%s satisfies '%s': %s", args[1].c_str(), expr.c_str(), ok ? "YES" : "NO");
            return ok ? 0 : 1;
        }

        if (command == "shared")
        {
            if (args.size() < 2 || args[1] == "status")
            {
                auto info = sharedAccountInfo();
                Console::section("Modrinth Shared Instances");
                if (info.signedIn)
                    Console::plain("  Account = %s (%s)", info.username.c_str(), info.userId.c_str());
                else
                    Console::plain("  Account = Not signed in");
                Console::plain("  Usage: shared <login [token] | logout | status | join <url|id> | create <id|name> | push <id|name> | invite <id|name> | sync <id|name> | domains [add|remove <host>]>");
                return 0;
            }

            const std::string& sub = args[1];
            if (sub == "login")
            {
                std::string token;
                if (args.size() >= 3)
                    token = args[2];
                else
                {
                    std::cout << "Modrinth Personal Access Token: ";
                    token = readHiddenPassword();
                }
                return sharedLogin(token) ? 0 : 1;
            }
            if (sub == "logout")
                return sharedLogout() ? 0 : 1;
            if (sub == "domains")
            {
                if (args.size() >= 4 && args[2] == "add")
                    return SharedInstanceClient::addCustomTrustedDomain(args[3]) ? 0 : 1;
                if (args.size() >= 4 && (args[2] == "remove" || args[2] == "rm"))
                    return SharedInstanceClient::removeCustomTrustedDomain(args[3]) ? 0 : 1;
                Console::section("Whitelisted Shared-Instance Domains");
                for (const auto& d : SharedInstanceClient::listTrustedDomains())
                    Console::plain("  - %s", d.c_str());
                Console::plain("  Extra file: %s", (StorageHandler::getStoragePath() / "shared_trusted_domains.txt").string().c_str());
                return 0;
            }
            if (sub == "join")
            {
                if (args.size() < 3)
                {
                    Console::error(TAG, "Usage: shared join <modrinth_share_url_or_id>");
                    return 1;
                }
                return joinSharedInstance(args[2]).has_value() ? 0 : 1;
            }
            if (sub == "create" || sub == "push" || sub == "invite" || sub == "sync")
            {
                if (args.size() < 3)
                {
                    Console::error(TAG, "Usage: shared %s <id|name>", sub.c_str());
                    return 1;
                }
                auto instance = resolveInstanceTarget(_instances, args[2]);
                if (!instance.has_value())
                {
                    Console::error(TAG, "Instance '%s' not found", args[2].c_str());
                    return 1;
                }
                if (sub == "create") return createSharedInstance(instance->id) ? 0 : 1;
                if (sub == "push")   return pushSharedInstance(instance->id) ? 0 : 1;
                if (sub == "invite") return createSharedInvite(instance->id).has_value() ? 0 : 1;
                return syncSharedInstance(instance->id) ? 0 : 1;
            }

            Console::error(TAG, "Unknown shared subcommand '%s'", sub.c_str());
            return 1;
        }

        Console::error(TAG, "Unknown command: '%s' (type 'help')", command.c_str());
        return 1;
    }

    void Application::setInteractionCallbacks(InteractionCallbacks callbacks)
    {
        _callbacks = std::move(callbacks);
    }

    bool Application::saveSettings(const GlobalLauncherSettings& newSettings)
    {
        _globalSettings = newSettings;
        Console::setColorEnabled(_globalSettings.useColorOutput);
        return LauncherConfigManager::save(_globalSettings);
    }

    std::optional<std::uint32_t> Application::importModpack(
        const std::filesystem::path& mrpackPath,
        const std::string& customName)
    {
        return _mrpackInstaller.installFromFile(
            mrpackPath,
            _globalSettings,
            customName,
            _callbacks.promptModCompatAction
        );
    }

    std::vector<InstanceModEntry> Application::listInstanceMods(std::uint32_t instanceId) const
    {
        std::vector<InstanceModEntry> mods;
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
            return mods;

        std::filesystem::path modsDir = instance->gameDirectory / "mods";
        std::error_code ec;
        if (!std::filesystem::exists(modsDir, ec))
            return mods;

        for (const auto& entry : std::filesystem::directory_iterator(modsDir, ec))
        {
            if (!entry.is_regular_file())
                continue;

            std::string fname = entry.path().filename().string();
            bool isEnabled = fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".jar") == 0;
            bool isDisabled = fname.size() > 13 && fname.compare(fname.size() - 13, 13, ".jar.disabled") == 0;
            if (!isEnabled && !isDisabled)
                continue;

            InstanceModEntry item;
            item.path = entry.path();
            item.displayName = isDisabled ? fname.substr(0, fname.size() - 9) : fname;
            item.enabled = isEnabled;
            item.sizeBytes = entry.file_size(ec);
            mods.push_back(std::move(item));
        }

        std::sort(mods.begin(), mods.end(), [](const InstanceModEntry& a, const InstanceModEntry& b) {
            std::string la = a.displayName;
            std::string lb = b.displayName;
            std::transform(la.begin(), la.end(), la.begin(), ::tolower);
            std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
            return la < lb;
        });

        return mods;
    }

    bool Application::toggleInstanceMod(std::uint32_t instanceId, const std::string& modDisplayName, bool enable)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
            return false;

        std::filesystem::path modsDir = instance->gameDirectory / "mods";
        std::filesystem::path enabledPath = modsDir / modDisplayName;
        std::filesystem::path disabledPath = modsDir / (modDisplayName + ".disabled");
        std::error_code ec;

        if (enable)
        {
            if (std::filesystem::exists(enabledPath, ec))
                return true;
            if (!std::filesystem::exists(disabledPath, ec))
                return false;
            std::filesystem::rename(disabledPath, enabledPath, ec);
            if (!ec)
                Console::success("Enabled %s", modDisplayName.c_str());
            return !ec;
        }
        else
        {
            if (std::filesystem::exists(disabledPath, ec))
                return true;
            if (!std::filesystem::exists(enabledPath, ec))
                return false;
            std::filesystem::rename(enabledPath, disabledPath, ec);
            if (!ec)
                Console::success("Disabled %s", modDisplayName.c_str());
            return !ec;
        }
    }

    bool Application::removeInstanceMod(std::uint32_t instanceId, const std::string& modDisplayName)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
            return false;

        std::filesystem::path modsDir = instance->gameDirectory / "mods";
        std::error_code ec;
        bool removed = false;
        removed |= std::filesystem::remove(modsDir / modDisplayName, ec);
        removed |= std::filesystem::remove(modsDir / (modDisplayName + ".disabled"), ec);
        if (removed)
            Console::success("Removed mod %s", modDisplayName.c_str());
        return removed;
    }

    bool Application::checkInstanceMods(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }
        return ModCompatChecker::verifyAndResolveInstanceMods(*instance, _callbacks.promptModCompatAction);
    }

    bool Application::updateInstanceMods(std::uint32_t instanceId, const std::string& targetMcVersion)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        bool updated = ModUpdater::updateInstanceMods(
            *instance,
            _downloads,
            targetMcVersion,
            _callbacks.promptConfirmUpdatePlan,
            _callbacks.promptUpdateConflict
        );

        if (updated && !targetMcVersion.empty() && targetMcVersion != instance->minecraftVersion)
        {
            InstanceConfig migrated = *instance;
            migrated.minecraftVersion = targetMcVersion;
            if (_instances.saveInstance(migrated))
            {
                _instances.loadAll();
                Console::success("Migrated instance #%u to Minecraft %s", instance->id, targetMcVersion.c_str());
            }
        }
        return updated;
    }

    bool Application::installModrinthProject(const ModrinthSearchHit& project, std::uint32_t instanceId)
    {
        if (project.projectType == "modpack")
        {
            auto mrpackPath = _modrinthClient.downloadModpackFile(project);
            if (!mrpackPath.has_value())
                return false;
            return importModpack(*mrpackPath, project.title).has_value();
        }

        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }

        if (!_modrinthClient.installModIntoInstance(project, *instance))
            return false;

        ModCompatChecker::verifyAndResolveInstanceMods(*instance, _callbacks.promptModCompatAction);
        return true;
    }

    bool Application::sharedLogin(const std::string& token)
    {
        return _sharedInstances.login(token);
    }

    bool Application::sharedLogout()
    {
        return _sharedInstances.logout();
    }

    SharedAccountInfo Application::sharedAccountInfo() const
    {
        return SharedInstanceClient::getAccountInfo();
    }

    std::optional<std::uint32_t> Application::joinSharedInstance(const std::string& inviteReference)
    {
        return _sharedInstances.join(
            inviteReference,
            _instances,
            _globalSettings.defaultPlayerName,
            _globalSettings.defaultMaxMemoryMb,
            _callbacks.promptConfirmJoinShared,
            _callbacks.onSharedProgress
        );
    }

    bool Application::createSharedInstance(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }
        return _sharedInstances.create(*instance, _callbacks.onSharedProgress);
    }

    bool Application::pushSharedInstance(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }
        return _sharedInstances.push(*instance, _callbacks.onSharedProgress);
    }

    std::optional<std::string> Application::createSharedInvite(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return std::nullopt;
        }
        return _sharedInstances.invite(*instance);
    }

    bool Application::syncSharedInstance(std::uint32_t instanceId)
    {
        auto instance = _instances.getInstanceById(instanceId);
        if (!instance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", instanceId);
            return false;
        }
        return _sharedInstances.sync(*instance, _instances, _callbacks.onSharedProgress);
    }
}
