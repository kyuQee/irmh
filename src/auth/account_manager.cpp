#include "account_manager.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"

#include <algorithm>
#include <cctype>
#include <curl/curl.h>
#include <fstream>
#include <nlohmann/json.hpp>

namespace
{
    constexpr const char* TAG = "AccountManager";
    constexpr const char* AUTHLIB_INJECTOR_URL =
        "https://github.com/yushijinhun/authlib-injector/releases/download/v1.2.8/authlib-injector-1.2.8.jar";

    std::size_t curlWriteToString(void* contents, std::size_t size, std::size_t nmemb, void* userPointer)
    {
        std::size_t totalBytes = size * nmemb;
        auto* responseBuffer = static_cast<std::string*>(userPointer);
        responseBuffer->append(static_cast<char*>(contents), totalBytes);
        return totalBytes;
    }

    std::size_t curlHeaderCallback(char* buffer, std::size_t size, std::size_t nitems, void* userPointer)
    {
        std::size_t totalBytes = size * nitems;
        std::string headerLine(buffer, totalBytes);
        std::string lowerLine = headerLine;
        std::transform(lowerLine.begin(), lowerLine.end(), lowerLine.begin(), ::tolower);

        constexpr const char* ALI_PREFIX = "x-authlib-injector-api-location:";
        if (lowerLine.rfind(ALI_PREFIX, 0) == 0)
        {
            std::string value = headerLine.substr(std::char_traits<char>::length(ALI_PREFIX));
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                value.erase(value.begin());
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' '))
                value.pop_back();

            *static_cast<std::string*>(userPointer) = value;
        }
        return totalBytes;
    }

    std::string resolveAliApiRoot(const std::string& baseUrl)
    {
        CURL* curl = curl_easy_init();
        if (!curl)
            return baseUrl;

        std::string aliLocation;
        std::string discardBody;
        curl_easy_setopt(curl, CURLOPT_URL, baseUrl.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "irmh-launcher/1.0");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curlHeaderCallback);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &aliLocation);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &discardBody);

        curl_easy_perform(curl);
        curl_easy_cleanup(curl);

        if (aliLocation.empty())
            return baseUrl;

        while (!aliLocation.empty() && aliLocation.back() == '/')
            aliLocation.pop_back();

        if (aliLocation.rfind("http://", 0) == 0 || aliLocation.rfind("https://", 0) == 0)
            return aliLocation;

        if (!aliLocation.empty() && aliLocation.front() == '/')
            return baseUrl + aliLocation;

        return baseUrl + "/" + aliLocation;
    }

    struct HttpPostResult
    {
        CURLcode curlCode = CURLE_FAILED_INIT;
        long httpStatus = 0;
        std::string body;
    };

    HttpPostResult postJson(const std::string& url, const std::string& requestBody)
    {
        HttpPostResult result;
        CURL* curl = curl_easy_init();
        if (!curl)
            return result;

        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, "Accept: application/json");

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "irmh-launcher/1.0");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, requestBody.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(requestBody.size()));
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);

        result.curlCode = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.httpStatus);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return result;
    }

    std::string formatDashedUuid(const std::string& rawUuid)
    {
        if (rawUuid.size() != 32)
            return rawUuid;

        return rawUuid.substr(0, 8) + "-" +
               rawUuid.substr(8, 4) + "-" +
               rawUuid.substr(12, 4) + "-" +
               rawUuid.substr(16, 4) + "-" +
               rawUuid.substr(20, 12);
    }
}

namespace irmh
{
    std::filesystem::path AccountManager::getActiveAccountFilePath()
    {
        return StorageHandler::getAccountsPath() / "active_account.json";
    }

    std::string AccountManager::normalizeServerUrl(const std::string& rawUrl)
    {
        std::string url = rawUrl;
        while (!url.empty() && url.back() == '/')
            url.pop_back();

        if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)
            url = "https://" + url;

