#include "download.h"

#include <cstdio>
#include <memory>

#include "cli/cli_handler.h"

namespace
{
    constexpr const char* TAG = "Download";
    constexpr long CONNECT_TIMEOUT_SECONDS = 15L;
    constexpr long TRANSFER_BUFFER_BYTES = 128L * 1024L;

    struct FileCloser
    {
        void operator()(FILE* file) const noexcept
        {
            if (file)
                std::fclose(file);
        }
    };

    using UniqueFile = std::unique_ptr<FILE, FileCloser>;

    UniqueFile openDestinationFile(const std::filesystem::path& destination)
    {
        std::error_code directoryError;
        if (destination.has_parent_path())
            std::filesystem::create_directories(destination.parent_path(), directoryError);

        return UniqueFile(std::fopen(destination.string().c_str(), "wb"));
    }

    void removePartialFile(const std::filesystem::path& destination)
    {
        std::error_code removeError;
        std::filesystem::remove(destination, removeError);
    }

    bool isTerminalStatus(irmh::DownloadStatus status)
    {
        return status == irmh::DownloadStatus::FINISHED ||
               status == irmh::DownloadStatus::FAILED ||
               status == irmh::DownloadStatus::CANCELLED;
    }
}

namespace irmh
{
    DownloadProgress Download::getProgress() const
    {
        return {
            _downloaded.load(std::memory_order_relaxed),
            _total.load(std::memory_order_relaxed)
        };
    }

    DownloadStatus Download::getStatus() const
    {
        return _status.load(std::memory_order_acquire);
    }

    DownloadStatus Download::wait() const
    {
        std::unique_lock lock(_completionMutex);
        _completionCondition.wait(lock, [this]
        {
            return isTerminalStatus(_status.load(std::memory_order_acquire));
        });

        return _status.load(std::memory_order_acquire);
    }

    void Download::setCompletionCallback(CompletionCallback callback)
    {
        _onComplete = std::move(callback);
    }

    int Download::progressCallback(
        void* clientp,
        curl_off_t dltotal,
        curl_off_t dlnow,
        curl_off_t,
        curl_off_t)
    {
        auto* download = static_cast<Download*>(clientp);
        download->_downloaded.store(dlnow, std::memory_order_relaxed);
        download->_total.store(dltotal, std::memory_order_relaxed);
        return 0;
    }

    void Download::finishWithStatus(DownloadStatus status)
    {
        {
            std::lock_guard lock(_completionMutex);
            _status.store(status, std::memory_order_release);
        }

        _completionCondition.notify_all();

        if (_onComplete)
            _onComplete(status);
    }

    void Download::execute(CURL* curl)
    {
        _status.store(DownloadStatus::DOWNLOADING, std::memory_order_release);

        if (!curl)
        {
            Console::error(TAG, "Invalid libcurl handle");
            finishWithStatus(DownloadStatus::FAILED);
            return;
        }

        CURLcode result = CURLE_FAILED_INIT;

        {
            UniqueFile file = openDestinationFile(_destination);
            if (!file)
            {
                Console::error(TAG, "Could not open destination file: %s", _destination.string().c_str());
                finishWithStatus(DownloadStatus::FAILED);
                return;
            }

            curl_easy_reset(curl);
            curl_easy_setopt(curl, CURLOPT_URL, _url.c_str());
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "irmh-launcher/1.0");
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
            curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, CONNECT_TIMEOUT_SECONDS);
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, TRANSFER_BUFFER_BYTES);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file.get());
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Download::progressCallback);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);

            result = curl_easy_perform(curl);
        }

        if (result == CURLE_OK)
        {
            _downloaded.store(_total.load(std::memory_order_relaxed), std::memory_order_relaxed);
            finishWithStatus(DownloadStatus::FINISHED);
            Console::debug(TAG, "Download finished: %s", _url.c_str());
            return;
        }

        removePartialFile(_destination);
        finishWithStatus(DownloadStatus::FAILED);
        Console::error(TAG, "Download failed (%s): %s", _url.c_str(), curl_easy_strerror(result));
    }
}