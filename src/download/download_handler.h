#ifndef IRMH_DOWNLOAD_HANDLER_H
#define IRMH_DOWNLOAD_HANDLER_H

#include "download.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace irmh
{
    struct DownloadRequest
    {
        std::string url;
        std::filesystem::path destination;
        bool overwriteExisting = false;
    };

    class DownloadHandler
    {
    public:
        using BatchProgressCallback = std::function<void(
            const std::string& batchLabel,
            std::size_t completed,
            std::size_t total
        )>;

        explicit DownloadHandler(std::size_t workerCount = 8);
        ~DownloadHandler();

        DownloadHandler(const DownloadHandler&) = delete;
        DownloadHandler& operator=(const DownloadHandler&) = delete;

        void setBatchProgressCallback(BatchProgressCallback callback);

        std::shared_ptr<Download> addDownload(
            std::string url,
            std::filesystem::path destination
        );

        bool downloadBatchAndWait(
            const std::vector<DownloadRequest>& requests,
            const std::string& batchLabel
        );

        std::optional<nlohmann::json> fetchJson(
            const std::string& url,
            const std::filesystem::path& cacheDestination,
            bool forceRefresh = false
        );

        void shutdown();

    private:
        std::vector<std::thread> _workers;
        std::deque<std::shared_ptr<Download>> _queue;

        std::mutex _queueMutex;
        std::condition_variable _condition;
        std::mutex _callbackMutex;
        BatchProgressCallback _progressCallback;

        bool _stopping = false;
        std::once_flag _shutdownFlag;

        void enqueue(std::shared_ptr<Download> download);
        void worker();
    };
}

#endif
