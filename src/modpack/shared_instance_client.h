#ifndef IRMH_SHARED_INSTANCE_CLIENT_H
#define IRMH_SHARED_INSTANCE_CLIENT_H

#include "download/download_handler.h"
#include "instance/instance_manager.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    // =========================================================================
    // Trusted Download / Upload Domains for Modrinth Shared Instances
    //
    // - Exact host:      "modrinth.com"
    // - Subdomain suffix: ".t3.storage.dev" (matches *.t3.storage.dev)
    //
    // Additional hosts can also be added without recompiling via:
    //   irmh_data/shared_trusted_domains.txt  (one domain or .suffix per line)
    //   or CLI: shared domains add <domain>
    // =========================================================================
    inline constexpr std::array<const char*, 4> kDefaultSharedTrustedDomains = {
        "modrinth.com",
        ".modrinth.com",
        ".t3.storage.dev",
        ".r2.cloudflarestorage.com"
    };

    struct SharedAccountInfo
    {
        bool signedIn = false;
        std::string userId;
        std::string username;
    };

    struct SharedAttachmentInfo
    {
        std::string remoteId;
        std::string role; // "", "owner", or "member"
        int appliedVersion = -1;

        bool isAttached() const { return !role.empty(); }
    };

    using ConfirmJoinSharedCallback = std::function<bool(const std::string& instanceName)>;
    using SharedProgressCallback = std::function<void(float progress, const std::string& status)>;

    class SharedInstanceClient
    {
    public:
        explicit SharedInstanceClient(DownloadHandler& downloads);

        bool login(const std::string& token);
        bool logout();
        static SharedAccountInfo getAccountInfo();

        static std::vector<std::string> listTrustedDomains();
        static bool addCustomTrustedDomain(const std::string& domain);
        static bool removeCustomTrustedDomain(const std::string& domain);
        static bool isTrustedUrl(const std::string& rawUrl);

        std::optional<std::uint32_t> join(
            const std::string& inviteReference,
            InstanceManager& instances,
            const std::string& defaultPlayerName,
            int defaultMaxMemoryMb,
            const ConfirmJoinSharedCallback& confirmCallback = nullptr,
            const SharedProgressCallback& progressCallback = nullptr
        );
        bool create(
            const InstanceConfig& instance,
            const SharedProgressCallback& progressCallback = nullptr
        );
        bool push(
            const InstanceConfig& instance,
            const SharedProgressCallback& progressCallback = nullptr
        );
        std::optional<std::string> invite(const InstanceConfig& instance);
        bool sync(
            InstanceConfig& instance,
            InstanceManager& instances,
            const SharedProgressCallback& progressCallback = nullptr
        );

        static bool isAttached(const InstanceConfig& instance);
        static std::string role(const InstanceConfig& instance);
        static SharedAttachmentInfo getAttachmentInfo(const InstanceConfig& instance);

    private:
        DownloadHandler& _downloads;
    };
}

#endif
