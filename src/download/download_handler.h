#ifndef IRMH_DOWNLOAD_HANDLER_H
#define IRMH_DOWNLOAD_HANDLER_H

#include "download.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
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
    enum class IntegrityMode
    {
        NONE, // Legacy: existence + size > 0 only
        FAST, // Pre-launch: existence + expectedSize + ZIP/JAR structure check
        FULL  // Repair: parallel SHA-1 + expectedSize + ZIP/JAR structure check
    };

    struct IntegrityReport
    {
        std::size_t checkedCount = 0;
        std::size_t validCount = 0;
        std::size_t missingCount = 0;
        std::size_t corruptedCount = 0;
        std::size_t repairedCount = 0;
        std::size_t failedCount = 0;

        void merge(const IntegrityReport& other)
        {
            checkedCount += other.checkedCount;
            validCount += other.validCount;
            missingCount += other.missingCount;
            corruptedCount += other.corruptedCount;
            repairedCount += other.repairedCount;
            failedCount += other.failedCount;
        }
    };

    struct DownloadRequest
    {
        std::string url;
        std::filesystem::path destination;
        bool overwriteExisting = false;
        std::string expectedSha1;
        std::uintmax_t expectedSize = 0;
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
            const std::string& batchLabel,
            IntegrityMode integrityMode = IntegrityMode::NONE,
            IntegrityReport* outReport = nullptr
        );

        std::optional<nlohmann::json> fetchJson(
            const std::string& url,
            const std::filesystem::path& cacheDestination,
            bool forceRefresh = false,
            const std::string& expectedSha1 = ""
        );

        static std::optional<std::string> computeFileSha1(const std::filesystem::path& path);
        static bool isValidZipArchive(const std::filesystem::path& path);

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
