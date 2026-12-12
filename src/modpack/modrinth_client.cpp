#include "modrinth_client.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <cctype>
#include <iomanip>
#include <sstream>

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
            {
                escaped << ch;
            }
            else
            {
                escaped << std::uppercase << '%' << std::setw(2) << static_cast<int>(ch) << std::nouppercase;
            }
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
        {
            std::string facets = "[[\"project_type:" + projectTypeFilter + "\"]]";
            url += "&facets=" + urlEncode(facets);
        }

        auto cacheFile = StorageHandler::getCachePath() / "modrinth_last_search.json";
        auto jsonResult = _downloadHandler.fetchJson(url, cacheFile, true);

        std::vector<ModrinthSearchHit> results;
        if (!jsonResult.has_value() || !jsonResult->contains("hits"))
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
            item.downloads = hit.value("downloads", 0ULL);
            results.push_back(std::move(item));
        }

        return results;
    }

    bool ModrinthClient::installModIntoInstance(
        const ModrinthSearchHit& project,
        const InstanceConfig& instance)
    {
        std::string loaderName = ModLoaderHandler::loaderTypeToString(instance.loaderType);
        std::string url = std::string(MODRINTH_API_BASE) + "/project/" + project.projectId +
                          "/version?include_changelog=false&game_versions=" +
                          urlEncode("[\"" + instance.minecraftVersion + "\"]");

        if (instance.loaderType != ModLoaderType::VANILLA)
            url += "&loaders=" + urlEncode("[\"" + loaderName + "\"]");

        auto cacheFile = StorageHandler::getCachePath() / ("modrinth_ver_" + project.projectId + ".json");
        auto versionsJson = _downloadHandler.fetchJson(url, cacheFile, true);

        if (!versionsJson.has_value() || !versionsJson->is_array() || versionsJson->empty())
        {
            Console::error(TAG, "No compatible version of '%s' found for MC %s (%s)",
                           project.title.c_str(), instance.minecraftVersion.c_str(), loaderName.c_str());
            return false;
        }

        const auto& latestVersion = (*versionsJson)[0];
        if (!latestVersion.contains("files") || !latestVersion["files"].is_array() || latestVersion["files"].empty())
            return false;

        std::string downloadUrl;
        std::string fileName;

        for (const auto& file : latestVersion["files"])
        {
            if (file.value("primary", false) || downloadUrl.empty())
            {
                downloadUrl = file.value("url", "");
                fileName = file.value("filename", "");
                if (file.value("primary", false))
                    break;
            }
        }

        if (downloadUrl.empty() || fileName.empty())
            return false;

        std::filesystem::path destination = instance.gameDirectory / "mods" / fileName;
        Console::step("Downloading %s...", fileName.c_str());

        bool ok = _downloadHandler.downloadBatchAndWait({{downloadUrl, destination, true}}, "Modrinth:" + project.slug);
        if (ok)
            Console::success("Installed '%s' into instance #%u (%s)", project.title.c_str(), instance.id, instance.name.c_str());

        return ok;
    }

    std::optional<std::filesystem::path> ModrinthClient::downloadModpackFile(const ModrinthSearchHit& project)
    {
        std::string url = std::string(MODRINTH_API_BASE) + "/project/" + project.projectId + "/version?include_changelog=false";
        auto cacheFile = StorageHandler::getCachePath() / ("modrinth_pack_" + project.projectId + ".json");
        auto versionsJson = _downloadHandler.fetchJson(url, cacheFile, true);

        if (!versionsJson.has_value() || !versionsJson->is_array() || versionsJson->empty())
            return std::nullopt;

        const auto& latest = (*versionsJson)[0];
        if (!latest.contains("files") || latest["files"].empty())
            return std::nullopt;

        std::string downloadUrl = latest["files"][0].value("url", "");
        std::string fileName = latest["files"][0].value("filename", project.slug + ".mrpack");
        std::filesystem::path destination = StorageHandler::getCachePath() / fileName;

        Console::step("Downloading modpack %s...", fileName.c_str());
        if (!_downloadHandler.downloadBatchAndWait({{downloadUrl, destination, true}}, "Modpack:" + project.slug))
            return std::nullopt;

        return destination;
    }
}
