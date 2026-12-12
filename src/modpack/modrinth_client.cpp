#include "modrinth_client.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <cctype>
#include <filesystem>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr const char* TAG = "ModrinthClient";
    constexpr const char* MODRINTH_API_BASE = "https://api.modrinth.com/v2";
}

namespace irmh
{
    ModrinthClient::ModrinthClient(DownloadHandler& downloadHandler)
        : _downloadHandler(downloadHandler)
    {
    }

    std::string ModrinthClient::urlEncode(const std::string& value)
    {
        std::ostringstream escaped;
        escaped.fill('0');
        escaped << std::hex;

        for (unsigned char ch : value)
        {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~')
                escaped << ch;
            else
                escaped << std::uppercase << '%' << std::setw(2) << static_cast<int>(ch) << std::nouppercase;
        }
        return escaped.str();
    }

    std::vector<ModrinthSearchHit> ModrinthClient::searchProjects(
        const std::string& query,
        const std::string& projectTypeFilter,
        std::size_t limit)
    {
        std::string url = std::string(MODRINTH_API_BASE) + "/search?query=" + urlEncode(query) +
                          "&limit=" + std::to_string(limit);

        if (!projectTypeFilter.empty())
            url += "&facets=" + urlEncode("[[\"project_type:" + projectTypeFilter + "\"]]");

        auto cacheFile = StorageHandler::getCachePath() / "modrinth_last_search.json";
        auto jsonResult = _downloadHandler.fetchJson(url, cacheFile, true);

        std::vector<ModrinthSearchHit> results;
        if (!jsonResult.has_value() || !jsonResult->contains("hits") || !(*jsonResult)["hits"].is_array())
            return results;

        for (const auto& hit : (*jsonResult)["hits"])
        {
            ModrinthSearchHit item;
            item.projectId = hit.value("project_id", "");
            item.slug = hit.value("slug", "");
            item.title = hit.value("title", "");
            item.description = hit.value("description", "");
            item.projectType = hit.value("project_type", "mod");
            item.author = hit.value("author", "unknown");
            item.downloads = hit.value("downloads", std::uint64_t{0});
            results.push_back(std::move(item));
        }

        return results;
    }

