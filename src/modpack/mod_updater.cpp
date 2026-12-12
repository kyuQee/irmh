#include "mod_updater.h"

#include "cli/cli_handler.h"
#include "minecraft/mod_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr const char* TAG = "ModUpdater";
    constexpr const char* USER_AGENT = "irmh-launcher/1.0 (github.com/irmh)";
    constexpr const char* MODRINTH_API = "https://api.modrinth.com/v2";

    class Sha1
    {
    public:
        void update(const std::uint8_t* data, std::size_t length)
        {
            for (std::size_t i = 0; i < length; ++i)
            {
                _buffer[_bufferLen++] = data[i];
                _totalBits += 8;
                if (_bufferLen == 64)
                {
                    processBlock(_buffer.data());
                    _bufferLen = 0;
                }
            }
        }

        std::string finalHex()
        {
            _buffer[_bufferLen++] = 0x80;
            if (_bufferLen > 56)
            {
                while (_bufferLen < 64)
                    _buffer[_bufferLen++] = 0x00;
                processBlock(_buffer.data());
                _bufferLen = 0;
            }
            while (_bufferLen < 56)
                _buffer[_bufferLen++] = 0x00;

            for (int i = 7; i >= 0; --i)
                _buffer[_bufferLen++] = static_cast<std::uint8_t>((_totalBits >> (i * 8)) & 0xFF);
            processBlock(_buffer.data());

            std::ostringstream oss;
            oss << std::hex << std::setfill('0');
            for (std::uint32_t h : _state)
                oss << std::setw(8) << h;
            return oss.str();
        }

    private:
        static std::uint32_t rol(std::uint32_t value, std::uint32_t bits)
        {
            return (value << bits) | (value >> (32 - bits));
        }

        void processBlock(const std::uint8_t* block)
        {
            std::uint32_t w[80]{};
            for (int i = 0; i < 16; ++i)
            {
                w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       (static_cast<std::uint32_t>(block[i * 4 + 3]));
            }
            for (int i = 16; i < 80; ++i)
                w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

            std::uint32_t a = _state[0], b = _state[1], c = _state[2], d = _state[3], e = _state[4];
            for (int i = 0; i < 80; ++i)
            {
                std::uint32_t f = 0, k = 0;
                if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999; }
                else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1; }
                else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
                else             { f = b ^ c ^ d;            k = 0xCA62C1D6; }

                std::uint32_t temp = rol(a, 5) + f + e + k + w[i];
                e = d; d = c; c = rol(b, 30); b = a; a = temp;
            }

            _state[0] += a; _state[1] += b; _state[2] += c; _state[3] += d; _state[4] += e;
        }

        std::array<std::uint32_t, 5> _state = {
            0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0
        };
        std::array<std::uint8_t, 64> _buffer{};
        std::size_t _bufferLen = 0;
        std::uint64_t _totalBits = 0;
    };

    std::string computeFileSha1(const std::filesystem::path& filePath)
    {
        std::ifstream file(filePath, std::ios::binary);
        if (!file.is_open())
            return "";

        Sha1 sha1;
        std::uint8_t chunk[16384];
        while (file.read(reinterpret_cast<char*>(chunk), sizeof(chunk)) || file.gcount() > 0)
            sha1.update(chunk, static_cast<std::size_t>(file.gcount()));
        return sha1.finalHex();
    }

    std::size_t curlWriteCallback(void* contents, std::size_t size, std::size_t nmemb, void* userPtr)
    {
        std::size_t bytes = size * nmemb;
        static_cast<std::string*>(userPtr)->append(static_cast<char*>(contents), bytes);
        return bytes;
    }

    std::string urlEncode(const std::string& raw)
    {
        std::ostringstream encoded;
        encoded << std::hex << std::uppercase;
        for (unsigned char ch : raw)
        {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~')
                encoded << ch;
            else
                encoded << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(ch);
        }
        return encoded.str();
    }

    std::optional<std::string> httpGet(const std::string& url)
    {
        CURL* curl = curl_easy_init();
        if (!curl)
            return std::nullopt;

        std::string response;
        long status = 0;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK || status < 200 || status >= 300)
            return std::nullopt;
        return response;
    }

    std::optional<std::string> httpPostJson(const std::string& url, const std::string& jsonBody)
    {
        CURL* curl = curl_easy_init();
        if (!curl)
            return std::nullopt;

        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, "Accept: application/json");

        std::string response;
        long status = 0;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jsonBody.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(jsonBody.size()));
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 25L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK || status < 200 || status >= 300)
            return std::nullopt;
        return response;
    }

    struct VersionDependency
    {
        std::string projectId;
        std::string versionId;
        std::string dependencyType;
    };

    struct CandidateVersion
    {
        std::string versionId;
        std::string versionNumber;
        std::string fileName;
        std::string downloadUrl;
        std::string sha1;
        std::vector<VersionDependency> dependencies;
    };

    struct ModGraphNode
    {
        std::string projectId;
        std::string displayName;
        bool isNewDependency = false;
        std::string currentVersionId;
        std::string currentVersionNumber;
        std::string currentSha1;
        std::filesystem::path currentJarPath;
        std::vector<std::filesystem::path> duplicateJarPaths;
        std::vector<CandidateVersion> candidates;
    };

    struct SolveResult
    {
        bool solved = false;
        std::unordered_map<std::string, std::size_t> chosenIndex;
        std::vector<std::string> conflictReasons;
    };

    std::string resolveProjectIdFromVersion(
        const std::string& versionId,
        std::unordered_map<std::string, std::string>& versionToProjectCache)
    {
        if (versionId.empty())
            return "";

        auto it = versionToProjectCache.find(versionId);
        if (it != versionToProjectCache.end())
            return it->second;

        std::string resolved;
        auto resp = httpGet(std::string(MODRINTH_API) + "/version/" + versionId);
        if (resp.has_value())
        {
            try
            {
                auto json = nlohmann::json::parse(*resp);
                if (json.is_object() && json.contains("project_id") && json["project_id"].is_string())
                    resolved = json["project_id"].get<std::string>();
            }
            catch (...) {}
        }

        versionToProjectCache[versionId] = resolved;
        return resolved;
    }

    void fetchCandidatesForNode(
        ModGraphNode& node,
        const std::string& loadersParam,
        const std::string& gameVerParam,
        bool allowCurrentFallback,
        std::unordered_map<std::string, std::string>& versionToProjectCache)
    {
        std::string url = std::string(MODRINTH_API) + "/project/" + node.projectId +
                          "/version?loaders=" + loadersParam +
                          "&game_versions=" + gameVerParam +
                          "&include_changelog=false";

        auto respOpt = httpGet(url);
        if (respOpt.has_value())
        {
            try
            {
                nlohmann::json versionsJson = nlohmann::json::parse(*respOpt);
                for (const auto& v : versionsJson)
                {
                    if (!v.contains("files") || !v["files"].is_array() || v["files"].empty())
                        continue;

                    const nlohmann::json* primaryFile = &v["files"][0];
                    for (const auto& f : v["files"])
                    {
                        if (f.value("primary", false))
                        {
                            primaryFile = &f;
                            break;
                        }
                    }

                    CandidateVersion cand;
                    cand.versionId = v.value("id", "");
                    cand.versionNumber = v.value("version_number", "");
                    cand.fileName = primaryFile->value("filename", "");
                    cand.downloadUrl = primaryFile->value("url", "");
                    if (primaryFile->contains("hashes") && (*primaryFile)["hashes"].is_object())
                        cand.sha1 = (*primaryFile)["hashes"].value("sha1", "");

                    if (!cand.versionId.empty())
                        versionToProjectCache[cand.versionId] = node.projectId;

                    if (v.contains("dependencies") && v["dependencies"].is_array())
                    {
                        for (const auto& dep : v["dependencies"])
                        {
                            VersionDependency vd;
                            vd.dependencyType = dep.value("dependency_type", "");
                            if (vd.dependencyType != "required" && vd.dependencyType != "incompatible")
                                continue;

                            if (dep.contains("project_id") && dep["project_id"].is_string())
                                vd.projectId = dep["project_id"].get<std::string>();
                            if (dep.contains("version_id") && dep["version_id"].is_string())
                                vd.versionId = dep["version_id"].get<std::string>();

                            if (vd.projectId.empty() && !vd.versionId.empty())
                                vd.projectId = resolveProjectIdFromVersion(vd.versionId, versionToProjectCache);

                            if (!vd.projectId.empty())
                                cand.dependencies.push_back(std::move(vd));
                        }
                    }

                    if (!cand.downloadUrl.empty() && !cand.fileName.empty())
                        node.candidates.push_back(std::move(cand));
                }
            }
            catch (...) {}
        }

        if (node.isNewDependency && !node.candidates.empty())
            node.displayName = std::filesystem::path(node.candidates[0].fileName).stem().string();

        if (allowCurrentFallback && !node.isNewDependency)
        {
            bool hasCurrent = std::any_of(
                node.candidates.begin(), node.candidates.end(),
                [&](const CandidateVersion& c) { return c.versionId == node.currentVersionId; }
            );
            if (!hasCurrent)
            {
                CandidateVersion fallback;
                fallback.versionId = node.currentVersionId;
                fallback.versionNumber = node.currentVersionNumber + " (current)";
                fallback.fileName = node.currentJarPath.filename().string();
                fallback.sha1 = node.currentSha1;
                node.candidates.push_back(std::move(fallback));
            }
        }
    }

    bool candidateHasVersion(const ModGraphNode& node, const std::string& versionId)
    {
        return std::any_of(
            node.candidates.begin(), node.candidates.end(),
            [&](const CandidateVersion& c) { return c.versionId == versionId; }
        );
    }

    bool checkPairwiseConsistency(
        const ModGraphNode& modA,
        const CandidateVersion& verA,
        const std::unordered_set<std::string>& activeProjects,
        const std::unordered_map<std::string, std::size_t>& assigned,
        const std::unordered_map<std::string, ModGraphNode>& nodes,
        std::string* outReason = nullptr)
    {
        for (const auto& dep : verA.dependencies)
        {
            if (dep.projectId.empty())
                continue;

            if (dep.dependencyType == "incompatible")
            {
                if (activeProjects.count(dep.projectId))
                {
                    if (outReason)
                    {
                        auto it = nodes.find(dep.projectId);
                        std::string otherName = (it != nodes.end()) ? it->second.displayName : dep.projectId;
                        *outReason = modA.displayName + " (" + verA.versionNumber + ") is incompatible with " + otherName;
                    }
                    return false;
                }
            }
            else if (dep.dependencyType == "required")
            {
                if (!activeProjects.count(dep.projectId))
                {
                    if (outReason)
                    {
                        auto it = nodes.find(dep.projectId);
                        std::string depName = (it != nodes.end()) ? it->second.displayName : dep.projectId;
                        *outReason = modA.displayName + " (" + verA.versionNumber + ") requires unavailable dependency " + depName;
                    }
                    return false;
                }
                if (!dep.versionId.empty())
                {
                    const auto& depNode = nodes.at(dep.projectId);
                    auto assignedIt = assigned.find(dep.projectId);
                    if (assignedIt != assigned.end())
                    {
                        if (depNode.candidates[assignedIt->second].versionId != dep.versionId)
                        {
                            if (outReason)
                                *outReason = modA.displayName + " requires exact version " + dep.versionId + " of " + depNode.displayName;
                            return false;
                        }
                    }
                    else if (!candidateHasVersion(depNode, dep.versionId))
                    {
                        if (outReason)
                            *outReason = modA.displayName + " requires version " + dep.versionId + " of " + depNode.displayName + " (not available for target MC/loader)";
                        return false;
                    }
                }
            }
        }

        for (const auto& [otherId, otherIdx] : assigned)
        {
            const auto& otherNode = nodes.at(otherId);
            const auto& otherVer = otherNode.candidates[otherIdx];
            for (const auto& dep : otherVer.dependencies)
            {
                if (dep.projectId != modA.projectId)
                    continue;
                if (dep.dependencyType == "incompatible")
                {
                    if (outReason)
                        *outReason = otherNode.displayName + " is incompatible with " + modA.displayName;
                    return false;
                }
                if (dep.dependencyType == "required" && !dep.versionId.empty() && verA.versionId != dep.versionId)
                {
                    if (outReason)
                        *outReason = otherNode.displayName + " requires exact version " + dep.versionId + " of " + modA.displayName;
                    return false;
                }
            }
        }

        return true;
    }

    std::unordered_set<std::string> pruneOrphanNewDependencies(
        const std::unordered_map<std::string, ModGraphNode>& nodes,
        const std::unordered_set<std::string>& subset)
    {
        std::unordered_set<std::string> pruned;
        std::queue<std::string> q;

        for (const auto& projId : subset)
        {
            if (!nodes.at(projId).isNewDependency)
            {
                pruned.insert(projId);
                q.push(projId);
            }
        }

        while (!q.empty())
        {
            std::string curr = q.front();
            q.pop();

            for (const auto& cand : nodes.at(curr).candidates)
            {
                for (const auto& dep : cand.dependencies)
                {
                    if (dep.dependencyType == "required" &&
                        subset.count(dep.projectId) &&
                        !pruned.count(dep.projectId))
                    {
                        pruned.insert(dep.projectId);
                        q.push(dep.projectId);
                    }
                }
            }
        }

        return pruned;
    }

    SolveResult solveVersionGraph(
        const std::unordered_map<std::string, ModGraphNode>& nodes,
        const std::unordered_set<std::string>& activeProjects,
        const std::string& targetMcVersion)
    {
        SolveResult result;

        for (const auto& projId : activeProjects)
        {
            const auto& node = nodes.at(projId);
            if (node.candidates.empty())
            {
                result.conflictReasons.push_back(
                    node.displayName + " has no compatible version for MC " + targetMcVersion
                );
                return result;
            }
        }

        std::unordered_map<std::string, std::vector<std::size_t>> domains;
        std::unordered_map<std::string, std::size_t> emptyAssigned;
        for (const auto& projId : activeProjects)
        {
            const auto& node = nodes.at(projId);
            auto& dom = domains[projId];
            for (std::size_t i = 0; i < node.candidates.size(); ++i)
            {
                std::string reason;
                if (checkPairwiseConsistency(node, node.candidates[i], activeProjects, emptyAssigned, nodes, &reason))
                {
                    dom.push_back(i);
                }
                else if (result.conflictReasons.size() < 12 && !reason.empty())
                {
                    if (std::find(result.conflictReasons.begin(), result.conflictReasons.end(), reason) ==
                        result.conflictReasons.end())
                    {
                        result.conflictReasons.push_back(reason);
                    }
                }
            }
            if (dom.empty())
                return result;
        }

        std::vector<std::string> order(activeProjects.begin(), activeProjects.end());
        std::sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) {
            return domains[a].size() < domains[b].size();
        });

        std::unordered_map<std::string, std::size_t> assigned;
        std::size_t visitedStates = 0;
        constexpr std::size_t MAX_STATES = 50000;

        auto backtrack = [&](auto&& self, std::size_t depth) -> bool
        {
            if (depth == order.size())
                return true;
            if (++visitedStates > MAX_STATES)
                return false;

            const std::string& projId = order[depth];
            const auto& node = nodes.at(projId);

            for (std::size_t idx : domains[projId])
            {
                std::string reason;
                if (checkPairwiseConsistency(node, node.candidates[idx], activeProjects, assigned, nodes, &reason))
                {
                    assigned[projId] = idx;
                    if (self(self, depth + 1))
                        return true;
                    assigned.erase(projId);
                }
                else if (result.conflictReasons.size() < 12 && !reason.empty())
                {
                    if (std::find(result.conflictReasons.begin(), result.conflictReasons.end(), reason) ==
                        result.conflictReasons.end())
                    {
                        result.conflictReasons.push_back(reason);
                    }
                }
            }
            return false;
        };

        if (backtrack(backtrack, 0))
        {
            // Keep only installed mods and new dependencies transitively required by chosen versions
            std::unordered_set<std::string> needed;
            std::queue<std::string> q;
            for (const auto& [projId, idx] : assigned)
            {
                if (!nodes.at(projId).isNewDependency)
                {
                    needed.insert(projId);
                    q.push(projId);
                }
            }
            while (!q.empty())
            {
                std::string curr = q.front();
                q.pop();
                const auto& chosenCand = nodes.at(curr).candidates[assigned.at(curr)];
                for (const auto& dep : chosenCand.dependencies)
                {
                    if (dep.dependencyType == "required" &&
                        assigned.count(dep.projectId) &&
                        !needed.count(dep.projectId))
                    {
                        needed.insert(dep.projectId);
                        q.push(dep.projectId);
                    }
                }
            }

            result.solved = true;
            for (const auto& projId : needed)
                result.chosenIndex[projId] = assigned.at(projId);
        }
        return result;
    }

    bool applyPlan(
        const irmh::InstanceConfig& instance,
        irmh::DownloadHandler& downloadHandler,
        const std::unordered_map<std::string, ModGraphNode>& nodes,
        const std::unordered_map<std::string, std::size_t>& chosenIndex,
        const std::vector<std::string>& disabledProjectIds)
    {
        std::filesystem::path modsDir = instance.gameDirectory / "mods";

        for (const auto& projId : disabledProjectIds)
        {
            const auto& node = nodes.at(projId);
            if (node.isNewDependency || node.currentJarPath.empty())
                continue;

            std::filesystem::path disabledPath = node.currentJarPath;
            disabledPath += ".disabled";
            std::error_code ec;
            std::filesystem::rename(node.currentJarPath, disabledPath, ec);
            if (!ec)
                irmh::Console::success("Disabled %s", node.currentJarPath.filename().string().c_str());
            else
                irmh::Console::error(TAG, "Failed to disable %s: %s",
                                     node.currentJarPath.filename().string().c_str(), ec.message().c_str());
        }

        std::vector<irmh::DownloadRequest> downloads;
        std::vector<std::filesystem::path> oldJarsToRemove;

        for (const auto& [projId, idx] : chosenIndex)
        {
            const auto& node = nodes.at(projId);
            const auto& target = node.candidates[idx];

            for (const auto& dupJar : node.duplicateJarPaths)
                oldJarsToRemove.push_back(dupJar);

            if (!node.isNewDependency &&
                (target.versionId == node.currentVersionId || target.sha1 == node.currentSha1))
            {
                continue;
            }

            if (target.downloadUrl.empty())
                continue;

            std::filesystem::path destPath = modsDir / target.fileName;
            std::filesystem::path disabledPath = destPath;
            disabledPath += ".disabled";

            std::error_code ec;
            if (!std::filesystem::exists(destPath, ec) &&
                std::filesystem::exists(disabledPath, ec) && !ec &&
                std::filesystem::file_size(disabledPath, ec) > 0)
            {
                std::filesystem::rename(disabledPath, destPath, ec);
                if (!ec)
                {
                    irmh::Console::info(TAG, "Re-enabled previously disabled mod: %s", target.fileName.c_str());
                    if (!node.isNewDependency && destPath != node.currentJarPath)
                        oldJarsToRemove.push_back(node.currentJarPath);
                    continue;
                }
            }

            downloads.push_back({target.downloadUrl, destPath, false});
            if (!node.isNewDependency && destPath != node.currentJarPath)
                oldJarsToRemove.push_back(node.currentJarPath);
        }

        if (!downloads.empty())
        {
            irmh::Console::step("Downloading %zu mod file(s)...", downloads.size());
            if (!downloadHandler.downloadBatchAndWait(downloads, "mod updates"))
            {
                irmh::Console::error(TAG, "One or more mod downloads failed; old jars were kept.");
                return false;
            }
        }

        for (const auto& oldJar : oldJarsToRemove)
        {
            std::error_code ec;
            std::filesystem::remove(oldJar, ec);
        }

        if (downloads.empty() && oldJarsToRemove.empty())
            irmh::Console::success("All active Modrinth mods are already at their optimal compatible versions!");
        else
            irmh::Console::success("Applied %zu mod update/install(s) cleanly!", downloads.size());

        return true;
    }
}

