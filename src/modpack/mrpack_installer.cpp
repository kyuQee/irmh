#include "mrpack_installer.h"
#include "mod_compat_checker.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"
#include "version/version_compat.h"

#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr const char* TAG = "MrpackInstaller";
}

namespace irmh
{
    MrpackInstaller::MrpackInstaller(DownloadHandler& downloadHandler, InstanceManager& instanceManager)
        : _downloadHandler(downloadHandler),
          _instanceManager(instanceManager)
    {
    }

    bool MrpackInstaller::extractZipArchive(
        const std::filesystem::path& archivePath,
        const std::filesystem::path& destinationDirectory)
    {
        std::error_code errorCode;
        std::filesystem::remove_all(destinationDirectory, errorCode);
        std::filesystem::create_directories(destinationDirectory, errorCode);

#ifdef _WIN32
        std::string command = "tar -xf \"" + archivePath.string() + "\" -C \"" + destinationDirectory.string() + "\"";
#else
        std::string command = "unzip -qq -o \"" + archivePath.string() + "\" -d \"" + destinationDirectory.string() + "\"";
#endif
        Console::debug(TAG, "Extracting archive with: %s", command.c_str());
        int exitCode = std::system(command.c_str());
        return exitCode == 0;
    }

    void MrpackInstaller::copyOverridesDirectory(
        const std::filesystem::path& sourceDirectory,
        const std::filesystem::path& gameDirectory)
    {
        if (!std::filesystem::exists(sourceDirectory))
            return;

        std::error_code errorCode;
        std::filesystem::copy(
            sourceDirectory,
            gameDirectory,
            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
            errorCode
        );

        if (errorCode)
            Console::warn(TAG, "Failed copying overrides from %s: %s", sourceDirectory.string().c_str(), errorCode.message().c_str());
        else
            Console::debug(TAG, "Copied overrides from %s", sourceDirectory.string().c_str());
    }

