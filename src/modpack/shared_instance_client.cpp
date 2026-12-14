#include "shared_instance_client.h"

#include "cli/cli_handler.h"
#include "instance/instance_manager.h"
#include "minecraft/mod_loader.h"
#include "storage/storage_handler.h"

#include <curl/curl.h>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace
{
    using namespace irmh;
    using json = nlohmann::json;
    constexpr const char* SERVICE = "https://shared-instances.modrinth.com/v1";
    constexpr const char* MODRINTH = "https://api.modrinth.com/v2";
    constexpr const char* TAG = "SharedInstances";

    struct HttpResponse
    {
        long status = 0;
        std::string body;
        std::string error;
        bool ok = false;
    };

    using ByteProgressFn = std::function<void(std::uintmax_t current, std::uintmax_t total)>;

    struct TransferProgressState
    {
        ByteProgressFn callback;
        std::chrono::steady_clock::time_point lastEmit{};
    };

    int xferInfoCallback(void* clientp, curl_off_t dltotal, curl_off_t dlnow,
                         curl_off_t ultotal, curl_off_t ulnow)
    {
        auto* state = static_cast<TransferProgressState*>(clientp);
        if (!state || !state->callback)
            return 0;

        const curl_off_t total = dltotal > 0 ? dltotal : ultotal;
        const curl_off_t now = dltotal > 0 ? dlnow : ulnow;
        if (total <= 0)
            return 0;

        const auto clockNow = std::chrono::steady_clock::now();
        if (now < total &&
            clockNow - state->lastEmit < std::chrono::milliseconds(100))
        {
            return 0;
        }
        state->lastEmit = clockNow;
        state->callback(static_cast<std::uintmax_t>(now), static_cast<std::uintmax_t>(total));
        return 0;
    }

    std::string toLower(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return value;
    }

    std::string trim(std::string value)
    {
        auto isSpace = [](unsigned char ch) { return std::isspace(ch); };
        while (!value.empty() && isSpace(static_cast<unsigned char>(value.front())))
            value.erase(value.begin());
        while (!value.empty() && isSpace(static_cast<unsigned char>(value.back())))
            value.pop_back();
        return value;
    }

    std::string normalizeDomainRule(std::string rule)
    {
        rule = toLower(trim(std::move(rule)));
        if (rule.rfind("https://", 0) == 0)
            rule.erase(0, 8);
        else if (rule.rfind("http://", 0) == 0)
            rule.erase(0, 7);
        const auto slash = rule.find('/');
        if (slash != std::string::npos)
            rule.resize(slash);
        if (rule.rfind("*.", 0) == 0)
            rule.erase(0, 1); // "*.example.com" -> ".example.com"
        while (rule.size() > 1 && rule.back() == '.')
            rule.pop_back();
        if (rule.empty() || rule == ".")
            return {};
        const std::string check = rule.front() == '.' ? rule.substr(1) : rule;
        if (check.empty() || check.find("..") != std::string::npos)
            return {};
        const bool validChars = std::all_of(check.begin(), check.end(),
            [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '.'; });
        return validChars ? rule : std::string{};
    }

    std::filesystem::path customTrustedDomainsPath()
    {
        return StorageHandler::getStoragePath() / "shared_trusted_domains.txt";
    }

    std::vector<std::string> loadCustomTrustedDomains()
    {
        std::vector<std::string> rules;
        std::ifstream input(customTrustedDomainsPath());
        if (!input)
            return rules;
        std::string line;
        while (std::getline(input, line))
        {
            const auto comment = line.find('#');
            if (comment != std::string::npos)
                line.resize(comment);
            const std::string normalized = normalizeDomainRule(line);
            if (!normalized.empty() &&
                std::find(rules.begin(), rules.end(), normalized) == rules.end())
            {
                rules.push_back(normalized);
            }
        }
        return rules;
    }

    bool saveCustomTrustedDomains(const std::vector<std::string>& rules)
    {
        std::error_code ec;
        std::filesystem::create_directories(customTrustedDomainsPath().parent_path(), ec);
        if (ec)
            return false;
        std::ofstream output(customTrustedDomainsPath(), std::ios::trunc);
        if (!output)
            return false;
        output << "# Extra whitelisted domains for Modrinth Shared Instances\n";
        output << "# One exact host (example.com) or subdomain suffix (.example.com) per line\n";
        for (const auto& rule : rules)
            output << rule << '\n';
        return static_cast<bool>(output);
    }

    std::string formatBytes(std::uintmax_t bytes)
    {
        char buf[64];
        if (bytes >= 1024ULL * 1024ULL)
            std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        else if (bytes >= 1024ULL)
            std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        else
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        return buf;
    }

    void emitProgress(const SharedProgressCallback& cb, float progress, const std::string& status)
    {
        if (cb)
            cb(progress, status);
    }

    std::string jsonString(const json& obj, const char* key, const std::string& fallback = {})
    {
        if (!obj.is_object()) return fallback;
        auto it = obj.find(key);
        return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
    }

    int jsonInt(const json& obj, const char* key, int fallback = 0)
    {
        if (!obj.is_object()) return fallback;
        auto it = obj.find(key);
        return (it != obj.end() && it->is_number_integer()) ? it->get<int>() : fallback;
    }

    std::uintmax_t jsonUint(const json& obj, const char* key, std::uintmax_t fallback = 0)
    {
        if (!obj.is_object()) return fallback;
        auto it = obj.find(key);
        if (it == obj.end()) return fallback;
        if (it->is_number_unsigned()) return it->get<std::uintmax_t>();
        if (it->is_number_integer())
        {
            const auto v = it->get<std::int64_t>();
            return v >= 0 ? static_cast<std::uintmax_t>(v) : fallback;
        }
        return fallback;
    }

    bool jsonBool(const json& obj, const char* key, bool fallback = false)
    {
        if (!obj.is_object()) return fallback;
        auto it = obj.find(key);
        return (it != obj.end() && it->is_boolean()) ? it->get<bool>() : fallback;
    }

    bool extractSchemeAndHost(const std::string& raw, std::string& schemeOut, std::string& hostOut)
    {
        CURLU* url = curl_url();
        if (!url) return false;
        char* scheme = nullptr;
        char* host = nullptr;
        const bool ok =
            curl_url_set(url, CURLUPART_URL, raw.c_str(), 0) == CURLUE_OK &&
            curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK &&
            curl_url_get(url, CURLUPART_HOST, &host, 0) == CURLUE_OK;
        if (ok)
        {
            schemeOut = toLower(scheme ? scheme : "");
            hostOut = toLower(host ? host : "");
        }
        curl_free(scheme);
        curl_free(host);
        curl_url_cleanup(url);
        return ok;
    }

    bool isModrinthApiHost(const std::string& raw)
    {
        std::string scheme, host;
        return extractSchemeAndHost(raw, scheme, host) && scheme == "https" &&
            (host == "api.modrinth.com" || host == "shared-instances.modrinth.com");
    }

    bool hostMatchesRule(const std::string& host, const std::string& rule)
    {
        if (rule.empty())
            return false;
        if (rule.front() == '.')
            return host.size() > rule.size() && host.ends_with(rule);
        return host == rule;
    }

    bool trustedDownloadUrl(const std::string& raw)
    {
        return SharedInstanceClient::isTrustedUrl(raw);
    }

    bool trustedUploadUrl(const std::string& raw)
    {
        return SharedInstanceClient::isTrustedUrl(raw);
    }

    size_t writeString(char* data, size_t size, size_t count, void* target)
    {
        const size_t bytes = size * count;
        static_cast<std::string*>(target)->append(data, bytes);
        return bytes;
    }

    size_t writeFile(char* data, size_t size, size_t count, void* target)
    {
        return std::fwrite(data, size, count, static_cast<FILE*>(target));
    }

    bool moveFile(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec)
    {
        ec.clear();
        std::filesystem::rename(from, to, ec);
        if (!ec) return true;
        ec.clear();
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) return false;
        std::error_code rmEc;
        std::filesystem::remove(from, rmEc);
        return true;
    }

    HttpResponse request(const std::string& method, const std::string& url,
                         const std::string& body = {}, const std::string& token = {},
                         const std::vector<std::string>& extraHeaders = {}, bool bearerToken = true)
    {
        HttpResponse result;
        if (!token.empty() && !isModrinthApiHost(url))
        {
            result.error = "Refusing to send Modrinth credentials to an untrusted host";
            return result;
        }
        CURL* curl = curl_easy_init();
        if (!curl)
        {
            result.error = "Could not initialize HTTPS request";
            return result;
        }
        curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "User-Agent: IRMH-Launcher/0.1");
        if (!body.empty())
            headers = curl_slist_append(headers, "Content-Type: application/json");
        if (!token.empty())
        {
            const std::string auth = std::string("Authorization: ") + (bearerToken ? "Bearer " : "") + token;
            headers = curl_slist_append(headers, auth.c_str());
        }
        for (const auto& value : extraHeaders)
            headers = curl_slist_append(headers, value.c_str());

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "IRMH-Launcher/0.1");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

        if (method == "POST")
        {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        }
        else if (method != "GET")
        {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
            if (!body.empty())
            {
                curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
                curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
            }
        }

        const CURLcode code = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
        if (code != CURLE_OK)
            result.error = curl_easy_strerror(code);
        else if (result.status < 200 || result.status >= 300)
        {
            try
            {
                auto parsed = json::parse(result.body);
                result.error = jsonString(parsed, "description",
                    jsonString(parsed, "error",
                        jsonString(parsed, "message", "HTTP " + std::to_string(result.status))));
            }
            catch (...)
            {
                result.error = "HTTP " + std::to_string(result.status);
            }
        }
        else
            result.ok = true;

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return result;
    }

    std::optional<json> requestJson(const std::string& method, const std::string& url,
                                    const json& payload = json(), const std::string& token = {})
    {
        HttpResponse response = request(method, url,
            payload.is_discarded() || payload.is_null() ? std::string() : payload.dump(), token);
        if (!response.ok)
        {
            Console::error(TAG, "%s", response.error.c_str());
            return std::nullopt;
        }
        try
        {
            return response.body.empty() ? json::object() : json::parse(response.body);
        }
        catch (const std::exception& error)
        {
            Console::error(TAG, "Invalid JSON response: %s", error.what());
            return std::nullopt;
        }
    }

    std::filesystem::path accountPath()
    {
        return StorageHandler::getAccountsPath() / "modrinth-shared.json";
    }

    json loadAccount()
    {
        std::ifstream input(accountPath());
        if (!input) return json::object();
        try
        {
            json value;
            input >> value;
            return value.is_object() ? value : json::object();
        }
        catch (...) { return json::object(); }
    }

    std::string accessToken() { return jsonString(loadAccount(), "token"); }

    std::string encodeUrl(const std::string& value)
    {
        CURL* curl = curl_easy_init();
        if (!curl) return value;
        char* encoded = curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size()));
        std::string result = encoded ? encoded : value;
        curl_free(encoded);
        curl_easy_cleanup(curl);
        return result;
    }

    std::string hashFile(const std::filesystem::path& path, const EVP_MD* algorithm)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) return {};
        EVP_MD_CTX* context = EVP_MD_CTX_new();
        if (!context) return {};
        bool ok = EVP_DigestInit_ex(context, algorithm, nullptr) == 1;
        std::array<char, 65536> buffer{};
        while (ok && input)
        {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = input.gcount();
            if (count > 0)
                ok = EVP_DigestUpdate(context, buffer.data(), static_cast<size_t>(count)) == 1;
        }
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int length = 0;
        ok = ok && EVP_DigestFinal_ex(context, digest.data(), &length) == 1;
        EVP_MD_CTX_free(context);
        if (!ok) return {};
        static constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(length * 2);
        for (unsigned int i = 0; i < length; ++i)
        {
            result.push_back(hex[digest[i] >> 4]);
            result.push_back(hex[digest[i] & 15]);
        }
        return result;
    }

    bool downloadTo(const std::string& initialUrl, const std::filesystem::path& destination,
                    const std::string& token = {}, const std::string& expectedSha1 = {},
                    std::uintmax_t expectedSize = 0, const ByteProgressFn& onProgress = nullptr)
    {
        std::error_code ec;
        std::filesystem::create_directories(destination.parent_path(), ec);
        if (ec) return false;

        std::string currentUrl = initialUrl;
        constexpr int kMaxRedirects = 5;
        long status = 0;
        CURLcode code = CURLE_OK;

        for (int hop = 0; hop <= kMaxRedirects; ++hop)
        {
            if (!trustedDownloadUrl(currentUrl))
            {
                std::filesystem::remove(destination, ec);
                Console::error(TAG, "Refusing untrusted download URL: %s", currentUrl.c_str());
                return false;
            }
            FILE* output = std::fopen(destination.string().c_str(), "wb");
            if (!output) return false;
            CURL* curl = curl_easy_init();
            if (!curl) { std::fclose(output); std::filesystem::remove(destination, ec); return false; }

            curl_slist* headers = nullptr;
            headers = curl_slist_append(headers, "User-Agent: IRMH-Launcher/0.1");
            if (!token.empty() && isModrinthApiHost(currentUrl))
            {
                const std::string auth = "Authorization: Bearer " + token;
                headers = curl_slist_append(headers, auth.c_str());
            }

            TransferProgressState progressState{onProgress, {}};
            curl_easy_setopt(curl, CURLOPT_URL, currentUrl.c_str());
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "IRMH-Launcher/0.1");
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeFile);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, output);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
            if (onProgress)
            {
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferInfoCallback);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progressState);
            }

            code = curl_easy_perform(curl);
            status = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

            char* redirect = nullptr;
            if (code == CURLE_OK && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308))
                curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &redirect);
            std::string nextUrl = redirect ? redirect : "";

            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);
            std::fclose(output);

            if (code == CURLE_OK && !nextUrl.empty())
            {
                if (hop == kMaxRedirects)
                {
                    std::filesystem::remove(destination, ec);
                    Console::error(TAG, "Download failed: too many redirects");
                    return false;
                }
                currentUrl = std::move(nextUrl);
                continue;
            }
            break;
        }

        if (code != CURLE_OK || status < 200 || status >= 300)
        {
            std::filesystem::remove(destination, ec);
            Console::error(TAG, "Download failed (%ld): %s", status, curl_easy_strerror(code));
            return false;
        }
        const auto actualSize = std::filesystem::file_size(destination, ec);
        if (ec || (expectedSize && actualSize != expectedSize) ||
            (!expectedSha1.empty() && hashFile(destination, EVP_sha1()) != expectedSha1))
        {
            std::filesystem::remove(destination, ec);
            Console::error(TAG, "Downloaded file failed its size or SHA-1 check: %s",
                           destination.filename().string().c_str());
            return false;
        }
        return true;
    }

    bool uploadFile(const std::string& url, const std::filesystem::path& path,
                    const std::string& token, const std::string& sha512,
                    const ByteProgressFn& onProgress = nullptr)
    {
        if (!trustedUploadUrl(url))
        {
            Console::error(TAG, "Refusing upload to an unexpected host");
            return false;
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        struct ReadState { std::ifstream* input; } state{&input};
        auto readChunk = [](char* buffer, size_t size, size_t count, void* user) -> size_t {
            auto* s = static_cast<ReadState*>(user);
            s->input->read(buffer, static_cast<std::streamsize>(size * count));
            return static_cast<size_t>(s->input->gcount());
        };
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) return false;
        CURL* curl = curl_easy_init();
        if (!curl) return false;

        const bool sendModrinthAuth = isModrinthApiHost(url);
        const std::string auth = "Authorization: Bearer " + token;
        const std::string hashHeader = "x-file-sha512: " + sha512;
        curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "User-Agent: IRMH-Launcher/0.1");
        headers = curl_slist_append(headers, "Content-Type: application/octet-stream");
        if (sendModrinthAuth)
        {
            if (!token.empty()) headers = curl_slist_append(headers, auth.c_str());
            if (!sha512.empty()) headers = curl_slist_append(headers, hashHeader.c_str());
        }

        TransferProgressState progressState{onProgress, {}};
        std::string responseBody;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "IRMH-Launcher/0.1");
        curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(curl, CURLOPT_READFUNCTION, readChunk);
        curl_easy_setopt(curl, CURLOPT_READDATA, &state);
        curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(size));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        if (onProgress)
        {
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferInfoCallback);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progressState);
        }

        const CURLcode code = curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        if (code != CURLE_OK || status < 200 || status >= 300)
        {
            Console::error(TAG, "Upload failed for %s (HTTP %ld): %s",
                           path.filename().string().c_str(), status, curl_easy_strerror(code));
            return false;
        }
        return true;
    }

    std::string inviteIdFromReference(std::string reference)
    {
        if (reference.find('/') != std::string::npos)
        {
            CURLU* parsed = curl_url();
            if (!parsed) return {};
            const bool ok = curl_url_set(parsed, CURLUPART_URL, reference.c_str(), CURLU_DEFAULT_SCHEME) == CURLUE_OK;
            char* host = nullptr;
            char* path = nullptr;
            if (ok)
            {
                curl_url_get(parsed, CURLUPART_HOST, &host, 0);
                curl_url_get(parsed, CURLUPART_PATH, &path, 0);
            }
            const std::string hostname = toLower(host ? host : "");
            const std::string pathname = path ? path : "";
            curl_free(host);
            curl_free(path);
            curl_url_cleanup(parsed);
            if (!(hostname == "modrinth.com" || hostname.ends_with(".modrinth.com"))) return {};
            const std::string marker = "/share/";
            const auto pos = pathname.find(marker);
            if (pos == std::string::npos) return {};
            reference = pathname.substr(pos + marker.size());
            const auto slash = reference.find('/');
            if (slash != std::string::npos) reference.resize(slash);
        }
        if (reference.empty() || reference.size() > 64 ||
            !std::all_of(reference.begin(), reference.end(), [](unsigned char c) { return std::isalnum(c); }))
            return {};
        return reference;
    }

    std::filesystem::path attachmentPath(const InstanceConfig& instance)
    {
        return instance.gameDirectory.parent_path() / "shared-instance.json";
    }

    bool safeRelativePath(const std::string& raw)
    {
        if (raw.empty() || raw.find('\\') != std::string::npos || raw.front() == '/')
            return false;
        const std::filesystem::path path(raw);
        if (path.is_absolute() || path.has_root_path() || path.filename().empty())
            return false;
        for (const auto& part : path)
            if (part == ".." || part == ".") return false;
        const auto folder = path.parent_path().generic_string();
        return path.generic_string() == raw &&
            (folder == "mods" || folder == "resourcepacks" || folder == "shaderpacks" || folder == "datapacks");
    }

    bool safeManagedPath(const std::filesystem::path& gameDirectory, const std::string& relative)
    {
        if (!safeRelativePath(relative)) return false;
        std::error_code ec;
        auto current = gameDirectory;
        auto status = std::filesystem::symlink_status(current, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        if (!ec && std::filesystem::is_symlink(status)) return false;
        ec.clear();
        for (const auto& part : std::filesystem::path(relative).parent_path())
        {
            current /= part;
            status = std::filesystem::symlink_status(current, ec);
            if (ec == std::errc::no_such_file_or_directory) { ec.clear(); continue; }
            if (ec || std::filesystem::is_symlink(status)) return false;
        }
        status = std::filesystem::symlink_status(gameDirectory / relative, ec);
        if (ec == std::errc::no_such_file_or_directory) return true;
        return !ec && !std::filesystem::is_symlink(status);
    }

    bool matchesRecordedFile(const std::filesystem::path& path, const json& metadata)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
        const std::string expectedHash = jsonString(metadata, "sha1");
        if (!expectedHash.empty())
            return hashFile(path, EVP_sha1()) == expectedHash;
        const auto expectedSize = jsonInt(metadata, "size", -1);
        return expectedSize < 0 || std::filesystem::file_size(path, ec) == static_cast<std::uintmax_t>(expectedSize);
    }

    std::string folderForType(const std::string& type)
    {
        if (type == "resourcepack" || type == "resourcepacks") return "resourcepacks";
        if (type == "shader" || type == "shaderpack" || type == "shaderpacks") return "shaderpacks";
        if (type == "datapack" || type == "datapacks") return "datapacks";
        return "mods";
    }

    json loadAttachment(const InstanceConfig& instance)
    {
        std::ifstream input(attachmentPath(instance));
        if (!input) return json::object();
        try
        {
            json value;
            input >> value;
            return value.is_object() ? value : json::object();
        }
        catch (...) { return json::object(); }
    }

    bool saveAttachment(const InstanceConfig& instance, const json& attachment)
    {
        const auto path = attachmentPath(instance);
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) return false;

        const auto temporary = path.string() + ".tmp";
        std::ofstream output(temporary, std::ios::trunc);
        if (!output) return false;
        output << attachment.dump(4) << '\n';
        output.close();
        if (!output) return false;

        std::filesystem::rename(temporary, path, ec);
        if (!ec) return true;

        const auto backup = path.string() + ".previous";
        ec.clear();
        std::filesystem::remove(backup, ec);
        ec.clear();
        const bool hadPrevious = std::filesystem::exists(path, ec);
        if (ec) return false;
        if (hadPrevious && !moveFile(path, backup, ec)) return false;
        if (!moveFile(temporary, path, ec))
        {
            if (hadPrevious) { std::error_code rEc; moveFile(backup, path, rEc); }
            return false;
        }
        if (hadPrevious) std::filesystem::remove(backup, ec);
        return true;
    }

    std::optional<json> getLatest(const std::string& id, const std::string& token)
    {
        auto response = requestJson("GET", std::string(SERVICE) + "/instances/" + encodeUrl(id) + "/versions", json(), token);
        if (!response) return std::nullopt;
        if (response->is_object()) return response;
        if (response->is_array() && !response->empty())
        {
            const json* best = nullptr;
            int bestVer = -1;
            for (const auto& entry : *response)
            {
                if (!entry.is_object()) continue;
                const int ver = jsonInt(entry, "version", -1);
                if (!best || ver > bestVer) { best = &entry; bestVer = ver; }
            }
            if (best) return *best;
        }
        return std::nullopt;
    }

    bool publish(const InstanceConfig& instance, json& attachment, const SharedProgressCallback& progressCallback)
    {
        const std::string token = accessToken();
        if (token.empty())
        {
            Console::error(TAG, "Sign in first: shared login <Modrinth-token>");
            return false;
        }

        struct LocalFile
        {
            std::filesystem::path path;
            std::string relative;
            std::string type;
            std::string sha512;
            std::string sha1;
            std::uintmax_t size = 0;
            std::string modrinthVersionId;
        };

        Console::step("Scanning and hashing local instance files...");
        emitProgress(progressCallback, 0.05f, "Scanning and hashing local files...");

        std::vector<LocalFile> files;
        const std::array<std::pair<const char*, const char*>, 4> folders = {{
            {"mods", "mod"}, {"resourcepacks", "resourcepack"},
            {"shaderpacks", "shader"}, {"datapacks", "datapack"}
        }};

        for (const auto& [folder, type] : folders)
        {
            const auto directory = instance.gameDirectory / folder;
            std::error_code ec;
            if (!std::filesystem::exists(directory, ec) || ec) continue;
            for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
            {
                if (ec) break;
                std::error_code itemEc;
                if (!entry.is_regular_file(itemEc) || itemEc) continue;
                const std::string name = entry.path().filename().string();
                if (name.ends_with(".disabled") || name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
                    continue;
                const auto size = entry.file_size(itemEc);
                const std::string sha512 = hashFile(entry.path(), EVP_sha512());
                const std::string sha1 = hashFile(entry.path(), EVP_sha1());
                if (itemEc || sha512.empty() || sha1.empty()) return false;
                files.push_back({entry.path(), std::string(folder) + "/" + name, type, sha512, sha1, size, ""});
            }
        }

        if (!files.empty())
        {
            Console::step("Identifying %zu file(s) on Modrinth...", files.size());
            emitProgress(progressCallback, 0.20f, "Checking file hashes on Modrinth...");
        }

        for (std::size_t offset = 0; offset < files.size(); offset += 100)
        {
            const std::size_t end = std::min(offset + 100, files.size());
            json hashes = json::array();
            for (std::size_t i = offset; i < end; ++i) hashes.push_back(files[i].sha512);
            auto resolved = requestJson("POST", std::string(MODRINTH) + "/version_files",
                                        {{"hashes", hashes}, {"algorithm", "sha512"}});
            if (!resolved || !resolved->is_object())
            {
                Console::warn(TAG, "Modrinth hash lookup failed; uploading remaining files directly");
                break;
            }
            for (std::size_t i = offset; i < end; ++i)
            {
                auto found = resolved->find(files[i].sha512);
                if (found != resolved->end() && found->is_object())
                    files[i].modrinthVersionId = jsonString(*found, "id");
            }
        }

        json modrinthIds = json::array();
        std::set<std::string> seenIds;
        json external = json::array();
        for (const auto& file : files)
        {
            if (!file.modrinthVersionId.empty())
            {
                if (seenIds.insert(file.modrinthVersionId).second)
                    modrinthIds.push_back(file.modrinthVersionId);
            }
            else
            {
                external.push_back({{"file_name", file.path.filename().string()}, {"file_type", file.type}});
            }
        }

        Console::step("Registering shared version (%zu Modrinth, %zu external)...",
                      modrinthIds.size(), external.size());
        emitProgress(progressCallback, 0.35f, "Registering shared version...");

        json payload = {
            {"modrinth_ids", modrinthIds},
            {"external_files", external},
            {"modpack_id", nullptr},
            {"game_version", instance.minecraftVersion},
            {"loader", ModLoaderHandler::loaderTypeToString(instance.loaderType)},
            {"loader_version", instance.loaderType == ModLoaderType::VANILLA ? "" : instance.loaderVersion}
        };

        auto created = requestJson("POST",
            std::string(SERVICE) + "/instances/" + encodeUrl(jsonString(attachment, "id")) + "/versions",
            payload, token);
        if (!created || !created->is_object() || !created->contains("version"))
            return false;

        auto uploadKey = [](const std::string& type, const std::string& name) { return type + "|" + name; };
        std::map<std::string, const LocalFile*> byNameAndType;
        for (const auto& file : files)
            if (file.modrinthVersionId.empty())
                byNameAndType[uploadKey(file.type, file.path.filename().string())] = &file;

        if (created->contains("external_files") && (*created)["external_files"].is_array())
        {
            const auto& uploads = (*created)["external_files"];
            const std::size_t totalUploads = uploads.size();
            for (std::size_t idx = 0; idx < totalUploads; ++idx)
            {
                const auto& upload = uploads[idx];
                const std::string name = jsonString(upload, "file_name");
                const std::string type = jsonString(upload, "file_type", "mod");
                const std::string url = jsonString(upload, "url", jsonString(upload, "upload_url"));
                auto found = byNameAndType.find(uploadKey(type, name));
                if (found == byNameAndType.end() || !trustedUploadUrl(url))
                {
                    Console::error(TAG, "The shared service returned an invalid upload target for %s (%s)",
                                   name.c_str(), url.c_str());
                    return false;
                }

                Console::step("[%zu/%zu] Uploading %s (%s)...",
                              idx + 1, totalUploads, name.c_str(), formatBytes(found->second->size).c_str());

                const float base = 0.40f + 0.55f * (static_cast<float>(idx) / static_cast<float>(totalUploads));
                const float span = 0.55f / static_cast<float>(totalUploads);
                emitProgress(progressCallback, base, "Uploading " + name + "...");

                auto onByteProgress = [&](std::uintmax_t current, std::uintmax_t total) {
                    const float frac = total > 0 ? std::clamp(static_cast<float>(current) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
                    const int pct = static_cast<int>(frac * 100.0f);
                    emitProgress(progressCallback, base + span * frac,
                                 "Uploading " + name + " (" + std::to_string(pct) + "%)...");
                };

                if (!uploadFile(url, found->second->path, token, found->second->sha512, onByteProgress))
                    return false;
            }
        }

        json managed = json::array();
        for (const auto& file : files)
        {
            managed.push_back({
                {"rel", file.relative},
                {"sha1", file.sha1},
                {"size", file.size},
                {"source", file.modrinthVersionId.empty() ? "external" : "modrinth"}
            });
        }
        attachment["managedFiles"] = managed;
        attachment["appliedVersion"] = jsonInt(*created, "version", -1);
        emitProgress(progressCallback, 1.0f, "Shared instance published.");
        return saveAttachment(instance, attachment);
    }
}

namespace irmh
{
    SharedInstanceClient::SharedInstanceClient(DownloadHandler& downloads) : _downloads(downloads) {}

    std::vector<std::string> SharedInstanceClient::listTrustedDomains()
    {
        std::vector<std::string> combined;
        for (const char* entry : kDefaultSharedTrustedDomains)
        {
            const std::string normalized = normalizeDomainRule(entry);
            if (!normalized.empty())
                combined.push_back(normalized);
        }
        for (const auto& extra : loadCustomTrustedDomains())
        {
            if (std::find(combined.begin(), combined.end(), extra) == combined.end())
                combined.push_back(extra);
        }
        return combined;
    }

    bool SharedInstanceClient::addCustomTrustedDomain(const std::string& domain)
    {
        const std::string normalized = normalizeDomainRule(domain);
        if (normalized.empty())
        {
            Console::error(TAG, "Invalid domain or suffix '%s' (expected e.g. example.com or .example.com)", domain.c_str());
            return false;
        }
        auto existing = listTrustedDomains();
        if (std::find(existing.begin(), existing.end(), normalized) != existing.end())
        {
            Console::info(TAG, "'%s' is already whitelisted", normalized.c_str());
            return true;
        }
        auto custom = loadCustomTrustedDomains();
        custom.push_back(normalized);
        if (!saveCustomTrustedDomains(custom))
        {
            Console::error(TAG, "Failed writing %s", customTrustedDomainsPath().string().c_str());
            return false;
        }
        Console::success("Whitelisted shared-instance domain '%s'", normalized.c_str());
        return true;
    }

    bool SharedInstanceClient::removeCustomTrustedDomain(const std::string& domain)
    {
        const std::string normalized = normalizeDomainRule(domain);
        if (normalized.empty())
            return false;
        auto custom = loadCustomTrustedDomains();
        const auto it = std::remove(custom.begin(), custom.end(), normalized);
        if (it == custom.end())
        {
            Console::warn(TAG, "'%s' is not in custom whitelisted domains (built-in entries live in shared_instance_client.h)",
                          normalized.c_str());
            return false;
        }
        custom.erase(it, custom.end());
        if (!saveCustomTrustedDomains(custom))
            return false;
        Console::success("Removed custom whitelisted domain '%s'", normalized.c_str());
        return true;
    }

    bool SharedInstanceClient::isTrustedUrl(const std::string& rawUrl)
    {
        std::string scheme, host;
        if (!extractSchemeAndHost(rawUrl, scheme, host) || scheme != "https" || host.empty())
            return false;

        for (const char* entry : kDefaultSharedTrustedDomains)
        {
            if (hostMatchesRule(host, normalizeDomainRule(entry)))
                return true;
        }
        for (const auto& rule : loadCustomTrustedDomains())
        {
            if (hostMatchesRule(host, rule))
                return true;
        }
        return false;
    }

    bool SharedInstanceClient::login(const std::string& token)
    {
        if (token.empty()) return false;
        HttpResponse response = request("GET", std::string(MODRINTH) + "/user", {}, token, {}, false);
        if (!response.ok)
        {
            Console::error(TAG, "Modrinth token validation failed: %s", response.error.c_str());
            return false;
        }
        try
        {
            json user = json::parse(response.body);
            const std::string userId = jsonString(user, "id");
            const std::string username = jsonString(user, "username");
            if (userId.empty()) return false;

            std::error_code ec;
            std::filesystem::create_directories(accountPath().parent_path(), ec);
            if (ec) return false;

            json account = {{"token", token}, {"userId", userId}, {"username", username}};
            std::ofstream output(accountPath(), std::ios::trunc);
            if (!output) return false;
            output << account.dump(4) << '\n';
            output.close();
            if (!output) return false;
#ifndef _WIN32
            if (::chmod(accountPath().c_str(), S_IRUSR | S_IWUSR) != 0)
            {
                std::filesystem::remove(accountPath(), ec);
                Console::error(TAG, "Could not restrict permissions on the Modrinth token file");
                return false;
            }
#endif
            Console::success("Signed in to Modrinth as %s", username.c_str());
            return true;
        }
        catch (...) { return false; }
    }

    bool SharedInstanceClient::logout()
    {
        std::error_code ec;
        std::filesystem::remove(accountPath(), ec);
        Console::success("Modrinth shared-instance session cleared");
        return !ec;
    }

    SharedAccountInfo SharedInstanceClient::getAccountInfo()
    {
        const json account = loadAccount();
        SharedAccountInfo info;
        const std::string token = jsonString(account, "token");
        info.userId = jsonString(account, "userId");
        info.username = jsonString(account, "username");
        info.signedIn = !token.empty() && !info.userId.empty();
        return info;
    }

    bool SharedInstanceClient::isAttached(const InstanceConfig& instance)
    {
        return getAttachmentInfo(instance).isAttached();
    }

    std::string SharedInstanceClient::role(const InstanceConfig& instance)
    {
        return getAttachmentInfo(instance).role;
    }

    SharedAttachmentInfo SharedInstanceClient::getAttachmentInfo(const InstanceConfig& instance)
    {
        const json attachment = loadAttachment(instance);
        SharedAttachmentInfo info;
        const std::string value = jsonString(attachment, "role");
        if (value == "owner" || value == "member")
        {
            info.role = value;
            info.remoteId = jsonString(attachment, "id");
            info.appliedVersion = jsonInt(attachment, "appliedVersion", -1);
        }
        return info;
    }

    std::optional<std::uint32_t> SharedInstanceClient::join(
        const std::string& inviteReference,
        InstanceManager& instances,
        const std::string& defaultPlayerName,
        int defaultMaxMemoryMb,
        const ConfirmJoinSharedCallback& confirmCallback,
        const SharedProgressCallback& progressCallback)
    {
        const std::string token = accessToken();
        if (token.empty())
        {
            Console::error(TAG, "Sign in first: shared login <Modrinth-token>");
            return std::nullopt;
        }
        const std::string inviteId = inviteIdFromReference(inviteReference);
        if (inviteId.empty())
        {
            Console::error(TAG, "Paste a Modrinth share invite URL or invite ID");
            return std::nullopt;
        }

        Console::step("Fetching shared-instance invite '%s'...", inviteId.c_str());
        emitProgress(progressCallback, 0.05f, "Fetching invite details...");

        auto invite = requestJson("GET", std::string(SERVICE) + "/invites/" + inviteId);
        if (!invite || !invite->is_object()) return std::nullopt;
        const std::string remoteId = jsonString(*invite, "instance_id");
        if (remoteId.empty())
        {
            Console::error(TAG, "Invite response did not contain an instance ID");
            return std::nullopt;
        }

        std::string instanceName = jsonString(*invite, "instance_name", "Shared instance");
        if (instanceName.empty()) instanceName = "Shared instance";

        Console::warn(TAG, "Shared instances are not reviewed by Modrinth. Only join packs from people you trust.");
        bool confirmed = false;
        if (confirmCallback)
            confirmed = confirmCallback(instanceName);
        else
        {
            std::cout << "Join '" << instanceName << "'? [y/N] ";
            std::string confirmation;
            std::getline(std::cin, confirmation);
            confirmed = !confirmation.empty() && (confirmation[0] == 'y' || confirmation[0] == 'Y');
        }
        if (!confirmed)
        {
            Console::info(TAG, "Invite declined");
            return std::nullopt;
        }

        Console::step("Accepting invite for '%s'...", instanceName.c_str());
        emitProgress(progressCallback, 0.12f, "Accepting invite...");

        HttpResponse accepted = request("POST",
            std::string(SERVICE) + "/instances/" + encodeUrl(remoteId) + "/invites/" + encodeUrl(inviteId),
            {}, token);
        if (!accepted.ok && !(accepted.status == 400 && accepted.error.find("already has access") != std::string::npos))
        {
            Console::error(TAG, "Could not accept the shared-instance invite: %s", accepted.error.c_str());
            return std::nullopt;
        }

        Console::step("Fetching latest shared version metadata...");
        emitProgress(progressCallback, 0.18f, "Fetching shared version metadata...");

        auto latest = getLatest(remoteId, token);
        if (!latest || !latest->is_object() || !jsonBool(*latest, "ready", true))
        {
            Console::error(TAG, "The shared instance has no ready version yet");
            return std::nullopt;
        }

        const std::string mc = jsonString(*latest, "game_version");
        const std::string loader = toLower(jsonString(*latest, "loader", "vanilla"));
        const std::string loaderVersion = jsonString(*latest, "loader_version", "latest");
        if (mc.empty()) return std::nullopt;
        if (loader != "vanilla" && loader != "fabric" && loader != "quilt" && loader != "forge")
        {
            Console::error(TAG, "This IRMH build cannot install the shared pack's '%s' loader yet", loader.c_str());
            return std::nullopt;
        }

        const auto loaderType = ModLoaderHandler::parseLoaderType(loader);
        const std::uint32_t localId = instances.createInstance(
            instanceName, mc, loaderType,
            loaderType == ModLoaderType::VANILLA || loaderVersion.empty() ? "latest" : loaderVersion,
            defaultPlayerName, defaultMaxMemoryMb);
        if (!localId) return std::nullopt;
        auto instance = instances.getInstanceById(localId);
        if (!instance) return std::nullopt;

        json attachment = {{"id", remoteId}, {"role", "member"}, {"appliedVersion", -1}, {"managedFiles", json::array()}};
        if (!saveAttachment(*instance, attachment)) return std::nullopt;

        Console::success("Joined shared instance '%s' as local instance #%u", instance->name.c_str(), localId);
        if (!sync(*instance, instances, progressCallback)) return std::nullopt;
        return localId;
    }

    bool SharedInstanceClient::create(const InstanceConfig& instance, const SharedProgressCallback& progressCallback)
    {
        const std::string token = accessToken();
        if (token.empty())
        {
            Console::error(TAG, "Sign in first: shared login <Modrinth-token>");
            return false;
        }
        if (isAttached(instance))
        {
            Console::error(TAG, "This instance is already attached to a shared instance");
            return false;
        }
        Console::step("Creating shared instance '%s' on Modrinth...", instance.name.c_str());
        emitProgress(progressCallback, 0.02f, "Creating shared instance...");

        auto created = requestJson("POST", std::string(SERVICE) + "/instances", {{"name", instance.name}}, token);
        if (!created || !created->is_object()) return false;
        const std::string id = jsonString(*created, "id", jsonString(*created, "instance_id"));
        if (id.empty()) return false;

        json attachment = {{"id", id}, {"role", "owner"}, {"appliedVersion", -1}, {"managedFiles", json::array()}};
        if (!saveAttachment(instance, attachment))
        {
            request("DELETE", std::string(SERVICE) + "/instances/" + encodeUrl(id), {}, token);
            return false;
        }
        return publish(instance, attachment, progressCallback);
    }

    bool SharedInstanceClient::push(const InstanceConfig& instance, const SharedProgressCallback& progressCallback)
    {
        json attachment = loadAttachment(instance);
        if (jsonString(attachment, "role") != "owner")
        {
            Console::error(TAG, "Only the owner can publish shared-instance updates");
            return false;
        }
        Console::section("Publishing shared instance '%s'", instance.name.c_str());
        if (!publish(instance, attachment, progressCallback)) return false;
        Console::success("Shared instance published at version %d", jsonInt(attachment, "appliedVersion", -1));
        return true;
    }

    std::optional<std::string> SharedInstanceClient::invite(const InstanceConfig& instance)
    {
        const json attachment = loadAttachment(instance);
        if (jsonString(attachment, "role") != "owner")
        {
            Console::error(TAG, "Only the owner can create shared-instance invites");
            return std::nullopt;
        }
        const std::string token = accessToken();
        if (token.empty())
        {
            Console::error(TAG, "Sign in first: shared login <Modrinth-token>");
            return std::nullopt;
        }
        const std::string id = jsonString(attachment, "id");
        if (id.empty()) return std::nullopt;

        auto response = requestJson("POST",
            std::string(SERVICE) + "/instances/" + encodeUrl(id) + "/invites",
            {{"max_age", 604800}, {"max_uses", 0}}, token);
        if (!response || !response->is_object()) return std::nullopt;

        const std::string inviteId = jsonString(*response, "id",
            jsonString(*response, "invite_id", jsonString(*response, "code")));
        if (inviteId.empty())
        {
            Console::error(TAG, "The shared service did not return an invite ID");
            return std::nullopt;
        }
        const std::string inviteUrl = "https://modrinth.com/share/" + inviteId;
        Console::success("Invite created (expires in 7 days; unlimited uses)");
        Console::plain("  %s", inviteUrl.c_str());
        return inviteUrl;
    }

    bool SharedInstanceClient::sync(InstanceConfig& instance, InstanceManager& instances,
                                    const SharedProgressCallback& progressCallback)
    {
        json attachment = loadAttachment(instance);
        const std::string id = jsonString(attachment, "id");
        const std::string role = jsonString(attachment, "role");
        if (id.empty() || role != "member") return role == "owner";

        const std::string token = accessToken();
        if (token.empty())
        {
            Console::warn(TAG, "This shared instance is linked, but no Modrinth session is configured");
            return false;
        }

        Console::step("Checking remote version for '%s'...", instance.name.c_str());
        emitProgress(progressCallback, 0.05f, "Checking remote version...");

        auto latest = getLatest(id, token);
        if (!latest || !latest->is_object()) return false;
        if (!jsonBool(*latest, "ready", true))
        {
            Console::warn(TAG, "The owner's latest version is still uploading; the installed version was kept");
            return false;
        }

        const int remoteVersion = jsonInt(*latest, "version", -1);
        if (remoteVersion < 0)
        {
            Console::error(TAG, "The shared service returned an invalid version number");
            return false;
        }
        if (remoteVersion == jsonInt(attachment, "appliedVersion", -1))
        {
            Console::info(TAG, "Shared instance is already up to date (v%d)", remoteVersion);
            emitProgress(progressCallback, 1.0f, "Shared instance is already up to date.");
            return true;
        }

        std::vector<std::string> versionIds;
        if (latest->contains("modrinth_ids") && (*latest)["modrinth_ids"].is_array())
        {
            for (const auto& value : (*latest)["modrinth_ids"])
                if (value.is_string()) versionIds.push_back(value.get<std::string>());
        }

        if (!versionIds.empty())
        {
            Console::step("Resolving %zu Modrinth file(s)...", versionIds.size());
            emitProgress(progressCallback, 0.12f, "Resolving Modrinth metadata...");
        }

        json resolvedVersions = json::array();
        for (std::size_t offset = 0; offset < versionIds.size(); offset += 100)
        {
            json chunk = json::array();
            for (std::size_t i = offset; i < std::min(offset + 100, versionIds.size()); ++i)
                chunk.push_back(versionIds[i]);
            auto response = requestJson("GET", std::string(MODRINTH) + "/versions?ids=" + encodeUrl(chunk.dump()));
            if (!response || !response->is_array()) return false;
            for (const auto& value : *response) resolvedVersions.push_back(value);
        }

        std::set<std::string> projectIdSet;
        for (const auto& version : resolvedVersions)
        {
            const std::string pid = jsonString(version, "project_id");
            if (!pid.empty()) projectIdSet.insert(pid);
        }

        std::vector<std::string> projectIds(projectIdSet.begin(), projectIdSet.end());
        json projectTypes = json::object();
        for (std::size_t offset = 0; offset < projectIds.size(); offset += 100)
        {
            json chunk = json::array();
            for (std::size_t i = offset; i < std::min(offset + 100, projectIds.size()); ++i)
                chunk.push_back(projectIds[i]);
            auto projects = requestJson("GET", std::string(MODRINTH) + "/projects?ids=" + encodeUrl(chunk.dump()));
            if (!projects || !projects->is_array()) return false;
            for (const auto& project : *projects)
            {
                const std::string pid = jsonString(project, "id");
                if (!pid.empty()) projectTypes[pid] = jsonString(project, "project_type", "mod");
            }
        }

        struct Target
        {
            std::string relative, localRelative, url, sha1, source;
            std::uintmax_t size = 0;
        };

        std::vector<Target> targets;
        const std::string loader = toLower(jsonString(*latest, "loader", "vanilla"));
        if (loader != "vanilla" && loader != "fabric" && loader != "quilt" && loader != "forge")
        {
            Console::error(TAG, "This IRMH build cannot install the shared pack's '%s' loader yet", loader.c_str());
            return false;
        }

        for (const auto& version : resolvedVersions)
        {
            if (!version.contains("files") || !version["files"].is_array() || version["files"].empty()) continue;
            const json* primary = &version["files"][0];
            for (const auto& file : version["files"])
                if (jsonBool(file, "primary", false)) { primary = &file; break; }

            const std::string filename = jsonString(*primary, "filename");
            const std::string url = jsonString(*primary, "url");
            if (filename.empty() || filename == "." || filename == ".." ||
                filename.find('/') != std::string::npos || filename.find('\\') != std::string::npos)
            {
                Console::error(TAG, "The shared version contains an unsafe Modrinth filename");
                return false;
            }
            const std::string pid = jsonString(version, "project_id");
            const std::string relative = folderForType(jsonString(projectTypes, pid.c_str(), "mod")) + "/" + filename;
            if (!safeRelativePath(relative) || !trustedDownloadUrl(url))
            {
                Console::error(TAG, "The shared version contains an unsafe file path or URL (%s -> %s)",
                               relative.c_str(), url.c_str());
                return false;
            }
            std::string sha1;
            if (primary->contains("hashes") && (*primary)["hashes"].is_object())
                sha1 = jsonString((*primary)["hashes"], "sha1");
            targets.push_back({relative, relative, url, sha1, "modrinth", jsonUint(*primary, "size", 0)});
        }

        if (latest->contains("external_files") && (*latest)["external_files"].is_array())
        {
            for (const auto& ext : (*latest)["external_files"])
            {
                const std::string filename = jsonString(ext, "file_name");
                const std::string fileType = jsonString(ext, "file_type");
                if (filename == "portal-share-meta.json" || fileType == "configs") continue;
                if (fileType != "mod" && fileType != "resourcepack" && fileType != "shader" && fileType != "datapack")
                {
                    Console::error(TAG, "Unsupported shared file type: %s", fileType.c_str());
                    return false;
                }
                if (filename.empty() || filename == "." || filename == ".." ||
                    filename.find('/') != std::string::npos || filename.find('\\') != std::string::npos)
                {
                    Console::error(TAG, "The shared version contains an unsafe external filename");
                    return false;
                }
                const std::string relative = folderForType(fileType) + "/" + filename;
                const std::string url = jsonString(ext, "url", jsonString(ext, "download_url"));
                if (!safeRelativePath(relative) || !trustedDownloadUrl(url))
                {
                    Console::error(TAG, "The shared version contains an unsafe external path or URL (%s -> %s)",
                                   relative.c_str(), url.c_str());
                    return false;
                }
                const std::uintmax_t fileSize = ext.contains("file_size")
                    ? jsonUint(ext, "file_size", 0) : jsonUint(ext, "size", 0);
                targets.push_back({relative, relative, url, "", "external", fileSize});
            }
        }

        std::map<std::string, json> previous;
        if (attachment.contains("managedFiles") && attachment["managedFiles"].is_array())
        {
            for (const auto& file : attachment["managedFiles"])
            {
                const std::string relative = jsonString(file, "rel");
                if (safeRelativePath(relative)) previous[relative] = file;
            }
        }

        std::set<std::string> targetPaths;
        for (auto& target : targets)
        {
            const auto normalPath = instance.gameDirectory / target.relative;
            const auto disabledRelative = target.relative + ".disabled";
            const auto disabledPath = instance.gameDirectory / disabledRelative;
            std::error_code existsEc;
            if (!std::filesystem::exists(normalPath, existsEc) && target.relative.ends_with(".jar") &&
                std::filesystem::exists(disabledPath, existsEc) &&
                (previous.contains(target.relative) || previous.contains(disabledRelative)))
            {
                target.localRelative = disabledRelative;
            }
            if (!safeManagedPath(instance.gameDirectory, target.localRelative) ||
                !targetPaths.insert(target.localRelative).second)
            {
                Console::error(TAG, "Duplicate or unsafe managed path: %s", target.localRelative.c_str());
                return false;
            }
            targetPaths.insert(target.relative);

            const auto destination = instance.gameDirectory / target.localRelative;
            const auto old = previous.find(target.localRelative) != previous.end()
                ? previous.find(target.localRelative) : previous.find(target.relative);
            std::error_code ec;
            if (std::filesystem::exists(destination, ec))
            {
                if (old == previous.end())
                {
                    Console::error(TAG, "Shared file '%s' collides with a local file. Move or rename it first.",
                                   target.localRelative.c_str());
                    return false;
                }
                if (!matchesRecordedFile(destination, old->second))
                {
                    Console::error(TAG, "Shared file '%s' was changed locally. Move it aside before syncing.",
                                   target.localRelative.c_str());
                    return false;
                }
            }
        }

        const auto staging = StorageHandler::getCachePath() /
            ("shared-" + std::to_string(instance.id) + "-" + std::to_string(remoteVersion));
        std::error_code ec;
        std::filesystem::remove_all(staging, ec);
        ec.clear();
        std::filesystem::create_directories(staging / "ready", ec);
        if (ec) { Console::error(TAG, "Could not create staging directory: %s", ec.message().c_str()); return false; }

        auto fail = [&](const std::string& message) {
            Console::error(TAG, "%s", message.c_str());
            std::error_code cEc;
            std::filesystem::remove_all(staging, cEc);
            return false;
        };

        struct StagedTarget
        {
            std::string relative, sha1, source;
            std::filesystem::path stagedPath;
            std::uintmax_t size = 0;
            bool alreadyCurrent = false;
        };
        std::vector<StagedTarget> stagedTargets;
        stagedTargets.reserve(targets.size());

        std::size_t pendingDownloads = 0;
        for (const auto& target : targets)
        {
            const auto destination = instance.gameDirectory / target.localRelative;
            const auto old = previous.find(target.localRelative) != previous.end()
                ? previous.find(target.localRelative) : previous.find(target.relative);
            ec.clear();
            const bool isCurrent = old != previous.end() && std::filesystem::exists(destination, ec) &&
                !target.sha1.empty() && hashFile(destination, EVP_sha1()) == target.sha1;
            if (!isCurrent)
                ++pendingDownloads;
        }

        Console::section("Updating shared instance to version %d (%zu to download, %zu cached)",
                         remoteVersion, pendingDownloads, targets.size() - pendingDownloads);

        std::size_t downloadIndex = 0;
        for (std::size_t i = 0; i < targets.size(); ++i)
        {
            const auto& target = targets[i];
            const auto destination = instance.gameDirectory / target.localRelative;
            const auto old = previous.find(target.localRelative) != previous.end()
                ? previous.find(target.localRelative) : previous.find(target.relative);

            StagedTarget staged;
            staged.relative = target.localRelative;
            staged.source = target.source;

            ec.clear();
            if (old != previous.end() && std::filesystem::exists(destination, ec) &&
                !target.sha1.empty() && hashFile(destination, EVP_sha1()) == target.sha1)
            {
                staged.sha1 = target.sha1;
                staged.size = std::filesystem::file_size(destination, ec);
                staged.alreadyCurrent = true;
                stagedTargets.push_back(std::move(staged));
                continue;
            }

            ++downloadIndex;
            const std::string displayName = std::filesystem::path(target.relative).filename().string();
            const std::string sizeText = target.size > 0 ? (" (" + formatBytes(target.size) + ")") : "";
            Console::step("[%zu/%zu] Downloading %s%s...",
                          downloadIndex, pendingDownloads, target.relative.c_str(), sizeText.c_str());

            const float base = pendingDownloads > 0
                ? (0.20f + 0.70f * (static_cast<float>(downloadIndex - 1) / static_cast<float>(pendingDownloads)))
                : 0.90f;
            const float span = pendingDownloads > 0 ? (0.70f / static_cast<float>(pendingDownloads)) : 0.0f;
            emitProgress(progressCallback, base,
                         "[" + std::to_string(downloadIndex) + "/" + std::to_string(pendingDownloads) + "] Downloading " + displayName + "...");

            auto onByteProgress = [&](std::uintmax_t current, std::uintmax_t total) {
                const float frac = total > 0 ? std::clamp(static_cast<float>(current) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
                const int pct = static_cast<int>(frac * 100.0f);
                emitProgress(progressCallback, base + span * frac,
                             "[" + std::to_string(downloadIndex) + "/" + std::to_string(pendingDownloads) + "] " +
                             displayName + " (" + std::to_string(pct) + "%)");
            };

            staged.stagedPath = staging / "ready" / std::to_string(i);
            const std::string dlToken = target.source == "external" ? token : std::string{};
            if (!downloadTo(target.url, staged.stagedPath, dlToken, target.sha1, target.size, onByteProgress))
                return fail("Could not download and verify shared file: " + target.relative);
            staged.sha1 = hashFile(staged.stagedPath, EVP_sha1());
            ec.clear();
            staged.size = std::filesystem::file_size(staged.stagedPath, ec);
            if (ec || staged.sha1.empty())
                return fail("Could not verify downloaded shared file: " + target.relative);
            stagedTargets.push_back(std::move(staged));
        }

        struct FileMove { std::filesystem::path destination, backup; bool installed = false, hadOriginal = false; };
        std::vector<FileMove> moves;
        auto rollback = [&]() {
            for (auto it = moves.rbegin(); it != moves.rend(); ++it)
            {
                std::error_code rEc;
                if (it->installed) std::filesystem::remove(it->destination, rEc);
                rEc.clear();
                if (it->hadOriginal) moveFile(it->backup, it->destination, rEc);
            }
            std::error_code cEc;
            std::filesystem::remove_all(staging, cEc);
        };

        Console::step("Applying staged files to instance directory...");
        emitProgress(progressCallback, 0.94f, "Applying updated files...");

        for (std::size_t i = 0; i < stagedTargets.size(); ++i)
        {
            auto& staged = stagedTargets[i];
            if (staged.alreadyCurrent) continue;
            const auto destination = instance.gameDirectory / staged.relative;
            const auto backup = staging / "backup" / std::to_string(i);
            ec.clear();
            std::filesystem::create_directories(destination.parent_path(), ec);
            if (ec) { rollback(); return false; }
            std::filesystem::create_directories(backup.parent_path(), ec);
            if (ec) { rollback(); return false; }

            FileMove move{destination, backup, false, false};
            if (std::filesystem::exists(destination, ec))
            {
                if (!moveFile(destination, backup, ec))
                {
                    rollback();
                    return fail("Could not back up existing shared file: " + staged.relative);
                }
                move.hadOriginal = true;
            }
            if (!moveFile(staged.stagedPath, destination, ec))
            {
                moves.push_back(std::move(move));
                rollback();
                return fail("Could not install shared file: " + staged.relative);
            }
            move.installed = true;
            moves.push_back(std::move(move));
        }

        json managed = json::array();
        for (const auto& s : stagedTargets)
            managed.push_back({{"rel", s.relative}, {"sha1", s.sha1}, {"size", s.size}, {"source", s.source}});

        std::size_t obsoleteIndex = 0;
        for (const auto& [relative, metadata] : previous)
        {
            if (targetPaths.contains(relative) || !safeManagedPath(instance.gameDirectory, relative)) continue;
            ec.clear();
            auto obsoletePath = instance.gameDirectory / relative;
            if (!std::filesystem::exists(obsoletePath, ec) && relative.ends_with(".jar") &&
                std::filesystem::exists(instance.gameDirectory / (relative + ".disabled"), ec))
                obsoletePath = instance.gameDirectory / (relative + ".disabled");
            ec.clear();
            if (!std::filesystem::exists(obsoletePath, ec)) continue;
            if (!matchesRecordedFile(obsoletePath, metadata))
            {
                Console::warn(TAG, "Keeping locally modified file: %s", obsoletePath.filename().string().c_str());
                continue;
            }
            const auto backup = staging / "backup" / ("obsolete-" + std::to_string(obsoleteIndex++));
            ec.clear();
            std::filesystem::create_directories(backup.parent_path(), ec);
            if (ec) { rollback(); return false; }
            if (!moveFile(obsoletePath, backup, ec))
            {
                ec.clear();
                managed.push_back(metadata);
                continue;
            }
            moves.push_back({obsoletePath, backup, false, true});
        }

        InstanceConfig updated = instance;
        updated.minecraftVersion = jsonString(*latest, "game_version", instance.minecraftVersion);
        updated.loaderType = ModLoaderHandler::parseLoaderType(loader);
        const std::string remoteLoaderVer = jsonString(*latest, "loader_version", "latest");
        updated.loaderVersion = (updated.loaderType == ModLoaderType::VANILLA || remoteLoaderVer.empty())
            ? "latest" : remoteLoaderVer;

        if (!instances.saveInstance(updated))
        {
            rollback();
            Console::error(TAG, "Could not save the shared instance's Minecraft/loader version");
            return false;
        }
        attachment["managedFiles"] = managed;
        attachment["appliedVersion"] = remoteVersion;
        if (!saveAttachment(updated, attachment))
        {
            instances.saveInstance(instance);
            rollback();
            Console::error(TAG, "Could not save shared-instance metadata; update rolled back");
            return false;
        }

        instances.loadAll();
        if (auto refreshed = instances.getInstanceById(instance.id))
            instance = *refreshed;
        std::filesystem::remove_all(staging, ec);
        emitProgress(progressCallback, 1.0f, "Shared instance updated to v" + std::to_string(remoteVersion) + ".");
        Console::success("Shared instance updated. Local mods and launcher settings were preserved.");
        return true;
    }
}