namespace irmh
{
    bool ModUpdater::updateInstanceMods(
        const InstanceConfig& instance,
        DownloadHandler& downloadHandler,
        const std::string& targetMinecraftVersion,
        const ConfirmUpdatePlanCallback& confirmPlanCallback,
        const ResolveUpdateConflictCallback& resolveConflictCallback)
    {
        std::filesystem::path modsDir = instance.gameDirectory / "mods";
        if (!std::filesystem::exists(modsDir))
        {
            Console::warn(TAG, "No mods/ directory found for '%s'", instance.name.c_str());
            return false;
        }

        std::string effectiveMcVersion =
            targetMinecraftVersion.empty() ? instance.minecraftVersion : targetMinecraftVersion;
        bool isMigration = (effectiveMcVersion != instance.minecraftVersion);
        std::string loaderName = ModLoaderHandler::loaderTypeToString(instance.loaderType);

        if (isMigration)
        {
            Console::section("Migrating '%s' from MC %s -> MC %s (%s)",
                             instance.name.c_str(), instance.minecraftVersion.c_str(),
                             effectiveMcVersion.c_str(), loaderName.c_str());
        }
        else
        {
            Console::section("Updating mods in '%s' (MC %s / %s)",
                             instance.name.c_str(), effectiveMcVersion.c_str(), loaderName.c_str());
        }

        std::unordered_map<std::string, std::filesystem::path> sha1ToJar;
        std::vector<std::string> hashes;
        std::error_code ec;

        for (const auto& entry : std::filesystem::directory_iterator(modsDir, ec))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".jar")
                continue;

