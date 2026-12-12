#ifndef IRMH_DOWNLOAD_H
#define IRMH_DOWNLOAD_H

#include <atomic>
#include <condition_variable>
#include <curl/curl.h>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace irmh
{
    enum class DownloadStatus
    {
        QUEUED,
        DOWNLOADING,
        FINISHED,
        FAILED,
        CANCELLED
    };

    struct DownloadProgress
    {
        curl_off_t downloaded = 0;
        curl_off_t total = 0;
    };

    class Download
    {
        friend class DownloadHandler;

    public:
        Download(std::string url, std::filesystem::path destination)
            : _url(std::move(url)),
              _destination(std::move(destination)),
              _status(DownloadStatus::QUEUED)
        {
        }

        [[nodiscard]] DownloadProgress getProgress() const;
        [[nodiscard]] DownloadStatus getStatus() const;
        DownloadStatus wait() const;

        ~Download() = default;

    private:
        using CompletionCallback = std::function<void(DownloadStatus)>;

        std::string _url;
        std::filesystem::path _destination;

        std::atomic<curl_off_t> _downloaded{0};
        std::atomic<curl_off_t> _total{0};
        std::atomic<DownloadStatus> _status;

        mutable std::mutex _completionMutex;
        mutable std::condition_variable _completionCondition;
        CompletionCallback _onComplete;

        void setCompletionCallback(CompletionCallback callback);
        void execute(CURL* curl);
        void finishWithStatus(DownloadStatus status);

        static int progressCallback(
            void* clientp,
            curl_off_t dltotal,
            curl_off_t dlnow,
            curl_off_t ultotal,
            curl_off_t ulnow
        );
    };
}

#endif