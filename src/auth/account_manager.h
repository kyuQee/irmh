#ifndef IRMH_ACCOUNT_MANAGER_H
#define IRMH_ACCOUNT_MANAGER_H

#include "download/download_handler.h"

#include <filesystem>
#include <optional>
#include <string>

namespace irmh
{
    struct AuthAccount
    {
        std::string accountType = "offline"; // "offline" or "custom"
        std::string authServerUrl;
        std::string username = "Player";
        std::string email;
        std::string uuid;
        std::string accessToken = "0";
        std::string clientToken;

        bool isCustomAuth() const { return accountType == "custom" && !authServerUrl.empty(); }
    };

    class AccountManager
    {
    public:
        static std::optional<AuthAccount> loadActiveAccount();
        static bool saveActiveAccount(const AuthAccount& account);
        static bool clearActiveAccount();

        static std::optional<AuthAccount> loginCustomYggdrasil(
            const std::string& authServerUrl,
            const std::string& email,
            const std::string& password
        );

        static std::optional<std::filesystem::path> ensureAuthlibInjectorInstalled(
            DownloadHandler& downloadHandler
        );

        static std::string normalizeServerUrl(const std::string& rawUrl);

    private:
        static std::filesystem::path getActiveAccountFilePath();
    };
}

#endif
