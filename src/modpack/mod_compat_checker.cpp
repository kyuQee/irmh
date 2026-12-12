#include "mod_compat_checker.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"
#include "version/version_compat.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>

namespace
{
    constexpr const char* TAG = "ModCompatChecker";

    std::string normalizeFabricRange(const std::string& rawRange)
    {
        std::string normalized;
        normalized.reserve(rawRange.size());
        for (char ch : rawRange)
            normalized.push_back(ch == ' ' ? ',' : ch);
        return normalized;
    }

    std::string extractFabricRange(const nlohmann::json& value)
    {
        if (value.is_string())
            return normalizeFabricRange(value.get<std::string>());

        if (value.is_array())
        {
            std::string joined;
            for (const auto& item : value)
            {
                if (!item.is_string())
                    continue;
                if (!joined.empty())
                    joined += "||";
                joined += normalizeFabricRange(item.get<std::string>());
            }
            return joined;
        }
        return "";
    }

    bool isBuiltinEnvironmentId(const std::string& dependencyId)
    {
        return dependencyId == "minecraft" ||
               dependencyId == "java" ||
               dependencyId == "fabricloader" ||
               dependencyId == "fabric-loader" ||
               dependencyId == "quilt_loader" ||
               dependencyId == "forge";
    }
}

namespace irmh
{
    std::string ModCompatChecker::readFileFromJar(
        const std::filesystem::path& jarPath,
        const std::string& internalFilePath)
    {
#ifdef _WIN32
        std::string command = "tar -xOf \"" + jarPath.string() + "\" \"" + internalFilePath + "\" 2>nul";
        FILE* pipe = _popen(command.c_str(), "r");
#else
        std::string command = "unzip -p \"" + jarPath.string() + "\" \"" + internalFilePath + "\" 2>/dev/null";
        FILE* pipe = popen(command.c_str(), "r");
#endif
        if (!pipe)
            return "";

        std::string output;
        char buffer[4096];
        while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr)
            output += buffer;

#ifdef _WIN32
        _pclose(pipe);
#else
        pclose(pipe);
#endif
        return output;
    }

    void ModCompatChecker::parseFabricModJson(
        const std::string& jsonText,
        const std::filesystem::path& jarPath,
        bool isNestedJar,
        std::vector<ScannedModInfo>& outMods)
    {
        if (jsonText.empty())
            return;

        try
        {
            nlohmann::json modJson = nlohmann::json::parse(jsonText);

            ScannedModInfo modInfo;
            modInfo.modId = modJson.value("id", "");
            modInfo.version = modJson.value("version", "0.0.0");
            modInfo.jarFilePath = jarPath;
            modInfo.isNestedJar = isNestedJar;

            if (modInfo.modId.empty())
                return;

            if (modJson.contains("provides") && modJson["provides"].is_array())
            {
                for (const auto& alias : modJson["provides"])
                {
                    if (alias.is_string())
                        modInfo.providedIds.push_back(alias.get<std::string>());
                }
            }

            if (modJson.contains("depends") && modJson["depends"].is_object())
            {
                for (const auto& [depId, depRange] : modJson["depends"].items())
                {
                    if (depId == "java")
                        continue;

                    std::string range = extractFabricRange(depRange);
                    if (!range.empty())
                        modInfo.dependencies[depId] = std::move(range);
                }
            }

            auto parseConflictObject = [&](const char* key)
            {
                if (modJson.contains(key) && modJson[key].is_object())
                {
                    for (const auto& [conflictId, conflictRange] : modJson[key].items())
                    {
                        std::string range = extractFabricRange(conflictRange);
                        if (!range.empty())
                            modInfo.conflicts[conflictId] = std::move(range);
                    }
                }
            };

            parseConflictObject("breaks");
            parseConflictObject("conflicts");

            outMods.push_back(std::move(modInfo));
        }
        catch (const std::exception& error)
        {
            Console::debug(TAG, "Skipping unreadable fabric.mod.json in %s: %s",
                           jarPath.filename().string().c_str(), error.what());
        }
    }

    std::vector<ScannedModInfo> ModCompatChecker::scanModsDirectory(
        const std::filesystem::path& modsDirectory)
    {
        std::vector<ScannedModInfo> scannedMods;
        if (!std::filesystem::exists(modsDirectory))
            return scannedMods;

        std::filesystem::path tempJijDir = StorageHandler::getCachePath() / "jij_scan_tmp";
        std::error_code errorCode;
        std::filesystem::remove_all(tempJijDir, errorCode);
        std::filesystem::create_directories(tempJijDir, errorCode);

        for (const auto& entry : std::filesystem::directory_iterator(modsDirectory, errorCode))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".jar")
                continue;

            std::string topLevelJson = readFileFromJar(entry.path(), "fabric.mod.json");
            parseFabricModJson(topLevelJson, entry.path(), false, scannedMods);

            std::filesystem::path modTempDir = tempJijDir / entry.path().stem();
            std::filesystem::create_directories(modTempDir, errorCode);

#ifdef _WIN32
            std::string extractCmd = "tar -xf \"" + entry.path().string() + "\" -C \"" + modTempDir.string() + "\" \"META-INF/jars\" 2>nul";
#else
            std::string extractCmd = "unzip -qq -o \"" + entry.path().string() + "\" \"META-INF/jars/*.jar\" -d \"" + modTempDir.string() + "\" 2>/dev/null";
