#include "download_handler.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <curl/curl.h>
#include <fstream>
#include <stdexcept>
#include <unordered_map>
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

    std::string toLowerHex(std::string s)
    {
        for (char& ch : s)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }

    bool hasJarOrZipExtension(const std::filesystem::path& path)
    {
        std::string ext = toLowerHex(path.extension().string());
        return ext == ".jar" || ext == ".zip";
    }

    class Sha1Hasher
    {
    public:
        void update(const unsigned char* data, std::size_t len)
        {
            _totalBytes += len;
            std::size_t offset = 0;

            if (_bufferLen > 0)
            {
                std::size_t take = std::min(len, 64 - _bufferLen);
                std::memcpy(_buffer + _bufferLen, data, take);
                _bufferLen += take;
                offset += take;
                if (_bufferLen == 64)
                {
                    processBlock(_buffer);
                    _bufferLen = 0;
                }
            }

            while (offset + 64 <= len)
            {
                processBlock(data + offset);
                offset += 64;
            }

            if (offset < len)
            {
                _bufferLen = len - offset;
                std::memcpy(_buffer, data + offset, _bufferLen);
            }
        }

        std::string finalizeHex()
        {
            std::uint64_t totalBits = _totalBytes * 8;
            _buffer[_bufferLen++] = 0x80;

            if (_bufferLen > 56)
            {
                std::memset(_buffer + _bufferLen, 0, 64 - _bufferLen);
                processBlock(_buffer);
                _bufferLen = 0;
            }

            std::memset(_buffer + _bufferLen, 0, 56 - _bufferLen);
            for (int i = 7; i >= 0; --i)
                _buffer[56 + (7 - i)] = static_cast<unsigned char>((totalBits >> (i * 8)) & 0xFF);
            processBlock(_buffer);

            static constexpr char kHex[] = "0123456789abcdef";
            std::string out(40, '0');
            for (int i = 0; i < 5; ++i)
            {
                std::uint32_t v = _state[i];
                for (int j = 7; j >= 0; --j)
                {
                    out[static_cast<std::size_t>(i * 8 + j)] = kHex[v & 0xF];
                    v >>= 4;
                }
            }
            return out;
        }

    private:
        static inline std::uint32_t rotl(std::uint32_t v, int bits)
        {
            return (v << bits) | (v >> (32 - bits));
        }

        void processBlock(const unsigned char block[64])
        {
            std::uint32_t w[80];
            for (int i = 0; i < 16; ++i)
            {
                w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
            }
            for (int i = 16; i < 80; ++i)
                w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

            std::uint32_t a = _state[0];
            std::uint32_t b = _state[1];
            std::uint32_t c = _state[2];
            std::uint32_t d = _state[3];
            std::uint32_t e = _state[4];

            for (int i = 0; i < 80; ++i)
            {
                std::uint32_t f = 0;
                std::uint32_t k = 0;
                if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
                else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1u; }
                else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
                else             { f = b ^ c ^ d;            k = 0xCA62C1D6u; }

                std::uint32_t temp = rotl(a, 5) + f + e + k + w[i];
                e = d;
                d = c;
                c = rotl(b, 30);
                b = a;
                a = temp;
            }

            _state[0] += a;
            _state[1] += b;
            _state[2] += c;
            _state[3] += d;
            _state[4] += e;
        }

        std::uint32_t _state[5] = {
            0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u
        };
        unsigned char _buffer[64]{};
        std::size_t _bufferLen = 0;
        std::uint64_t _totalBytes = 0;
    };

    enum class FileCheckState
    {
        VALID,
        MISSING,
        CORRUPTED
    };

    FileCheckState checkFileIntegrity(
        const irmh::DownloadRequest& req,
        irmh::IntegrityMode mode)
    {
        if (req.overwriteExisting)
            return FileCheckState::MISSING;

        std::error_code ec;
        if (!std::filesystem::exists(req.destination, ec) || ec)
            return FileCheckState::MISSING;

        if (!std::filesystem::is_regular_file(req.destination, ec) || ec)
            return FileCheckState::CORRUPTED;

        const std::uintmax_t actualSize = std::filesystem::file_size(req.destination, ec);
        if (ec || actualSize == 0)
            return FileCheckState::CORRUPTED;

        if (mode == irmh::IntegrityMode::NONE)
            return FileCheckState::VALID;

        // Fast size check catches truncated/oversized files immediately
        if (req.expectedSize > 0 && actualSize != req.expectedSize)
            return FileCheckState::CORRUPTED;

        // In FAST mode, verify ZIP/JAR structure when size isn't known (e.g. Fabric/Quilt/Forge libs)
        if (mode == irmh::IntegrityMode::FAST)
        {
            if (req.expectedSize == 0 && hasJarOrZipExtension(req.destination))
            {
                if (!irmh::DownloadHandler::isValidZipArchive(req.destination))
                    return FileCheckState::CORRUPTED;
            }
            return FileCheckState::VALID;
        }

        // FULL mode: verify SHA-1 when available, otherwise verify ZIP/JAR structure
        if (!req.expectedSha1.empty())
        {
            auto actualSha1 = irmh::DownloadHandler::computeFileSha1(req.destination);
            if (!actualSha1.has_value() || *actualSha1 != toLowerHex(req.expectedSha1))
                return FileCheckState::CORRUPTED;
            return FileCheckState::VALID;
        }

        if (hasJarOrZipExtension(req.destination))
        {
            if (!irmh::DownloadHandler::isValidZipArchive(req.destination))
                return FileCheckState::CORRUPTED;
        }

        return FileCheckState::VALID;
    }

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
    std::optional<std::string> DownloadHandler::computeFileSha1(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
            return std::nullopt;

        Sha1Hasher hasher;
        std::array<char, 65536> buffer{};
        while (file)
        {
            file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize bytesRead = file.gcount();
            if (bytesRead > 0)
            {
                hasher.update(
                    reinterpret_cast<const unsigned char*>(buffer.data()),
                    static_cast<std::size_t>(bytesRead)
                );
            }
        }

        if (file.bad())
            return std::nullopt;

        return hasher.finalizeHex();
    }

    bool DownloadHandler::isValidZipArchive(const std::filesystem::path& path)
    {
        std::error_code ec;
        const std::uintmax_t fileSize = std::filesystem::file_size(path, ec);
        if (ec || fileSize < 22)
            return false;

        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
            return false;

        unsigned char header[4]{};
        file.read(reinterpret_cast<char*>(header), 4);
        if (file.gcount() != 4)
            return false;

        const bool hasLocalHeader =
            (header[0] == 0x50 && header[1] == 0x4B && header[2] == 0x03 && header[3] == 0x04);
        const bool hasEmptyArchiveHeader =
            (header[0] == 0x50 && header[1] == 0x4B && header[2] == 0x05 && header[3] == 0x06);
        if (!hasLocalHeader && !hasEmptyArchiveHeader)
            return false;

        // End of Central Directory (EOCD) must appear within the last 65557 bytes
        const std::size_t tailSize = static_cast<std::size_t>(
            std::min<std::uintmax_t>(fileSize, 65557)
        );
        std::vector<unsigned char> tail(tailSize);
        file.seekg(static_cast<std::streamoff>(fileSize - tailSize), std::ios::beg);
        file.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tailSize));
        if (static_cast<std::size_t>(file.gcount()) != tailSize)
            return false;

        for (std::size_t i = tailSize - 22 + 1; i-- > 0;)
        {
            if (tail[i] == 0x50 && tail[i + 1] == 0x4B &&
                tail[i + 2] == 0x05 && tail[i + 3] == 0x06)
            {
                std::uint16_t commentLen = static_cast<std::uint16_t>(
                    tail[i + 20] | (tail[i + 21] << 8)
                );
                if (i + 22 + commentLen == tailSize)
                    return true;
            }
        }

        return false;
    }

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
        const std::string& batchLabel,
        IntegrityMode integrityMode,
        IntegrityReport* outReport)
    {
        BatchProgressCallback progressCb;
        {
            std::lock_guard lock(_callbackMutex);
            progressCb = _progressCallback;
        }

        // Deduplicate by destination path to avoid redundant hashing or concurrent writes
        std::vector<DownloadRequest> uniqueRequests;
        uniqueRequests.reserve(requests.size());
        std::unordered_map<std::string, std::size_t> seenDestinations;
        seenDestinations.reserve(requests.size());

        for (const auto& req : requests)
        {
            std::string key = req.destination.lexically_normal().string();
            auto it = seenDestinations.find(key);
            if (it == seenDestinations.end())
            {
                seenDestinations.emplace(std::move(key), uniqueRequests.size());
                uniqueRequests.push_back(req);
            }
            else
            {
                auto& existing = uniqueRequests[it->second];
                existing.overwriteExisting = existing.overwriteExisting || req.overwriteExisting;
                if (existing.expectedSha1.empty() && !req.expectedSha1.empty())
                    existing.expectedSha1 = req.expectedSha1;
                if (existing.expectedSize == 0 && req.expectedSize > 0)
                    existing.expectedSize = req.expectedSize;
            }
        }

        std::vector<FileCheckState> states(uniqueRequests.size(), FileCheckState::MISSING);

        const std::size_t itemCount = uniqueRequests.size();
        const unsigned int hwThreads = std::max(1u, std::thread::hardware_concurrency());
        const bool useParallelCheck =
            (integrityMode == IntegrityMode::FULL && itemCount >= 4) ||
            (integrityMode == IntegrityMode::FAST && itemCount >= 128);

        if (useParallelCheck)
        {
            const std::size_t threadCount = std::min<std::size_t>(
                std::min<std::size_t>(hwThreads, 16),
                std::max<std::size_t>(1, (itemCount + 7) / 8)
            );
            std::atomic<std::size_t> nextIndex{0};
            std::vector<std::thread> checkers;
            checkers.reserve(threadCount);

            for (std::size_t t = 0; t < threadCount; ++t)
            {
                checkers.emplace_back([&]()
                {
                    while (true)
                    {
                        std::size_t idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= itemCount)
                            break;
                        states[idx] = checkFileIntegrity(uniqueRequests[idx], integrityMode);
                    }
                });
            }

            for (auto& t : checkers)
            {
                if (t.joinable())
                    t.join();
            }
        }
        else
        {
            for (std::size_t i = 0; i < itemCount; ++i)
                states[i] = checkFileIntegrity(uniqueRequests[i], integrityMode);
        }

        IntegrityReport localReport;
        localReport.checkedCount = itemCount;

        auto tracker = std::make_shared<BatchTracker>();
        tracker->label = batchLabel;
        tracker->onProgress = progressCb;

        std::vector<std::shared_ptr<Download>> pending;
        pending.reserve(itemCount);

        for (std::size_t i = 0; i < itemCount; ++i)
        {
            if (states[i] == FileCheckState::VALID)
            {
                ++localReport.validCount;
                continue;
            }

            if (states[i] == FileCheckState::CORRUPTED)
            {
                ++localReport.corruptedCount;
                std::error_code ec;
                std::filesystem::remove(uniqueRequests[i].destination, ec);
            }
            else
            {
                ++localReport.missingCount;
            }

            auto download = std::make_shared<Download>(
                uniqueRequests[i].url,
                uniqueRequests[i].destination
            );
            download->setCompletionCallback([tracker](DownloadStatus status)
            {
                tracker->record(status);
            });

            pending.push_back(std::move(download));
        }

        if (pending.empty())
        {
            if (integrityMode == IntegrityMode::FULL)
            {
                Console::info(
                    TAG,
                    "[%s] Verified %zu files (all intact)",
                    batchLabel.c_str(),
                    localReport.validCount
                );
            }
            else
            {
                Console::info(
                    TAG,
                    "[%s] All %zu files already cached",
                    batchLabel.c_str(),
                    localReport.validCount
                );
            }
            if (outReport)
                outReport->merge(localReport);
            if (progressCb)
                progressCb(batchLabel, 1, 1);
            return true;
        }

        tracker->total = pending.size();
        if (progressCb)
            progressCb(batchLabel, 0, tracker->total);

        if (localReport.corruptedCount > 0)
        {
            Console::warn(
                TAG,
                "[%s] Repairing %zu file(s) (%zu missing, %zu corrupted, %zu intact)...",
                batchLabel.c_str(),
                tracker->total,
                localReport.missingCount,
                localReport.corruptedCount,
                localReport.validCount
            );
        }
        else
        {
            Console::info(
                TAG,
                "[%s] Downloading %zu files (%zu cached)...",
                batchLabel.c_str(),
                tracker->total,
                localReport.validCount
            );
        }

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
            {
                localReport.failedCount = tracker->failed;
                localReport.repairedCount = tracker->total - tracker->failed;
                if (outReport)
                    outReport->merge(localReport);
                return tracker->failed == 0;
            }
        }
    }

    std::optional<nlohmann::json> DownloadHandler::fetchJson(
        const std::string& url,
        const std::filesystem::path& cacheDestination,
        bool forceRefresh,
        const std::string& expectedSha1)
    {
        bool needDownload = !isCached(cacheDestination, forceRefresh);

        if (!needDownload && !expectedSha1.empty())
        {
            auto actualSha1 = computeFileSha1(cacheDestination);
            if (!actualSha1.has_value() || *actualSha1 != toLowerHex(expectedSha1))
            {
                Console::warn(
                    TAG,
                    "Cached manifest %s failed SHA-1 check; re-fetching...",
                    cacheDestination.filename().string().c_str()
                );
                needDownload = true;
            }
        }

        auto tryParse = [](const std::filesystem::path& path) -> std::optional<nlohmann::json>
        {
            std::ifstream inputFile(path);
            if (!inputFile.is_open())
                return std::nullopt;
            try
            {
                nlohmann::json parsedJson;
                inputFile >> parsedJson;
                return parsedJson;
            }
            catch (...)
            {
                return std::nullopt;
            }
        };

        if (!needDownload)
        {
            if (auto parsed = tryParse(cacheDestination); parsed.has_value())
                return parsed;

            Console::warn(
                TAG,
                "Cached JSON %s is corrupted; re-fetching...",
                cacheDestination.filename().string().c_str()
            );
            std::error_code ec;
            std::filesystem::remove(cacheDestination, ec);
        }

        auto download = addDownload(url, cacheDestination);
        if (download->wait() != DownloadStatus::FINISHED)
            return std::nullopt;

        auto parsed = tryParse(cacheDestination);
        if (!parsed.has_value())
        {
            Console::error(TAG, "JSON parse failed for %s", cacheDestination.string().c_str());
            return std::nullopt;
        }
        return parsed;
    }
}
