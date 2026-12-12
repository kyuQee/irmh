#ifndef IRMH_MODRINTH_CLIENT_H
#define IRMH_MODRINTH_CLIENT_H

#include "download/download_handler.h"
#include "instance/instance_manager.h"

#include <optional>
#include <string>
#include <vector>

namespace irmh
{
    struct ModrinthSearchHit
    {
        std::string projectId;
        std::string slug;
        std::string title;
        std::string description;
        std::string projectType;
        std::string author;
        std::uint64_t downloads = 0;
    };

    class ModrinthClient
    {
    public:
        explicit ModrinthClient(DownloadHandler& downloadHandler);

        std::vector<ModrinthSearchHit> searchProjects(
            const std::string& query,
            const std::string& projectTypeFilter = "",
            std::size_t limit = 10
        );

        bool installModIntoInstance(
            const ModrinthSearchHit& project,
            const InstanceConfig& instance
        );

        std::optional<std::filesystem::path> downloadModpackFile(
            const ModrinthSearchHit& project
        );

    private:
        DownloadHandler& _downloadHandler;

        static std::string urlEncode(const std::string& value);
    };
}

#endif