    std::optional<std::uint32_t> MrpackInstaller::installFromFile(
        const std::filesystem::path& mrpackFilePath,
        const GlobalLauncherSettings& globalSettings,
        const std::string& customInstanceName,
        const ModCompatPromptCallback& compatPromptCallback)
    {
        if (!std::filesystem::exists(mrpackFilePath))
        {
            Console::error(TAG, "Modpack file not found: %s", mrpackFilePath.string().c_str());
            return std::nullopt;
        }

        Console::section("Importing Modrinth modpack: %s", mrpackFilePath.filename().string().c_str());

        std::filesystem::path extractDir =
            StorageHandler::getCachePath() / "mrpack_extract" / mrpackFilePath.stem();

        Console::step("Extracting archive...");
        if (!extractZipArchive(mrpackFilePath, extractDir))
        {
            Console::error(TAG, "Failed to extract .mrpack archive (ensure 'unzip' is installed)");
            return std::nullopt;
        }

        std::filesystem::path indexPath = extractDir / "modrinth.index.json";
        if (!std::filesystem::exists(indexPath))
        {
            Console::error(TAG, "Invalid .mrpack: missing modrinth.index.json");
            return std::nullopt;
        }

        nlohmann::json indexJson;
        try
        {
            std::ifstream indexFile(indexPath);
            indexFile >> indexJson;
        }
        catch (const std::exception& error)
        {
            Console::error(TAG, "Failed to parse modrinth.index.json: %s", error.what());
            return std::nullopt;
        }

        if (indexJson.value("formatVersion", 0) != 1 || indexJson.value("game", "") != "minecraft")
        {
            Console::error(TAG, "Unsupported modpack format or game");
            return std::nullopt;
        }

        std::string packName = customInstanceName.empty()
            ? indexJson.value("name", mrpackFilePath.stem().string())
            : customInstanceName;

        // Build package descriptors for CompatibilityResolver
        std::vector<PackageDescriptor> packPackages;
        std::string minecraftVersion;
        ModLoaderType loaderType = ModLoaderType::VANILLA;
        std::string loaderVersion = "latest";
        int detectedLoaderCount = 0;

        if (indexJson.contains("dependencies") && indexJson["dependencies"].is_object())
        {
            const auto& deps = indexJson["dependencies"];
            if (deps.contains("minecraft"))
            {
                minecraftVersion = deps["minecraft"].get<std::string>();
                packPackages.push_back({"minecraft", minecraftVersion, {}, {}});
            }

            if (deps.contains("fabric-loader"))
            {
                loaderType = ModLoaderType::FABRIC;
                loaderVersion = deps["fabric-loader"].get<std::string>();
                ++detectedLoaderCount;
                packPackages.push_back({
                    "fabric-loader", loaderVersion,
                    {{"minecraft", ">=1.14"}},
                    {{"quilt-loader", "*"}, {"forge", "*"}}
                });
            }
            if (deps.contains("quilt-loader"))
            {
                loaderType = ModLoaderType::QUILT;
                loaderVersion = deps["quilt-loader"].get<std::string>();
                ++detectedLoaderCount;
                packPackages.push_back({
                    "quilt-loader", loaderVersion,
                    {{"minecraft", ">=1.14"}},
                    {{"fabric-loader", "*"}, {"forge", "*"}}
                });
            }
            if (deps.contains("forge"))
            {
                loaderType = ModLoaderType::FORGE;
                loaderVersion = deps["forge"].get<std::string>();
                ++detectedLoaderCount;
                packPackages.push_back({
                    "forge", loaderVersion,
                    {{"minecraft", ">=1.12"}},
                    {{"fabric-loader", "*"}, {"quilt-loader", "*"}}
                });
            }
        }

        if (minecraftVersion.empty())
        {
            Console::error(TAG, "Modpack does not specify a Minecraft version");
            return std::nullopt;
        }

        // Validate files & detect duplicate/conflicting target paths
        std::vector<DownloadRequest> modDownloads;
        std::unordered_set<std::string> seenRelativePaths;

        if (indexJson.contains("files") && indexJson["files"].is_array())
        {
            for (const auto& fileEntry : indexJson["files"])
            {
                // Skip server-only mods
                if (fileEntry.contains("env") && fileEntry["env"].is_object())
                {
                    if (fileEntry["env"].value("client", "required") == "unsupported")
                        continue;
                }

                std::string relativePath = fileEntry.value("path", "");
                if (relativePath.empty() || relativePath.find("..") != std::string::npos)
                {
                    Console::warn(TAG, "Skipping unsafe path in modpack: %s", relativePath.c_str());
                    continue;
                }

                if (!seenRelativePaths.insert(relativePath).second)
                {
                    // Register duplicate to be caught by CompatibilityResolver
                    packPackages.push_back({"file:" + relativePath, "1.0.0", {}, {}});
                    packPackages.push_back({"file:" + relativePath, "1.0.0", {}, {}});
                    continue;
                }

                packPackages.push_back({"file:" + relativePath, "1.0.0", {{"minecraft", "=" + minecraftVersion}}, {}});
            }
        }

        Console::step("Checking version compatibility and conflicts...");
        CompatibilityReport report = CompatibilityResolver::resolvePackages(packPackages);
        if (!report.isCompatible)
        {
            Console::error(TAG, "Compatibility check failed for '%s':", packName.c_str());
            for (const auto& err : report.errors)
                Console::plain("    - %s", err.c_str());
            return std::nullopt;
        }

        if (detectedLoaderCount > 1)
        {
            Console::error(TAG, "Modpack declares multiple conflicting mod loaders");
            return std::nullopt;
        }

        Console::success("Compatibility check passed (%zu packages verified)", packPackages.size());

        std::uint32_t instanceId = _instanceManager.createInstance(
            packName,
            minecraftVersion,
            loaderType,
            loaderVersion,
            globalSettings.defaultPlayerName,
            globalSettings.defaultMaxMemoryMb
        );

        if (instanceId == 0)
            return std::nullopt;

        auto instance = _instanceManager.getInstanceById(instanceId);
        if (!instance.has_value())
            return std::nullopt;

        // Build download requests now that we have the instance gameDirectory
        if (indexJson.contains("files") && indexJson["files"].is_array())
        {
            for (const auto& fileEntry : indexJson["files"])
            {
                if (fileEntry.contains("env") && fileEntry["env"].is_object() &&
                    fileEntry["env"].value("client", "required") == "unsupported")
                {
                    continue;
                }

                std::string relativePath = fileEntry.value("path", "");
                if (relativePath.empty() || relativePath.find("..") != std::string::npos)
                    continue;

                if (!fileEntry.contains("downloads") || !fileEntry["downloads"].is_array() || fileEntry["downloads"].empty())
                    continue;

                std::string downloadUrl = fileEntry["downloads"][0].get<std::string>();
                modDownloads.push_back({downloadUrl, instance->gameDirectory / relativePath, false});
            }
        }

        Console::step("Downloading %zu modpack files...", modDownloads.size());
        if (!_downloadHandler.downloadBatchAndWait(modDownloads, "Modpack:" + packName))
        {
            Console::error(TAG, "Some modpack files failed to download");
            return std::nullopt;
        }

        Console::step("Applying modpack overrides...");
        copyOverridesDirectory(extractDir / "overrides", instance->gameDirectory);
        copyOverridesDirectory(extractDir / "client-overrides", instance->gameDirectory);

        std::error_code cleanupError;
        std::filesystem::remove_all(extractDir, cleanupError);

        ModCompatChecker::verifyAndResolveInstanceMods(*instance, compatPromptCallback);

        Console::success("Imported modpack '%s' as instance #%u", packName.c_str(), instanceId);
        return instanceId;
    }
}