#endif
            [[maybe_unused]] int extractRc = std::system(extractCmd.c_str());

            std::filesystem::path nestedJarsDir = modTempDir / "META-INF" / "jars";
            if (std::filesystem::exists(nestedJarsDir))
            {
                for (const auto& nestedEntry : std::filesystem::directory_iterator(nestedJarsDir, errorCode))
                {
                    if (!nestedEntry.is_regular_file() || nestedEntry.path().extension() != ".jar")
                        continue;

                    std::string nestedJson = readFileFromJar(nestedEntry.path(), "fabric.mod.json");
                    parseFabricModJson(nestedJson, entry.path(), true, scannedMods);
                }
            }
        }

        std::filesystem::remove_all(tempJijDir, errorCode);
        return scannedMods;
    }

    bool ModCompatChecker::disableModFile(const std::filesystem::path& jarFilePath)
    {
        std::filesystem::path disabledPath = jarFilePath;
        disabledPath += ".disabled";

        std::error_code errorCode;
        std::filesystem::rename(jarFilePath, disabledPath, errorCode);
        if (errorCode)
        {
            Console::error(TAG, "Failed to disable %s: %s",
                           jarFilePath.filename().string().c_str(), errorCode.message().c_str());
            return false;
        }
        return true;
    }

    bool ModCompatChecker::verifyAndResolveInstanceMods(
        const InstanceConfig& instance,
        const ModCompatPromptCallback& promptCallback)
    {
        std::filesystem::path modsDirectory = instance.gameDirectory / "mods";
        Console::step("Scanning mods (including nested Jar-in-Jar) in '%s'...", instance.name.c_str());

        auto scannedMods = scanModsDirectory(modsDirectory);
        if (scannedMods.empty())
        {
            Console::info(TAG, "No Fabric mod metadata found in mods/ (skipping deep mod check)");
            return true;
        }

        std::vector<PackageDescriptor> packages;
        std::unordered_set<std::string> registeredIds;

        auto registerPackage = [&](PackageDescriptor pkg)
        {
            if (registeredIds.insert(pkg.id).second)
                packages.push_back(std::move(pkg));
        };

        registerPackage({"minecraft", instance.minecraftVersion, {}, {}});

        std::string loaderVer = (instance.loaderVersion == "latest") ? "0.16.0" : instance.loaderVersion;
        if (instance.loaderType == ModLoaderType::FABRIC)
        {
            registerPackage({"fabricloader", loaderVer, {}, {}});
            registerPackage({"fabric-loader", loaderVer, {}, {}});
        }
        else if (instance.loaderType == ModLoaderType::QUILT)
        {
            registerPackage({"quilt_loader", loaderVer, {}, {}});
        }

        std::unordered_map<std::string, std::filesystem::path> modIdToJarPath;

        for (const auto& mod : scannedMods)
        {
            if (!modIdToJarPath.count(mod.modId))
                modIdToJarPath[mod.modId] = mod.jarFilePath;

            if (!mod.isNestedJar)
                registerPackage({mod.modId, mod.version, mod.dependencies, mod.conflicts});
            else
                registerPackage({mod.modId, mod.version, {}, {}});

            for (const auto& alias : mod.providedIds)
                registerPackage({alias, mod.version, {}, {}});
        }

        CompatibilityReport report = CompatibilityResolver::resolvePackages(packages);
        if (report.isCompatible)
        {
            Console::success("All %zu scanned mod entries passed compatibility checks!", scannedMods.size());
            return true;
        }

        std::unordered_map<std::string, std::vector<std::string>> issuesByMod;
        for (const auto& err : report.errors)
        {
            std::size_t spacePos = err.find(' ');
            std::string modId = (spacePos != std::string::npos) ? err.substr(0, spacePos) : "unknown";
            issuesByMod[modId].push_back(err);
        }

        Console::warn(TAG, "Detected %zu compatibility issue(s) across %zu mod(s):",
                      report.errors.size(), issuesByMod.size());

        bool allResolved = true;
        for (const auto& [modId, issues] : issuesByMod)
        {
            auto jarIt = modIdToJarPath.find(modId);
            std::string jarName = (jarIt != modIdToJarPath.end())
                ? jarIt->second.filename().string()
                : "unknown.jar";

            Console::plain("");
            Console::plain("  \033[1;33m%s\033[0m (%s):", modId.c_str(), jarName.c_str());
            for (const auto& issue : issues)
                Console::plain("    ! %s", issue.c_str());

            if (isBuiltinEnvironmentId(modId) || jarIt == modIdToJarPath.end())
            {
                allResolved = false;
                continue;
            }

            ModCompatAction action = ModCompatAction::Keep;
            if (promptCallback)
            {
                action = promptCallback(modId, jarName, issues);
            }
            else
            {
                std::cout << "  \033[1;34m::\033[0m Action for '" << modId << "': [d]isable / [K]eep / [q]uit? ";
                std::string choice;
                std::getline(std::cin, choice);
                if (!choice.empty() && (choice[0] == 'q' || choice[0] == 'Q'))
                    action = ModCompatAction::Abort;
                else if (!choice.empty() && (choice[0] == 'd' || choice[0] == 'D'))
                    action = ModCompatAction::Disable;
            }

            if (action == ModCompatAction::Abort)
            {
                allResolved = false;
                Console::info(TAG, "Stopped compatibility resolution.");
                break;
            }
            if (action == ModCompatAction::Disable)
            {
                if (disableModFile(jarIt->second))
                    Console::success("Disabled %s", jarName.c_str());
                else
                    allResolved = false;
            }
            else
            {
                allResolved = false;
                Console::info(TAG, "Kept %s enabled.", jarName.c_str());
            }
        }

        return allResolved;
    }
}