        return url;
    }

    std::optional<AuthAccount> AccountManager::loadActiveAccount()
    {
        std::filesystem::path accountFile = getActiveAccountFilePath();
        if (!std::filesystem::exists(accountFile))
            return std::nullopt;

        std::ifstream inputFile(accountFile);
        if (!inputFile.is_open())
            return std::nullopt;

        try
        {
            nlohmann::json json;
            inputFile >> json;

            AuthAccount account;
            account.accountType = json.value("accountType", "offline");
            account.authServerUrl = json.value("authServerUrl", "");
            account.username = json.value("username", "Player");
            account.email = json.value("email", "");
            account.uuid = json.value("uuid", "");
            account.accessToken = json.value("accessToken", "0");
            account.clientToken = json.value("clientToken", "");
            return account;
        }
        catch (const std::exception& error)
        {
            Console::error(TAG, "Failed to parse active account: %s", error.what());
            return std::nullopt;
        }
    }

    bool AccountManager::saveActiveAccount(const AuthAccount& account)
    {
        nlohmann::json json = {
            {"accountType", account.accountType},
            {"authServerUrl", account.authServerUrl},
            {"username", account.username},
            {"email", account.email},
            {"uuid", account.uuid},
            {"accessToken", account.accessToken},
            {"clientToken", account.clientToken}
        };

        std::ofstream outputFile(getActiveAccountFilePath());
        if (!outputFile.is_open())
        {
            Console::error(TAG, "Failed to write active account file");
            return false;
        }

        outputFile << json.dump(4) << '\n';
        return true;
    }

    bool AccountManager::clearActiveAccount()
    {
        std::error_code errorCode;
        std::filesystem::remove(getActiveAccountFilePath(), errorCode);
        return !errorCode;
    }

    std::optional<AuthAccount> AccountManager::loginCustomYggdrasil(
        const std::string& authServerUrl,
        const std::string& email,
        const std::string& password)
    {
        std::string normalizedServer = normalizeServerUrl(authServerUrl);
        std::string resolvedRoot = resolveAliApiRoot(normalizedServer);
        if (resolvedRoot != normalizedServer)
            Console::info(TAG, "Discovered Yggdrasil API root: %s", resolvedRoot.c_str());

        nlohmann::json requestPayload = {
            {"agent", {{"name", "Minecraft"}, {"version", 1}}},
            {"username", email},
            {"password", password},
            {"requestUser", true}
        };
        std::string requestBody = requestPayload.dump();

        // Try /authserver/authenticate first; fallback to /authenticate on 404
        std::string endpointUrl = resolvedRoot + "/authserver/authenticate";
        HttpPostResult response = postJson(endpointUrl, requestBody);

        if (response.curlCode == CURLE_OK && response.httpStatus == 404)
        {
            std::string fallbackUrl = resolvedRoot + "/authenticate";
            Console::debug(TAG, "404 at %s, retrying %s", endpointUrl.c_str(), fallbackUrl.c_str());
            endpointUrl = fallbackUrl;
            response = postJson(endpointUrl, requestBody);
        }

        if (response.curlCode != CURLE_OK)
        {
            Console::error(TAG, "Auth request failed (%s): %s",
                           endpointUrl.c_str(), curl_easy_strerror(response.curlCode));
            return std::nullopt;
        }

        try
        {
            nlohmann::json responseJson = nlohmann::json::parse(response.body);

            if (response.httpStatus < 200 || response.httpStatus >= 300)
            {
                std::string errMsg = responseJson.value("errorMessage", "Authentication rejected");
                Console::error(TAG, "Auth server returned HTTP %ld: %s", response.httpStatus, errMsg.c_str());
                return std::nullopt;
            }

            if (!responseJson.contains("accessToken") || !responseJson.contains("selectedProfile"))
            {
                Console::error(TAG, "Auth response missing accessToken or selectedProfile");
                return std::nullopt;
            }

            AuthAccount account;
            account.accountType = "custom";
            account.authServerUrl = resolvedRoot;
            account.email = email;
            account.accessToken = responseJson["accessToken"].get<std::string>();
            account.clientToken = responseJson.value("clientToken", "");
            account.username = responseJson["selectedProfile"]["name"].get<std::string>();
            account.uuid = formatDashedUuid(responseJson["selectedProfile"]["id"].get<std::string>());

            saveActiveAccount(account);
            Console::success("Logged in as '%s' via %s", account.username.c_str(), resolvedRoot.c_str());
            return account;
        }
        catch (const std::exception& error)
        {
            Console::error(TAG, "HTTP %ld from %s (non-JSON response: %s)",
                           response.httpStatus, endpointUrl.c_str(), error.what());
            return std::nullopt;
        }
    }

    std::optional<std::filesystem::path> AccountManager::ensureAuthlibInjectorInstalled(
        DownloadHandler& downloadHandler)
    {
        std::filesystem::path jarPath =
            StorageHandler::getRuntimePath() / "authlib-injector-1.2.8.jar";

        if (std::filesystem::exists(jarPath) && std::filesystem::file_size(jarPath) > 0)
            return jarPath;

        Console::step("Downloading authlib-injector for legacy Minecraft version...");
        bool ok = downloadHandler.downloadBatchAndWait(
            {{AUTHLIB_INJECTOR_URL, jarPath, false}},
            "authlib-injector"
        );

        if (!ok)
        {
            Console::error(TAG, "Failed to download authlib-injector");
            return std::nullopt;
        }

        return jarPath;
    }
}
