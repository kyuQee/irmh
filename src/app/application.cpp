#include "application.h"

#include "auth/account_manager.h"
#ifndef _WIN32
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

#include <cctype>
#include <iostream>
#include <sstream>

namespace
{
    constexpr const char* TAG = "Application";

    std::string readHiddenPassword()
    {
        std::string password;
#ifndef _WIN32
        termios oldSettings{};
        tcgetattr(STDIN_FILENO, &oldSettings);
        termios newSettings = oldSettings;
        newSettings.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &newSettings);
        std::getline(std::cin, password);
        tcsetattr(STDIN_FILENO, TCSANOW, &oldSettings);
        std::cout << '\n';
#else
        std::getline(std::cin, password);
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
}

namespace irmh
{
    Application::Application()
        : _downloads(8),
          _minecraft(_downloads),
          _mrpackInstaller(_downloads, _instances),
          _modrinthClient(_downloads),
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
        std::cout << "\033[1;32m==>\033[0m Target instance ID: ";
        std::string instanceIdLine;
        std::getline(std::cin, instanceIdLine);

        std::uint32_t targetId = 0;
        try
        {
            targetId = static_cast<std::uint32_t>(std::stoul(instanceIdLine));
        }
        catch (...)
        {
            Console::error(TAG, "Invalid instance ID");
            return;
        }

