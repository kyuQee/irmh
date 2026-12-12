#include "download_handler.h"

#include <algorithm>
#include <curl/curl.h>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "cli/cli_handler.h"

namespace
{
    constexpr const char* TAG = "DownloadHandler";
    constexpr std::size_t PROGRESS_REPORT_STEP = 25;

    struct CurlCleaner
    {
        void operator()(CURL* handle) const noexcept
        {
            if (handle)
                curl_easy_cleanup(handle);
        }
    };

    using UniqueCurl = std::unique_ptr<CURL, CurlCleaner>;

    bool isCached(const std::filesystem::path& path, bool overwriteExisting)
    {
        if (overwriteExisting)
            return false;

        std::error_code ec;
        return std::filesystem::exists(path, ec) &&
               std::filesystem::file_size(path, ec) > 0;
    }

    struct BatchTracker
    {
        std::string label;
        irmh::DownloadHandler::BatchProgressCallback onProgress;
        std::size_t total = 0;
        std::size_t completed = 0;
        std::size_t failed = 0;
        std::mutex mutex;
        std::condition_variable condition;

        void record(irmh::DownloadStatus status)
        {
            std::size_t currentCompleted = 0;
            std::size_t currentTotal = 0;
            {
                std::lock_guard lock(mutex);
                ++completed;
                if (status != irmh::DownloadStatus::FINISHED)
                    ++failed;
                currentCompleted = completed;
                currentTotal = total;
            }

            if (onProgress)
                onProgress(label, currentCompleted, currentTotal);

            condition.notify_one();
        }
    };
}

namespace irmh
{
    DownloadHandler::DownloadHandler(std::size_t workerCount)
    {
        workerCount = std::max<std::size_t>(workerCount, 1);

        CURLcode result = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (result != CURLE_OK)
        {
            Console::error(TAG, "curl_global_init() failed: %s", curl_easy_strerror(result));
            throw std::runtime_error("Failed to initialize libcurl");
        }

        try
        {
            _workers.reserve(workerCount);
            for (std::size_t i = 0; i < workerCount; ++i)
                _workers.emplace_back(&DownloadHandler::worker, this);
        }
        catch (...)
        {
            shutdown();
            throw;
        }
    }

    DownloadHandler::~DownloadHandler()
    {
        shutdown();
    }

    void DownloadHandler::setBatchProgressCallback(BatchProgressCallback callback)
    {
        std::lock_guard lock(_callbackMutex);
        _progressCallback = std::move(callback);
    }

    void DownloadHandler::enqueue(std::shared_ptr<Download> download)
    {
        {
            std::lock_guard lock(_queueMutex);
            if (_stopping)
            {
                Console::error(TAG, "DownloadHandler is shutting down");
                throw std::runtime_error("DownloadHandler is shutting down");
            }

            _queue.push_back(std::move(download));
        }

        _condition.notify_one();
    }

    std::shared_ptr<Download> DownloadHandler::addDownload(
        std::string url,
        std::filesystem::path destination)
    {
        auto download = std::make_shared<Download>(
            std::move(url),
            std::move(destination)
        );

        enqueue(download);
        return download;
    }

    void DownloadHandler::worker()
    {
        UniqueCurl curl(curl_easy_init());

        while (true)
        {
            std::shared_ptr<Download> download;

            {
                std::unique_lock lock(_queueMutex);
                _condition.wait(lock, [this]
                {
                    return _stopping || !_queue.empty();
                });

                if (_stopping && _queue.empty())
                    return;

                download = std::move(_queue.front());
                _queue.pop_front();
            }

            download->execute(curl.get());
        }
    }

    void DownloadHandler::shutdown()
    {
        std::call_once(_shutdownFlag, [this]
        {
            {
                std::lock_guard lock(_queueMutex);
                _stopping = true;
            }

            _condition.notify_all();

            for (auto& thread : _workers)
            {
                if (thread.joinable())
                    thread.join();
            }

            curl_global_cleanup();
        });
    }

    bool DownloadHandler::downloadBatchAndWait(
        const std::vector<DownloadRequest>& requests,
        const std::string& batchLabel)
    {
        BatchProgressCallback progressCb;
        {
            std::lock_guard lock(_callbackMutex);
            progressCb = _progressCallback;
        }

        auto tracker = std::make_shared<BatchTracker>();
        tracker->label = batchLabel;
        tracker->onProgress = progressCb;

        std::vector<std::shared_ptr<Download>> pending;
        pending.reserve(requests.size());

        std::size_t skippedCount = 0;

        for (const auto& request : requests)
        {
            if (isCached(request.destination, request.overwriteExisting))
            {
                ++skippedCount;
                continue;
            }

            auto download = std::make_shared<Download>(request.url, request.destination);
            download->setCompletionCallback([tracker](DownloadStatus status)
            {
                tracker->record(status);
            });

            pending.push_back(std::move(download));
        }

        if (pending.empty())
        {
            Console::info(TAG, "[%s] All %zu files already cached", batchLabel.c_str(), skippedCount);
            if (progressCb)
                progressCb(batchLabel, 1, 1);
            return true;
        }

        tracker->total = pending.size();
        if (progressCb)
            progressCb(batchLabel, 0, tracker->total);

        Console::info(
            TAG,
            "[%s] Downloading %zu files (%zu cached)...",
            batchLabel.c_str(),
            tracker->total,
            skippedCount
        );

        {
            std::lock_guard lock(_queueMutex);
            if (_stopping)
            {
                Console::error(TAG, "DownloadHandler is shutting down");
                throw std::runtime_error("DownloadHandler is shutting down");
            }

            for (auto& download : pending)
                _queue.push_back(std::move(download));
        }

        _condition.notify_all();

        std::size_t lastReported = 0;
        std::unique_lock lock(tracker->mutex);

        while (true)
        {
            tracker->condition.wait(lock, [&]
            {
                return tracker->completed - lastReported >= PROGRESS_REPORT_STEP ||
                       tracker->completed == tracker->total;
            });

            lastReported = tracker->completed;

            Console::info(
                TAG,
                "[%s] Progress: %zu / %zu (failed: %zu)",
                batchLabel.c_str(),
                tracker->completed,
                tracker->total,
                tracker->failed
            );

            if (tracker->completed == tracker->total)
                return tracker->failed == 0;
        }
    }

    std::optional<nlohmann::json> DownloadHandler::fetchJson(
        const std::string& url,
        const std::filesystem::path& cacheDestination,
        bool forceRefresh)
    {
        if (!isCached(cacheDestination, forceRefresh))
        {
            auto download = addDownload(url, cacheDestination);
            if (download->wait() != DownloadStatus::FINISHED)
                return std::nullopt;
        }

        std::ifstream inputFile(cacheDestination);
        if (!inputFile.is_open())
            return std::nullopt;

        try
        {
            nlohmann::json parsedJson;
            inputFile >> parsedJson;
            return parsedJson;
        }
        catch (const std::exception& e)
        {
            Console::error(TAG, "JSON parse failed for %s: %s", cacheDestination.string().c_str(), e.what());
            return std::nullopt;
        }
    }
}