            std::string hash = computeFileSha1(entry.path());
            if (!hash.empty())
            {
                sha1ToJar[hash] = entry.path();
                hashes.push_back(hash);
            }
        }

        if (hashes.empty())
        {
            Console::info(TAG, "No .jar files found in mods/");
            return true;
        }

        Console::step("Identifying %zu local mod(s) via Modrinth batch hash API...", hashes.size());
        nlohmann::json batchReq = {{"hashes", hashes}, {"algorithm", "sha1"}};
        auto batchRespOpt = httpPostJson(std::string(MODRINTH_API) + "/version_files", batchReq.dump());
        if (!batchRespOpt.has_value())
        {
            Console::error(TAG, "Failed to query Modrinth /v2/version_files");
            return false;
        }

        std::unordered_map<std::string, ModGraphNode> nodes;
        std::queue<std::string> fetchQueue;

        try
        {
            nlohmann::json batchJson = nlohmann::json::parse(*batchRespOpt);
            for (const auto& [hash, verObj] : batchJson.items())
            {
                if (!verObj.is_object() || !verObj.contains("project_id"))
                    continue;

                std::string projId = verObj["project_id"].get<std::string>();
                if (auto existing = nodes.find(projId); existing != nodes.end())
                {
                    existing->second.duplicateJarPaths.push_back(sha1ToJar[hash]);
                    continue;
                }

                ModGraphNode node;
                node.projectId = projId;
                node.isNewDependency = false;
                node.currentVersionId = verObj.value("id", "");
                node.currentVersionNumber = verObj.value("version_number", "unknown");
                node.currentSha1 = hash;
                node.currentJarPath = sha1ToJar[hash];
                node.displayName = node.currentJarPath.stem().string();
                fetchQueue.push(projId);
                nodes[projId] = std::move(node);
            }
        }
        catch (const std::exception& err)
        {
            Console::error(TAG, "Failed parsing Modrinth hash response: %s", err.what());
            return false;
        }

        if (nodes.empty())
        {
            Console::warn(TAG, "None of the local .jar files matched Modrinth projects.");
            return true;
        }

        Console::step("Fetching candidate versions & discovering required dependencies...");
        std::string loadersParam = urlEncode("[\"" + loaderName + "\"]");
        std::string gameVerParam = urlEncode("[\"" + effectiveMcVersion + "\"]");
        std::unordered_map<std::string, std::string> versionToProjectCache;
        std::size_t discoveredDepsCount = 0;

        while (!fetchQueue.empty())
        {
            std::string projId = fetchQueue.front();
            fetchQueue.pop();

            auto& node = nodes.at(projId);
            fetchCandidatesForNode(node, loadersParam, gameVerParam, !isMigration, versionToProjectCache);

            for (const auto& cand : node.candidates)
            {
                for (const auto& dep : cand.dependencies)
                {
                    if (dep.dependencyType == "required" &&
                        !dep.projectId.empty() &&
                        nodes.find(dep.projectId) == nodes.end())
                    {
                        ModGraphNode newDepNode;
                        newDepNode.projectId = dep.projectId;
                        newDepNode.displayName = dep.projectId;
                        newDepNode.isNewDependency = true;
                        nodes[dep.projectId] = std::move(newDepNode);
                        fetchQueue.push(dep.projectId);
                        ++discoveredDepsCount;
                    }
                }
            }
        }

        if (discoveredDepsCount > 0)
            Console::info(TAG, "Auto-discovered %zu missing required dependency project(s) from Modrinth", discoveredDepsCount);

        std::unordered_set<std::string> allProjects;
        for (const auto& [projId, node] : nodes)
        {
            if (!node.isNewDependency || !node.candidates.empty())
                allProjects.insert(projId);
        }

        Console::step("Solving dependency & conflict graph (%zu total nodes)...", allProjects.size());
        SolveResult fullSolution = solveVersionGraph(nodes, allProjects, effectiveMcVersion);

        if (fullSolution.solved)
        {
            std::vector<PlannedModChange> plannedChanges;
            for (const auto& [projId, idx] : fullSolution.chosenIndex)
            {
                const auto& node = nodes.at(projId);
                const auto& chosen = node.candidates[idx];
                if (node.isNewDependency)
                {
                    plannedChanges.push_back({node.displayName, "", chosen.versionNumber, true});
                    Console::plain("  \033[1;36m+\033[0m %-34s \033[1;36m%s (new required dependency)\033[0m",
                                   node.displayName.c_str(), chosen.versionNumber.c_str());
                }
                else if (chosen.versionId != node.currentVersionId)
                {
                    plannedChanges.push_back({node.displayName, node.currentVersionNumber, chosen.versionNumber, false});
                    Console::plain("  \033[1;32m^\033[0m %-34s %s -> \033[1;32m%s\033[0m",
                                   node.displayName.c_str(), node.currentVersionNumber.c_str(), chosen.versionNumber.c_str());
                }
            }

            if (plannedChanges.empty() && !isMigration)
            {
                Console::success("All %zu Modrinth mod(s) are already up to date!", nodes.size());
                return true;
            }

            bool approved = false;
            if (confirmPlanCallback)
            {
                approved = confirmPlanCallback(plannedChanges, effectiveMcVersion, isMigration);
            }
            else
            {
                std::cout << "\n\033[1;34m::\033[0m Apply " << plannedChanges.size() << " compatible change(s)"
                          << (isMigration ? (" & migrate to MC " + effectiveMcVersion) : "") << "? [Y/n] ";
                std::string confirm;
                std::getline(std::cin, confirm);
                approved = confirm.empty() || (confirm[0] != 'n' && confirm[0] != 'N');
            }

            if (!approved)
            {
                Console::info(TAG, "Update cancelled.");
                return false;
            }

            return applyPlan(instance, downloadHandler, nodes, fullSolution.chosenIndex, {});
        }

        Console::warn(TAG, "Could not find a single version set compatible with all mods simultaneously:");
        for (const auto& reason : fullSolution.conflictReasons)
            Console::plain("    ! %s", reason.c_str());

        struct DisableOption
        {
            std::string disabledProjectId;
            SolveResult solution;
            std::size_t latestScore = 0;
        };

        std::vector<DisableOption> options;
        for (const auto& [projId, node] : nodes)
        {
            if (node.isNewDependency)
                continue;

            std::unordered_set<std::string> subset = allProjects;
            subset.erase(projId);
            subset = pruneOrphanNewDependencies(nodes, subset);

            SolveResult subSol = solveVersionGraph(nodes, subset, effectiveMcVersion);
            if (subSol.solved)
            {
                std::size_t score = 0;
                for (const auto& [id, idx] : subSol.chosenIndex)
                {
                    if (idx == 0)
                        ++score;
                }
                options.push_back({projId, std::move(subSol), score});
            }
        }

        std::sort(options.begin(), options.end(), [](const DisableOption& a, const DisableOption& b) {
            return a.latestScore > b.latestScore;
        });

        Console::plain("");
        std::size_t maxShown = std::min<std::size_t>(options.size(), 5);
        std::vector<std::string> optionDescriptions;
        optionDescriptions.reserve(maxShown);

        if (maxShown > 0)
        {
            Console::section("Verified Resolution Options (disabling these breaks NOTHING else):");
            for (std::size_t i = 0; i < maxShown; ++i)
            {
                const auto& opt = options[i];
                const auto& modNode = nodes.at(opt.disabledProjectId);
                optionDescriptions.push_back(
                    "Disable " + modNode.displayName + " -> resolves all conflicts (" +
                    std::to_string(opt.latestScore) + "/" +
                    std::to_string(opt.solution.chosenIndex.size()) + " at latest)"
                );
                Console::plain("  [%zu] Disable \033[1;33m%s\033[0m -> resolves all conflicts (%zu/%zu remaining at latest)",
                               i + 1, modNode.displayName.c_str(), opt.latestScore, opt.solution.chosenIndex.size());
            }
        }
        else
        {
            Console::warn(TAG, "No single-mod disable resolves all conflicts cleanly.");
        }

        UpdateConflictDecision decision;
        if (resolveConflictCallback)
        {
            decision = resolveConflictCallback(fullSolution.conflictReasons, optionDescriptions);
        }
        else
        {
            Console::plain("  [S] Skip update (default, keep everything as-is)");
            Console::plain("  [f] Force override (ignore conflicts & update available mods to latest)");

            std::cout << "\n\033[1;34m::\033[0m Choose an option [";
            if (maxShown > 0)
                std::cout << "1-" << maxShown << " / ";
            std::cout << "S / f]: ";

            std::string choice;
            std::getline(std::cin, choice);

            if (!choice.empty() && (choice[0] == 'f' || choice[0] == 'F'))
            {
                decision.action = UpdateConflictAction::ForceLatest;
            }
            else if (!choice.empty() && choice[0] != 's' && choice[0] != 'S')
            {
                try
                {
                    std::size_t pick = std::stoul(choice);
                    if (pick >= 1 && pick <= maxShown)
                    {
                        decision.action = UpdateConflictAction::UseOption;
                        decision.optionIndex = pick - 1;
                    }
                }
                catch (...) {}
            }
        }

        if (decision.action == UpdateConflictAction::ForceLatest)
        {
            Console::warn(TAG, "Force-updating available mods to latest (conflicts ignored by user override)...");
            std::unordered_map<std::string, std::size_t> forceLatest;
            for (const auto& [projId, node] : nodes)
            {
                if (!node.candidates.empty())
                    forceLatest[projId] = 0;
            }
            return applyPlan(instance, downloadHandler, nodes, forceLatest, {});
        }

        if (decision.action == UpdateConflictAction::UseOption && decision.optionIndex < maxShown)
        {
            const auto& chosenOpt = options[decision.optionIndex];
            return applyPlan(instance, downloadHandler, nodes,
                             chosenOpt.solution.chosenIndex,
                             {chosenOpt.disabledProjectId});
        }

        Console::info(TAG, "Skipped mod update.");
        return false;
    }
}