        auto targetInstance = _instances.getInstanceById(targetId);
        if (!targetInstance.has_value())
        {
            Console::error(TAG, "Instance #%u not found", targetId);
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
            Console::plain(
                "  #%-3u  %-22s  %-10s  %-18s  %d MB",
                instance.id,
                instance.name.c_str(),
                instance.minecraftVersion.c_str(),
                loaderDisplay.c_str(),
                instance.maxMemoryMb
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
        Console::plain("  edit <id> <field> <value>                     Edit instance (name|memory|player|mc|loader|loader_ver)");
        Console::plain("  import <file.mrpack> [name]                   Import a Modrinth modpack");
        Console::plain("  search [-t mod|modpack|shader|resourcepack] <query>   Search & install from Modrinth");
        Console::plain("  check <id>                                    Check mod dependencies/conflicts & resolve");
        Console::plain("  update <id> [target_mc_ver]                   Graph-solve, auto-install deps & update/migrate");
        Console::plain("  launch <id>                                   Install & launch an instance");
        Console::plain("  delete <id>                                   Delete an instance (reuses lowest ID)");
        Console::plain("  account [login <url> <email> | offline <user> | logout]  Manage auth account");
        Console::plain("  config [set <key> <value>]                    View or update global config");
        Console::plain("  compat <ver> <expr>                           Test a version constraint");
        Console::plain("  help | quit                                   Show help or leave (irmh) shell");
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

        auto resolvedVersion = _minecraft.installVersion(
            instance->minecraftVersion,
            instance->loaderType,
            instance->loaderVersion
        );

        if (!resolvedVersion.has_value())
        {
            Console::error(TAG, "Failed to install Minecraft %s", instance->minecraftVersion.c_str());
            return false;
        }

        auto javaExecutable = _jreProvider->ensureRuntimeInstalled(resolvedVersion->javaRuntimeComponent);
        if (!javaExecutable.has_value())
        {
            Console::error(TAG, "Failed to acquire JRE: %s", resolvedVersion->javaRuntimeComponent.c_str());
            return false;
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

            // Detect authlib mods in mods/ that conflict with launcher authlib-injector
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
                Console::warn(TAG, "Found existing authlib mod(s) in mods/:");
                for (const auto& modPath : conflictingAuthMods)
                    Console::plain("    - %s", modPath.filename().string().c_str());

                std::cout << "[1;33m::[0m Disable conflicting authlib mod(s) and use IRMH launcher auth? [Y/n] ";
                std::string userChoice;
                std::getline(std::cin, userChoice);

                if (userChoice.empty() || userChoice[0] == 'Y' || userChoice[0] == 'y')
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
        return Launcher::launch(
            *instance,
            *resolvedVersion,
            *javaExecutable,
            account,
            _globalSettings.hideTerminalOnLaunch
        );
    }

    ModLoaderType parseLoaderType(const std::string& raw)
    {
        std::string lower = raw;
        for (char& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (lower == "fabric") return ModLoaderType::FABRIC;
        if (lower == "quilt")  return ModLoaderType::QUILT;
        if (lower == "forge" || lower == "neoforge") return ModLoaderType::FORGE;
        return ModLoaderType::VANILLA;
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
                Console::error(TAG, "Usage: edit <id> <name|memory|player|mc|loader|loader_ver> <value>");
                return 1;
            }
            try
            {
                std::uint32_t id = static_cast<std::uint32_t>(std::stoul(args[1]));
                auto instance = _instances.getInstanceById(id);
                if (!instance.has_value())
                {
                    Console::error(TAG, "Instance #%u not found", id);
                    return 1;
                }

                std::string effectivePlayer = instance->playerName.empty()
                    ? (_globalSettings.defaultPlayerName + " (default)")
                    : instance->playerName;

                if (args.size() == 2)
                {
                    Console::section("Instance #%u Settings (%s)", id, instance->name.c_str());
                    Console::plain("  name       = %s", instance->name.c_str());
                    Console::plain("  memory     = %d", instance->maxMemoryMb);
                    Console::plain("  player     = %s", effectivePlayer.c_str());
                    Console::plain("  mc         = %s", instance->minecraftVersion.c_str());
                    Console::plain("  loader     = %s", ModLoaderHandler::loaderTypeToString(instance->loaderType).c_str());
                    Console::plain("  loader_ver = %s", instance->loaderVersion.c_str());
                    Console::plain("  dir        = %s", instance->gameDirectory.string().c_str());
                    Console::plain("");
                    Console::plain("Usage: edit <id> <name|memory|player|mc|loader|loader_ver> <value>");
                    return 0;
                }

                const std::string& field = args[2];
                if (args.size() == 3)
                {
                    if (field == "name")
                        Console::plain("  name = %s", instance->name.c_str());
                    else if (field == "memory")
                        Console::plain("  memory = %d", instance->maxMemoryMb);
                    else if (field == "player")
                        Console::plain("  player = %s", effectivePlayer.c_str());
                    else if (field == "mc")
                        Console::plain("  mc = %s", instance->minecraftVersion.c_str());
                    else if (field == "loader")
                        Console::plain("  loader = %s", ModLoaderHandler::loaderTypeToString(instance->loaderType).c_str());
                    else if (field == "loader_ver")
                        Console::plain("  loader_ver = %s", instance->loaderVersion.c_str());
                    else
                    {
                        Console::error(TAG, "Unknown field '%s'", field.c_str());
                        return 1;
                    }
                    Console::plain("Usage: edit <id> %s <value>", field.c_str());
                    return 0;
                }

                InstanceConfig updated = *instance;
                std::string value = args[3];
                for (std::size_t i = 4; i < args.size(); ++i)
                    value += " " + args[i];

                if (field == "name")
                    updated.name = value;
                else if (field == "memory")
                    updated.maxMemoryMb = std::stoi(value);
                else if (field == "player")
                    updated.playerName = value;
                else if (field == "mc")
                    updated.minecraftVersion = value;
                else if (field == "loader")
                    updated.loaderType = parseLoaderType(value);
                else if (field == "loader_ver")
                    updated.loaderVersion = value;
                else
                {
                    Console::error(TAG, "Unknown field '%s'", field.c_str());
                    return 1;
                }

                if (!_instances.saveInstance(updated))
                {
                    Console::error(TAG, "Failed to save instance #%u", id);
                    return 1;
                }
                _instances.loadAll();
                Console::success("Updated instance #%u (%s = %s)", id, field.c_str(), value.c_str());
                return 0;
            }
            catch (const std::exception& e)
            {
                Console::error(TAG, "Edit failed: %s", e.what());
                return 1;
            }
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
                {
                    typeFilter = args[++i];
                }
                else if (args[i] == "-Ss")
                {
                    continue;
                }
                else
                {
                    queryTerms.push_back(args[i]);
                }
            }

            if (queryTerms.empty())
            {
                Console::error(TAG, "Usage: search [-t mod|modpack|shader|resourcepack] <query>");
                return 1;
            }

            searchModrinthInteractive(joinArgs(queryTerms, 0), typeFilter);
            return 0;
        }

        if (command == "check")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: check <id>");
                return 1;
            }
            try
            {
                std::uint32_t id = static_cast<std::uint32_t>(std::stoul(args[1]));
                auto instance = _instances.getInstanceById(id);
                if (!instance.has_value())
                {
                    Console::error(TAG, "Instance #%u not found", id);
                    return 1;
                }
                ModCompatChecker::verifyAndResolveInstanceMods(*instance);
                return 0;
            }
            catch (...)
            {
                Console::error(TAG, "Invalid instance ID: %s", args[1].c_str());
                return 1;
            }
        }

                if (command == "update")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: update <id> [target_mc_version]");
                return 1;
            }
            try
            {
                std::uint32_t id = static_cast<std::uint32_t>(std::stoul(args[1]));
                std::string targetMcVersion = (args.size() >= 3) ? args[2] : "";
                auto instance = _instances.getInstanceById(id);
                if (!instance.has_value())
                {
                    Console::error(TAG, "Instance #%u not found", id);
                    return 1;
                }

                bool updated = ModUpdater::updateInstanceMods(*instance, _downloads, targetMcVersion);
                if (updated && !targetMcVersion.empty() && targetMcVersion != instance->minecraftVersion)
                {
                    InstanceConfig migrated = *instance;
                    migrated.minecraftVersion = targetMcVersion;
                    if (_instances.saveInstance(migrated))
                    {
                        _instances.loadAll();
                        Console::success("Migrated instance #%u to Minecraft %s", id, targetMcVersion.c_str());
                    }
                }
                return updated ? 0 : 1;
            }
            catch (...)
            {
                Console::error(TAG, "Invalid instance ID: %s", args[1].c_str());
                return 1;
            }
        }

        if (command == "launch")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: launch <id>");
                return 1;
            }
            try
            {
                std::uint32_t id = static_cast<std::uint32_t>(std::stoul(args[1]));
                return launchInstance(id) ? 0 : 1;
            }
            catch (...)
            {
                Console::error(TAG, "Invalid instance ID: %s", args[1].c_str());
                return 1;
            }
        }

        if (command == "delete" || command == "rm")
        {
            if (args.size() < 2)
            {
                Console::error(TAG, "Usage: delete <id>");
                return 1;
            }
            try
            {
                std::uint32_t id = static_cast<std::uint32_t>(std::stoul(args[1]));
                if (deleteInstance(id))
                {
                    Console::success("Deleted instance #%u", id);
                    return 0;
                }
                Console::error(TAG, "Could not delete instance #%u", id);
                return 1;
            }
            catch (...)
            {
                Console::error(TAG, "Invalid instance ID: %s", args[1].c_str());
                return 1;
            }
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

        Console::error(TAG, "Unknown command: '%s' (type 'help')", command.c_str());
        return 1;
    }
}