    bool ModrinthClient::installModIntoInstance(
        const ModrinthSearchHit& project,
        const InstanceConfig& instance)
    {
        struct PendingMod
        {
            std::string projectId;
            std::string versionId;
            bool isRoot = false;
        };

        struct SelectedEntry
        {
            std::string versionId;
            std::string versionNumber;
            std::string fileName;
            std::string downloadUrl;
            bool isPinned = false;
            bool isRoot = false;
        };

        const std::string loaderName = ModLoaderHandler::loaderTypeToString(instance.loaderType);
        const std::string mcVersion = instance.minecraftVersion;
        const auto modsDirectory = instance.gameDirectory / "mods";

        std::error_code fsError;
        std::filesystem::create_directories(modsDirectory, fsError);
        if (fsError)
        {
            Console::error(TAG, "Could not create mods directory: %s", fsError.message().c_str());
            return false;
        }

        auto fetchVersionById = [&](const std::string& versionId) -> std::optional<nlohmann::json>
        {
            if (versionId.empty())
                return std::nullopt;
            std::string url = std::string(MODRINTH_API_BASE) + "/version/" + versionId;
            auto cacheFile = StorageHandler::getCachePath() / ("modrinth_version_" + versionId + ".json");
            return _downloadHandler.fetchJson(url, cacheFile, true);
        };

        auto fetchProjectVersions = [&](const std::string& projectId) -> std::optional<nlohmann::json>
        {
            std::string url = std::string(MODRINTH_API_BASE) + "/project/" + projectId +
                              "/version?include_changelog=false&game_versions=" + urlEncode("[\"" + mcVersion + "\"]");
            if (instance.loaderType != ModLoaderType::VANILLA)
                url += "&loaders=" + urlEncode("[\"" + loaderName + "\"]");

            auto cacheFile = StorageHandler::getCachePath() / ("modrinth_ver_" + projectId + ".json");
            return _downloadHandler.fetchJson(url, cacheFile, true);
        };

        auto supportsInstance = [&](const nlohmann::json& version) -> bool
        {
            if (!version.contains("game_versions") || !version["game_versions"].is_array())
                return false;

            bool supportsMc = false;
            for (const auto& gv : version["game_versions"])
            {
                if (gv.is_string() && gv.get<std::string>() == mcVersion)
                {
                    supportsMc = true;
                    break;
                }
            }
            if (!supportsMc)
                return false;
            if (instance.loaderType == ModLoaderType::VANILLA)
                return true;

            if (!version.contains("loaders") || !version["loaders"].is_array())
                return false;
            for (const auto& l : version["loaders"])
            {
                if (l.is_string() && l.get<std::string>() == loaderName)
                    return true;
            }
            return false;
        };

        auto getPrimaryFile = [](const nlohmann::json& version) -> std::optional<nlohmann::json>
        {
            if (!version.contains("files") || !version["files"].is_array() || version["files"].empty())
                return std::nullopt;
            for (const auto& file : version["files"])
            {
                if (file.value("primary", false))
                    return std::make_optional<nlohmann::json>(file);
            }
            return std::make_optional<nlohmann::json>(version["files"][0]);
        };

        std::queue<PendingMod> pending;
        pending.push({project.projectId, "", true});

        std::unordered_map<std::string, SelectedEntry> selected;

        while (!pending.empty())
        {
            PendingMod item = std::move(pending.front());
            pending.pop();

            if (item.projectId.empty() && item.versionId.empty())
                continue;

            std::optional<nlohmann::json> pinnedVersion;
            if (!item.versionId.empty())
            {
                pinnedVersion = fetchVersionById(item.versionId);
                if (!pinnedVersion || !pinnedVersion->is_object())
                {
                    Console::error(TAG, "Could not retrieve required Modrinth version %s", item.versionId.c_str());
                    return false;
                }
                if (item.projectId.empty())
                    item.projectId = pinnedVersion->value("project_id", "");
                if (item.projectId.empty())
                {
                    Console::error(TAG, "Version %s has no owning project ID", item.versionId.c_str());
                    return false;
                }
            }

            if (auto it = selected.find(item.projectId); it != selected.end())
            {
                if (item.versionId.empty() || it->second.versionId == item.versionId)
                    continue;
                if (it->second.isPinned)
                {
                    Console::error(TAG, "Conflicting pinned versions for project %s: %s vs %s",
                                   item.projectId.c_str(), it->second.versionId.c_str(), item.versionId.c_str());
                    return false;
                }
            }

            nlohmann::json chosenVersion;
            if (pinnedVersion)
            {
                chosenVersion = *pinnedVersion;
            }
            else
            {
                auto versions = fetchProjectVersions(item.projectId);
                if (!versions || !versions->is_array() || versions->empty())
                {
                    Console::error(TAG, "No compatible version found for %s (MC %s, %s)",
                                   item.projectId.c_str(), mcVersion.c_str(), loaderName.c_str());
                    return false;
                }

                bool found = false;
                for (const auto& candidate : *versions)
                {
                    if (supportsInstance(candidate))
                    {
                        chosenVersion = candidate;
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    Console::error(TAG, "No compatible version found for project %s", item.projectId.c_str());
                    return false;
                }
            }

            if (!supportsInstance(chosenVersion))
            {
                Console::error(TAG, "Required version %s of %s does not support MC %s / %s",
                               item.versionId.c_str(), item.projectId.c_str(), mcVersion.c_str(), loaderName.c_str());
                return false;
            }

            auto primaryFile = getPrimaryFile(chosenVersion);
            if (!primaryFile)
            {
                Console::error(TAG, "Version %s has no downloadable file", chosenVersion.value("id", "").c_str());
                return false;
            }

            SelectedEntry entry;
            entry.versionId = chosenVersion.value("id", "");
            entry.versionNumber = chosenVersion.value("version_number", "unknown");
            entry.fileName = primaryFile->value("filename", "");
            entry.downloadUrl = primaryFile->value("url", "");
            entry.isPinned = !item.versionId.empty();
            entry.isRoot = item.isRoot;

            if (entry.versionId.empty() || entry.downloadUrl.empty() || entry.fileName.empty())
            {
                Console::error(TAG, "Invalid file metadata for project %s", item.projectId.c_str());
                return false;
            }

            selected[item.projectId] = entry;

            if (chosenVersion.contains("dependencies") && chosenVersion["dependencies"].is_array())
            {
                for (const auto& dep : chosenVersion["dependencies"])
                {
                    if (dep.value("dependency_type", "") != "required")
                        continue;

                    std::string depProj = dep.contains("project_id") && dep["project_id"].is_string()
                        ? dep["project_id"].get<std::string>() : "";
                    std::string depVer = dep.contains("version_id") && dep["version_id"].is_string()
                        ? dep["version_id"].get<std::string>() : "";

                    if (!depProj.empty() || !depVer.empty())
                        pending.push({depProj, depVer, false});
                }
            }
        }

        std::vector<DownloadRequest> downloads;
        for (const auto& [projId, entry] : selected)
        {
            auto destination = modsDirectory / entry.fileName;
            auto disabledPath = destination;
            disabledPath += ".disabled";

            std::error_code ec;
            bool exists = std::filesystem::exists(destination, ec) && !ec &&
                          std::filesystem::file_size(destination, ec) > 0;
            bool disabledExists = std::filesystem::exists(disabledPath, ec) && !ec &&
                                  std::filesystem::file_size(disabledPath, ec) > 0;

            if (!exists && disabledExists)
            {
                std::filesystem::rename(disabledPath, destination, ec);
                if (!ec)
                {
                    Console::info(TAG, "Re-enabled previously disabled %s: %s",
                                  entry.isRoot ? "mod" : "required dependency",
                                  entry.fileName.c_str());
                    continue;
                }
            }

            if (entry.isRoot || !exists)
            {
                if (disabledExists)
                    std::filesystem::remove(disabledPath, ec);

                downloads.push_back({entry.downloadUrl, destination, entry.isRoot});
                Console::info(TAG, "%s: %s (%s)",
                              entry.isRoot ? "Installing root mod" : "Installing required dependency",
                              entry.fileName.c_str(), entry.versionNumber.c_str());
            }
            else
            {
                Console::info(TAG, "Required dependency already present: %s", entry.fileName.c_str());
            }
        }

        if (downloads.empty())
        {
            Console::success("All required files for '%s' are already present.", project.title.c_str());
            return true;
        }

        Console::step("Installing %zu mod file(s), including required dependencies...", downloads.size());
        bool ok = _downloadHandler.downloadBatchAndWait(downloads, "Modrinth:" + project.slug);
        if (ok)
        {
            Console::success("Installed '%s' and its required dependencies into instance #%u (%s)",
                             project.title.c_str(), instance.id, instance.name.c_str());
        }
        return ok;
    }

    std::optional<std::filesystem::path> ModrinthClient::downloadModpackFile(const ModrinthSearchHit& project)
    {
        std::string url = std::string(MODRINTH_API_BASE) + "/project/" + project.projectId +
                          "/version?include_changelog=false";

        auto cacheFile = StorageHandler::getCachePath() / ("modrinth_pack_" + project.projectId + ".json");
        auto versionsJson = _downloadHandler.fetchJson(url, cacheFile, true);

        if (!versionsJson.has_value() || !versionsJson->is_array() || versionsJson->empty())
            return std::nullopt;

        const auto& latest = (*versionsJson)[0];
        if (!latest.contains("files") || !latest["files"].is_array() || latest["files"].empty())
            return std::nullopt;

        std::string downloadUrl = latest["files"][0].value("url", "");
        std::string fileName = latest["files"][0].value("filename", project.slug + ".mrpack");
        if (downloadUrl.empty())
            return std::nullopt;

        std::filesystem::path destination = StorageHandler::getCachePath() / fileName;
        Console::step("Downloading modpack %s...", fileName.c_str());

        if (!_downloadHandler.downloadBatchAndWait({{downloadUrl, destination, true}}, "Modpack:" + project.slug))
            return std::nullopt;

        return destination;
    }
}
