#include "gui_controller.h"

#include <chrono>
#include <curl/curl.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#ifdef IRMH_HAS_GUI

#include "auth/account_manager.h"
#include "cli/cli_handler.h"
#include "generated_splashes.h"
#include "modpack/shared_instance_client.h"
#include "storage/storage_handler.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    constexpr int HERO_COUNT = 3;

    std::filesystem::path getHeroStatePath()
    {
        return std::filesystem::current_path() / "irmh_data" / "cache" / "hero_index";
    }

    int loadNextHeroIndex()
    {
        int lastIndex = -1;
        std::ifstream in(getHeroStatePath());
        if (in.is_open())
            in >> lastIndex;
        return (lastIndex >= 0 && lastIndex < HERO_COUNT) ? ((lastIndex + 1) % HERO_COUNT) : 0;
    }

    void saveHeroIndex(int index)
    {
        auto path = irmh::StorageHandler::getCachePath() / "hero_index";
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::trunc);
        if (out.is_open())
            out << index;
    }

    slint::SharedString pickRandomSplash(std::size_t& lastIndex)
    {
        constexpr std::size_t count = irmh::SPLASH_TEXTS.size();
        if (count == 0)
            return "I ALWAYS HAVE THESE THOUGHTS.";

        thread_local std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<std::size_t> dist(0, count - 1);

        std::size_t idx = dist(rng);
        if (count > 1 && idx == lastIndex)
            idx = (idx + 1 + (dist(rng) % (count - 1))) % count;

        lastIndex = idx;
        return slint::SharedString(irmh::SPLASH_TEXTS[idx]);
    }

    std::string capitalizeLoader(const std::string& raw)
    {
        if (raw.empty())
            return "Vanilla";
        std::string result = raw;
        result[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(result[0])));
        return result;
    }

    std::string formatBytes(std::uintmax_t bytes)
    {
        if (bytes >= 1024ULL * 1024ULL)
        {
            return std::to_string(bytes / (1024ULL * 1024ULL)) + "." +
                   std::to_string(((bytes % (1024ULL * 1024ULL)) * 10ULL) / (1024ULL * 1024ULL)) + " MB";
        }
        if (bytes >= 1024ULL)
            return std::to_string(bytes / 1024ULL) + " KB";
        return std::to_string(bytes) + " B";
    }

    std::string formatDownloads(std::uint64_t count)
    {
        if (count >= 1'000'000ULL)
            return std::to_string(count / 1'000'000ULL) + "." + std::to_string((count % 1'000'000ULL) / 100'000ULL) + "M";
        if (count >= 1'000ULL)
            return std::to_string(count / 1'000ULL) + "K";
        return std::to_string(count);
    }

    std::string trimWhitespace(const std::string& s)
    {
        std::size_t first = 0;
        while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first])))
            ++first;
        std::size_t last = s.size();
        while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1])))
            --last;
        return s.substr(first, last - first);
    }

    void openPathInDesktop(const std::filesystem::path& path)
    {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
            std::filesystem::create_directories(path, ec);

#ifdef _WIN32
        ShellExecuteA(nullptr, "open", path.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
        std::string cmd = "open \"" + path.string() + "\" >/dev/null 2>&1 &";
        [[maybe_unused]] int rc = std::system(cmd.c_str());
#else
        std::string cmd = "xdg-open \"" + path.string() + "\" >/dev/null 2>&1 &";
        [[maybe_unused]] int rc = std::system(cmd.c_str());
#endif
    }

    std::string pickMrpackFileNative()
    {
#ifdef _WIN32
        const char* cmd =
            "powershell -NoProfile -Command \"Add-Type -AssemblyName System.Windows.Forms; "
            "$f = New-Object System.Windows.Forms.OpenFileDialog; "
            "$f.Filter = 'Modrinth Modpack (*.mrpack)|*.mrpack|All Files (*.*)|*.*'; "
            "if ($f.ShowDialog() -eq 'OK') { Write-Output $f.FileName }\"";
        FILE* pipe = _popen(cmd, "r");
#elif defined(__APPLE__)
        const char* cmd =
            "osascript -e 'POSIX path of (choose file of type {\"mrpack\"} with prompt \"Select Modrinth Modpack\")' 2>/dev/null";
        FILE* pipe = popen(cmd, "r");
#else
        const char* cmd =
            "if command -v zenity >/dev/null 2>&1; then "
            "  zenity --file-selection --title='Select Modrinth Modpack (.mrpack)' --file-filter='Modrinth Modpack (*.mrpack) | *.mrpack' 2>/dev/null; "
            "elif command -v kdialog >/dev/null 2>&1; then "
            "  kdialog --getopenfilename . '*.mrpack' 2>/dev/null; "
            "fi";
        FILE* pipe = popen(cmd, "r");
#endif
        if (!pipe)
            return "";

        std::string output;
        char buffer[512]{};
        while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr)
            output += buffer;

#ifdef _WIN32
        _pclose(pipe);
#else
        pclose(pipe);
#endif
        return trimWhitespace(output);
    }

    bool copyTextToClipboard(const std::string& text)
    {
#ifdef _WIN32
        FILE* pipe = _popen("clip", "w");
#elif defined(__APPLE__)
        FILE* pipe = popen("pbcopy", "w");
#else
        FILE* pipe = popen(
            "if command -v wl-copy >/dev/null 2>&1; then wl-copy; "
            "elif command -v xclip >/dev/null 2>&1; then xclip -selection clipboard; "
            "elif command -v xsel >/dev/null 2>&1; then xsel --clipboard --input; "
            "else exit 1; fi",
            "w"
        );
#endif
        if (!pipe)
            return false;
        std::fwrite(text.data(), 1, text.size(), pipe);
#ifdef _WIN32
        return _pclose(pipe) == 0;
#else
        return pclose(pipe) == 0;
#endif
    }

    InstanceItem toSlintInstance(const irmh::InstanceConfig& cfg, std::uint32_t runningId)
    {
        InstanceItem item;
        item.id = static_cast<int>(cfg.id);
        item.name = cfg.name;
        item.mc_version = cfg.minecraftVersion;
        item.loader = capitalizeLoader(irmh::ModLoaderHandler::loaderTypeToString(cfg.loaderType));
        item.loader_version = cfg.loaderVersion;
        item.player_name = cfg.playerName;
        item.max_memory_mb = cfg.maxMemoryMb;
        item.running = (runningId != 0 && cfg.id == runningId);
        const auto shared = irmh::SharedInstanceClient::getAttachmentInfo(cfg);
        item.shared_role = shared.role;
        item.shared_version = shared.appliedVersion;
        return item;
    }
}


namespace
{
    constexpr const char* GITHUB_REPO_URL = "https://github.com/kyuQee/irmh";
    constexpr const char* GITHUB_RELEASES_API = "https://api.github.com/repos/kyuQee/irmh/releases?per_page=8";
    constexpr const char* GITHUB_COMMITS_API = "https://api.github.com/repos/kyuQee/irmh/commits?per_page=8";
    constexpr auto NEWS_CACHE_TTL = std::chrono::minutes(15);

    struct RawNewsEntry
    {
        std::string title;
        std::string subtitle;
        std::string date;
    };

    std::string trimNewsWhitespace(const std::string& s)
    {
        auto first = s.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return "";
        auto last = s.find_last_not_of(" \t\r\n");
        return s.substr(first, last - first + 1);
    }

    void openUrlInDesktop(const std::string& url)
    {
#ifdef _WIN32
        ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
        std::string cmd = "open \"" + url + "\" >/dev/null 2>&1 &";
        [[maybe_unused]] int rc = std::system(cmd.c_str());
#else
        std::string cmd = "xdg-open \"" + url + "\" >/dev/null 2>&1 &";
        [[maybe_unused]] int rc = std::system(cmd.c_str());
#endif
    }

    std::size_t newsCurlWrite(void* contents, std::size_t size, std::size_t nmemb, void* userPtr)
    {
        std::size_t bytes = size * nmemb;
        static_cast<std::string*>(userPtr)->append(static_cast<char*>(contents), bytes);
        return bytes;
    }

    int newsCurlAbortCheck(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
    {
        auto* stopping = static_cast<const std::atomic<bool>*>(clientp);
        return (stopping && stopping->load(std::memory_order_relaxed)) ? 1 : 0;
    }

    std::optional<nlohmann::json> fetchGithubJson(const std::string& url, const std::atomic<bool>& stopping)
    {
        if (stopping.load(std::memory_order_relaxed))
            return std::nullopt;

        CURL* curl = curl_easy_init();
        if (!curl)
            return std::nullopt;

        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
        headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");

        std::string body;
        long status = 0;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "irmh-launcher/0.1.0");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, newsCurlWrite);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, newsCurlAbortCheck);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(&stopping));

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK || status < 200 || status >= 300 || body.empty())
            return std::nullopt;

        try
        {
            return nlohmann::json::parse(body);
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    std::string safeJsonString(const nlohmann::json& obj, const char* key, const std::string& fallback = "")
    {
        auto it = obj.find(key);
        if (it != obj.end() && it->is_string())
            return it->get<std::string>();
        return fallback;
    }

    std::string cleanMarkdownLine(const std::string& text)
    {
        std::istringstream iss(text);
        std::string line;
        while (std::getline(iss, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            line = trimNewsWhitespace(line);
            if (line.empty() || line.rfind("![", 0) == 0 || line.rfind("---", 0) == 0)
                continue;
            while (!line.empty() && (line.front() == '#' || line.front() == '-' || line.front() == '*' || line.front() == ' '))
                line.erase(line.begin());
            line = trimNewsWhitespace(line);
            if (!line.empty())
                return line.size() > 110 ? (line.substr(0, 107) + "...") : line;
        }
        return "";
    }

    std::string formatIsoDate(const std::string& iso)
    {
        return (iso.size() >= 10) ? iso.substr(0, 10) : iso;
    }

    std::filesystem::path getNewsCachePath()
    {
        return irmh::StorageHandler::getCachePath() / "github_news.json";
    }

    std::vector<RawNewsEntry> loadNewsCache(bool& isFresh)
    {
        isFresh = false;
        std::vector<RawNewsEntry> entries;
        auto cachePath = getNewsCachePath();
        std::error_code ec;
        if (!std::filesystem::exists(cachePath, ec) || ec)
            return entries;

        auto lastWrite = std::filesystem::last_write_time(cachePath, ec);
        if (!ec)
        {
            auto age = std::filesystem::file_time_type::clock::now() - lastWrite;
            isFresh = (age >= std::chrono::seconds(0) && age < NEWS_CACHE_TTL);
        }

        std::ifstream in(cachePath);
        if (!in.is_open())
            return entries;

        try
        {
            nlohmann::json arr;
            in >> arr;
            if (!arr.is_array())
                return entries;
            for (const auto& item : arr)
            {
                if (!item.is_object())
                    continue;
                RawNewsEntry e;
                e.title = safeJsonString(item, "title");
                e.subtitle = safeJsonString(item, "subtitle");
                e.date = safeJsonString(item, "date");
                if (!e.title.empty())
                    entries.push_back(std::move(e));
            }
        }
        catch (...) {}

        return entries;
    }

    void saveNewsCache(const std::vector<RawNewsEntry>& entries)
    {
        auto cachePath = getNewsCachePath();
        std::error_code ec;
        std::filesystem::create_directories(cachePath.parent_path(), ec);

        nlohmann::json arr = nlohmann::json::array();
        for (const auto& e : entries)
        {
            arr.push_back({
                {"title", e.title},
                {"subtitle", e.subtitle},
                {"date", e.date}
            });
        }
        std::ofstream out(cachePath);
        if (out.is_open())
            out << arr.dump(2) << '\n';
    }

    std::vector<NewsItem> toSlintNews(const std::vector<RawNewsEntry>& raw)
    {
        std::vector<NewsItem> out;
        out.reserve(raw.size());
        for (const auto& e : raw)
            out.push_back({slint::SharedString(e.title), slint::SharedString(e.subtitle), slint::SharedString(e.date)});
        return out;
    }

    void applyNewsToWindow(const slint::ComponentHandle<MainWindow>& ui, const std::vector<NewsItem>& allItems)
    {
        std::vector<NewsItem> homeItems;
        std::size_t homeCount = std::min<std::size_t>(allItems.size(), 3);
        homeItems.reserve(homeCount);
        for (std::size_t i = 0; i < homeCount; ++i)
            homeItems.push_back(allItems[i]);

        ui->set_news(std::make_shared<slint::VectorModel<NewsItem>>(std::move(homeItems)));
        ui->set_all_news(std::make_shared<slint::VectorModel<NewsItem>>(allItems));
    }
}

namespace irmh
{
    GuiController::GuiController()
        : _ui(MainWindow::create())
    {
        _heroIndex = loadNextHeroIndex();
        _ui->set_hero_index(_heroIndex);
        _ui->set_splash_text(pickRandomSplash(_lastSplashIndex));
        _ui->set_launching(true);
        _workerThread = std::thread(&GuiController::workerLoop, this);
        bindUiCallbacks();
    }

    GuiController::~GuiController()
    {
        Console::setLogListener(nullptr);
        shutdownWorker();
        if (_app)
            _app->downloads().setBatchProgressCallback(nullptr);
    }

    int GuiController::run()
    {
        _ui->show();
        slint::ComponentWeakHandle<MainWindow> weakUi(_ui);
        enqueueTask([this, weakUi]() {
            _app = std::make_unique<Application>();
            saveHeroIndex(_heroIndex);
            setupBackendHooks();
            _ready.store(true, std::memory_order_release);
            slint::invoke_from_event_loop([this, weakUi]() {
                if (auto ui = weakUi.lock())
                {
                    populateInitialNews();
                    refreshSettingsAndAccount();
                    refreshInstancesAndMods();
                    (*ui)->set_launching(false);
                }
            });
        });
        slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);
        return 0;
    }

    void GuiController::enqueueTask(std::function<void()> task)
    {
        {
            std::lock_guard lock(_queueMutex);
            if (_stopping)
                return;
            _tasks.push_back(std::move(task));
        }
        _queueCv.notify_one();
    }

    void GuiController::workerLoop()
    {
        while (true)
        {
            std::function<void()> task;
            {
                std::unique_lock lock(_queueMutex);
                _queueCv.wait(lock, [this] { return _stopping || !_tasks.empty(); });
                if (_stopping && _tasks.empty())
                    return;
                task = std::move(_tasks.front());
                _tasks.pop_front();
            }

            if (task)
                task();
        }
    }

    void GuiController::shutdownWorker()
    {
        _newsStopping.store(true, std::memory_order_relaxed);
        if (_newsThread.joinable())
            _newsThread.join();

        {
            std::lock_guard lock(_promptMutex);
            if (_pendingPrompt)
            {
                try { _pendingPrompt->set_value({-1, 0}); } catch (...) {}
                _pendingPrompt.reset();
            }
        }

        {
            std::lock_guard lock(_queueMutex);
            _stopping = true;
            _tasks.clear();
        }
        _queueCv.notify_all();

        if (_workerThread.joinable())
            _workerThread.join();
    }

    std::pair<int, int> GuiController::askPrompt(
        const std::string& title,
        const std::string& message,
        const std::vector<std::string>& lines,
        bool selectable,
        const std::vector<std::string>& buttons)
    {
        auto promise = std::make_shared<std::promise<std::pair<int, int>>>();
        auto future = promise->get_future();

        {
            std::lock_guard lock(_promptMutex);
            _pendingPrompt = promise;
        }

        slint::ComponentWeakHandle<MainWindow> weakUi(_ui);
        slint::invoke_from_event_loop([weakUi, title, message, lines, selectable, buttons]() {
            if (auto ui = weakUi.lock())
            {
                std::vector<slint::SharedString> slintLines;
                slintLines.reserve(lines.size());
                for (const auto& l : lines)
                    slintLines.emplace_back(l);

                std::vector<slint::SharedString> slintButtons;
                slintButtons.reserve(buttons.size());
                for (const auto& b : buttons)
                    slintButtons.emplace_back(b);

                PromptData data;
                data.visible = true;
                data.title = title;
                data.message = message;
                data.lines = std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(slintLines));
                data.selectable = selectable;
                data.buttons = std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(slintButtons));
                (*ui)->set_prompt(data);
            }
        });

        return future.get();
    }

    void GuiController::setupBackendHooks()
    {
        slint::ComponentWeakHandle<MainWindow> weakUi(_ui);

        Console::setLogListener([weakUi](const std::string&, const std::string& message) {
            slint::invoke_from_event_loop([weakUi, message]() {
                if (auto ui = weakUi.lock())
                    (*ui)->set_status_text(message.c_str());
            });
        });

        _app->downloads().setBatchProgressCallback(
            [weakUi](const std::string& batchLabel, std::size_t completed, std::size_t total) {
                float ratio = (total > 0)
                    ? static_cast<float>(completed) / static_cast<float>(total)
                    : -1.0f;
                std::string text = batchLabel + " (" + std::to_string(completed) + "/" + std::to_string(total) + ")";
                slint::invoke_from_event_loop([weakUi, ratio, text]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_progress(ratio);
                        (*ui)->set_status_text(text.c_str());
                    }
                });
            }
        );

        Application::InteractionCallbacks callbacks;
        callbacks.isGuiMode = true;

        callbacks.promptDisableAuthlibMods = [this](const std::vector<std::string>& conflictingJars) -> bool {
            auto [btn, _] = askPrompt(
                "Conflicting Auth Mod Detected",
                "This instance contains existing authlib mod(s). Disable them so IRMH can inject your signed-in account?",
                conflictingJars,
                false,
                {"Disable and use launcher's", "Keep modpack's"}
            );
            return btn == 0;
        };

        callbacks.promptModCompatAction = [this](
            const std::string& modId,
            const std::string& jarFileName,
            const std::vector<std::string>& issues) -> ModCompatAction
        {
            auto [btn, _] = askPrompt(
                "Mod Compatibility Issue: " + modId,
                "Issues found in " + jarFileName + ":",
                issues,
                false,
                {"Disable", "Keep", "Abort"}
            );
            if (btn == 0) return ModCompatAction::Disable;
            if (btn == 2) return ModCompatAction::Abort;
            return ModCompatAction::Keep;
        };

        callbacks.promptConfirmUpdatePlan = [this](
            const std::vector<PlannedModChange>& changes,
            const std::string& targetMcVersion,
            bool isMigration) -> bool
        {
            std::vector<std::string> lines;
            lines.reserve(changes.size());
            for (const auto& ch : changes)
            {
                if (ch.isNewDependency)
                    lines.push_back("+ " + ch.modName + " " + ch.targetVersion + " (required dependency)");
                else
                    lines.push_back("^ " + ch.modName + "  " + ch.currentVersion + " -> " + ch.targetVersion);
            }

            std::string msg = isMigration
                ? ("Apply " + std::to_string(changes.size()) + " compatible change(s) and migrate to Minecraft " + targetMcVersion + "?")
                : ("Apply " + std::to_string(changes.size()) + " compatible mod update(s)?");

            auto [btn, _] = askPrompt(
                "Confirm Mod Updates",
                msg,
                lines,
                false,
                {"Apply", "Cancel"}
            );
            return btn == 0;
        };

        callbacks.promptUpdateConflict = [this](
            const std::vector<std::string>& conflictReasons,
            const std::vector<std::string>& resolutionOptions) -> UpdateConflictDecision
        {
            if (!resolutionOptions.empty())
            {
                std::string summary = conflictReasons.empty()
                    ? "Select a verified resolution option:"
                    : conflictReasons[0];
                auto [btn, optionIdx] = askPrompt(
                    "Mod Version Conflict",
                    summary,
                    resolutionOptions,
                    true,
                    {"Use selected", "Skip", "Force latest"}
                );
                if (btn == 0 && optionIdx >= 0 && static_cast<std::size_t>(optionIdx) < resolutionOptions.size())
                    return {UpdateConflictAction::UseOption, static_cast<std::size_t>(optionIdx)};
                if (btn == 2)
                    return {UpdateConflictAction::ForceLatest, 0};
                return {UpdateConflictAction::Skip, 0};
            }

            auto [btn, _] = askPrompt(
                "Mod Version Conflict",
                "No single-mod disable resolves all conflicts cleanly:",
                conflictReasons,
                false,
                {"Skip", "Force latest"}
            );
            if (btn == 1)
                return {UpdateConflictAction::ForceLatest, 0};
            return {UpdateConflictAction::Skip, 0};
        };

        callbacks.promptConfirmJoinShared = [this](const std::string& instanceName) -> bool {
            auto [btn, _] = askPrompt(
                "Join Shared Instance",
                "Shared instances are not reviewed by Modrinth. Only join packs from people you trust.",
                {"Instance: " + instanceName},
                false,
                {"Join", "Cancel"}
            );
            return btn == 0;
        };

        callbacks.onSharedProgress = [weakUi](float progress, const std::string& status) {
            slint::invoke_from_event_loop([weakUi, progress, status]() {
                if (auto ui = weakUi.lock())
                {
                    (*ui)->set_progress(progress);
                    if (!status.empty())
                        (*ui)->set_status_text(slint::SharedString(status));
                }
            });
        };

        callbacks.onGameStarted = [this, weakUi](std::uint32_t instanceId) {
            _runningInstanceId.store(instanceId);
            bool shouldHide = _app->settings().hideTerminalOnLaunch;
            slint::invoke_from_event_loop([this, weakUi, shouldHide]() {
                if (auto ui = weakUi.lock())
                {
                    (*ui)->set_game_running(true);
                    (*ui)->set_progress(-1.0f);
                    refreshInstancesAndMods(_selectedInstanceId.load());
                    if (shouldHide)
                        (*ui)->hide();
                }
            });
        };

        _app->setInteractionCallbacks(std::move(callbacks));
    }

    void GuiController::bindUiCallbacks()
    {
        _ui->on_open_github([]() {
            openUrlInDesktop(GITHUB_REPO_URL);
        });

        slint::ComponentWeakHandle<MainWindow> weakUi(_ui);

        _ui->on_roll_splash([this, weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->set_splash_text(pickRandomSplash(_lastSplashIndex));
        });

        _ui->on_minimize([weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->window().set_minimized(true);
        });

        _ui->on_toggle_maximize([weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->window().set_maximized(!(*ui)->window().is_maximized());
        });

        _ui->on_request_close([this]() {
            shutdownWorker();
            slint::quit_event_loop();
        });

        _ui->on_drag_window([weakUi](float dx, float dy) {
            if (auto ui = weakUi.lock())
            {
                auto pos = (*ui)->window().position();
                float scale = (*ui)->window().scale_factor();
                slint::PhysicalPosition newPos;
                newPos.x = pos.x + static_cast<int>(dx * scale);
                newPos.y = pos.y + static_cast<int>(dy * scale);
                (*ui)->window().set_position(newPos);
            }
        });

        _ui->on_prompt_answered([this, weakUi](int buttonIndex, int selectedOption) {
            if (auto ui = weakUi.lock())
            {
                PromptData hidden{};
                hidden.visible = false;
                (*ui)->set_prompt(hidden);
            }

            std::shared_ptr<std::promise<std::pair<int, int>>> promise;
            {
                std::lock_guard lock(_promptMutex);
                promise = std::move(_pendingPrompt);
            }
            if (promise)
            {
                try { promise->set_value({buttonIndex, selectedOption}); } catch (...) {}
            }
        });

        _ui->on_select_instance([this](int id) {
            if (id <= 0)
                return;
            _selectedInstanceId.store(static_cast<std::uint32_t>(id));
            refreshInstancesAndMods(static_cast<std::uint32_t>(id));
        });

        _ui->on_create_instance([weakUi]() {
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_create_dialog_mode(0);
                (*ui)->set_create_dialog_visible(true);
            }
        });

        _ui->on_import_modpack([weakUi]() {
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_create_dialog_mode(1);
                (*ui)->set_create_dialog_visible(true);
            }
        });

        _ui->on_browse_mrpack([this, weakUi]() {
            enqueueTask([weakUi]() {
                std::string picked = pickMrpackFileNative();
                slint::invoke_from_event_loop([weakUi, picked]() {
                    if (auto ui = weakUi.lock())
                    {
                        if (!picked.empty())
                            (*ui)->set_create_dialog_mrpack_path(picked.c_str());
                        else
                            (*ui)->set_status_text("Paste the .mrpack file path directly or install zenity/kdialog.");
                    }
                });
            });
        });

        _ui->on_submit_create_instance([this, weakUi](
            slint::SharedString name,
            slint::SharedString mcVersion,
            slint::SharedString loader,
            slint::SharedString loaderVersion)
        {
            std::string cleanName = trimWhitespace(std::string(name));
            std::string cleanMc = trimWhitespace(std::string(mcVersion));
            std::string cleanLoader = trimWhitespace(std::string(loader));
            std::string cleanLoaderVer = trimWhitespace(std::string(loaderVersion));

            if (cleanName.empty() || cleanMc.empty())
                return;
            if (cleanLoader.empty())
                cleanLoader = "vanilla";
            if (cleanLoaderVer.empty())
                cleanLoaderVer = "latest";

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_create_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Creating instance...");
            }

            enqueueTask([this, weakUi, cleanName, cleanMc, cleanLoader, cleanLoaderVer]() {
                std::uint32_t newId = _app->createInstance(cleanName, cleanMc, cleanLoader, cleanLoaderVer);
                slint::invoke_from_event_loop([this, weakUi, newId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        if (newId != 0)
                        {
                            _selectedInstanceId.store(newId);
                            refreshInstancesAndMods(newId);
                            (*ui)->set_page(1);
                        }
                    }
                });
            });
        });

        _ui->on_submit_import_modpack([this, weakUi](
            slint::SharedString mrpackPath,
            slint::SharedString customName)
        {
            std::string cleanPath = trimWhitespace(std::string(mrpackPath));
            std::string cleanName = trimWhitespace(std::string(customName));
            if (cleanPath.empty())
                return;

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_create_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Importing .mrpack modpack...");
            }

            enqueueTask([this, weakUi, cleanPath, cleanName]() {
                auto newId = _app->importModpack(std::filesystem::path(cleanPath), cleanName);
                slint::invoke_from_event_loop([this, weakUi, newId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        if (newId.has_value() && *newId != 0)
                        {
                            _selectedInstanceId.store(*newId);
                            refreshInstancesAndMods(*newId);
                            (*ui)->set_page(1);
                        }
                    }
                });
            });
        });

        _ui->on_edit_instance([this, weakUi](int id) {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;
            auto instance = _app->instances().getInstanceById(static_cast<std::uint32_t>(id));
            if (!instance.has_value())
                return;
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_edit_dialog_instance_id(static_cast<int>(instance->id));
                (*ui)->set_edit_dialog_name(slint::SharedString(instance->name));
                (*ui)->set_edit_dialog_mc_version(slint::SharedString(instance->minecraftVersion));
                (*ui)->set_edit_dialog_loader(
                    slint::SharedString(ModLoaderHandler::loaderTypeToString(instance->loaderType))
                );
                (*ui)->set_edit_dialog_loader_version(slint::SharedString(instance->loaderVersion));
                (*ui)->set_edit_dialog_player_name(slint::SharedString(instance->playerName));
                (*ui)->set_edit_dialog_memory_mb(instance->maxMemoryMb);
                (*ui)->set_edit_dialog_visible(true);
            }
        });

        _ui->on_submit_edit_instance([this, weakUi](
            int id,
            slint::SharedString name,
            slint::SharedString mcVersion,
            slint::SharedString loader,
            slint::SharedString loaderVersion,
            slint::SharedString playerName,
            int maxMemoryMb)
        {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;

            std::string cleanName = trimWhitespace(std::string(name));
            std::string cleanMc = trimWhitespace(std::string(mcVersion));
            std::string cleanLoader = trimWhitespace(std::string(loader));
            std::string cleanLoaderVer = trimWhitespace(std::string(loaderVersion));
            std::string cleanPlayer = trimWhitespace(std::string(playerName));

            if (cleanName.empty() || cleanMc.empty())
                return;
            if (cleanLoader.empty())
                cleanLoader = "vanilla";
            if (cleanLoaderVer.empty())
                cleanLoaderVer = "latest";

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_edit_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Saving instance settings...");
            }

            std::uint32_t targetId = static_cast<std::uint32_t>(id);
            enqueueTask([this, weakUi, targetId, cleanName, cleanMc, cleanLoader, cleanLoaderVer, cleanPlayer, maxMemoryMb]() {
                bool ok = _app->updateInstance(
                    targetId, cleanName, cleanMc, cleanLoader, cleanLoaderVer, cleanPlayer, maxMemoryMb
                );
                slint::invoke_from_event_loop([this, weakUi, targetId, ok]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        refreshInstancesAndMods(targetId);
                        if (!ok)
                            (*ui)->set_status_text("Failed to update instance settings.");
                    }
                });
            });
        });

        _ui->on_remove_instance([this, weakUi](int id) {
            if (id <= 0)
                return;
            std::uint32_t targetId = static_cast<std::uint32_t>(id);

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Deleting instance...");
            }

            enqueueTask([this, weakUi, targetId]() {
                bool deleted = _app->deleteInstance(targetId);
                slint::invoke_from_event_loop([this, weakUi, deleted]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        refreshInstancesAndMods();
                        if (deleted)
                            (*ui)->set_status_text("Instance deleted.");
                    }
                });
            });
        });

        _ui->on_play([this, weakUi](int id) {
            if (id <= 0)
                return;
            std::uint32_t targetId = static_cast<std::uint32_t>(id);

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_progress(-1.0f);
                (*ui)->set_status_text("Preparing Minecraft runtime and assets...");
            }

            enqueueTask([this, weakUi, targetId]() {
                bool ok = _app->launchInstance(targetId);
                _runningInstanceId.store(0);

                slint::invoke_from_event_loop([this, weakUi, ok]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_game_running(false);
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        (*ui)->show();
                        refreshInstancesAndMods(_selectedInstanceId.load());
                        if (!ok)
                            (*ui)->set_status_text("Launch failed or game exited with an error.");
                    }
                });
            });
        });

        _ui->on_toggle_mod([this](int instanceId, slint::SharedString fileName, bool enabled) {
            if (instanceId <= 0)
                return;
            _app->toggleInstanceMod(static_cast<std::uint32_t>(instanceId), std::string(fileName), enabled);
            refreshInstancesAndMods(static_cast<std::uint32_t>(instanceId));
        });

        _ui->on_remove_mod([this](int instanceId, slint::SharedString fileName) {
            if (instanceId <= 0)
                return;
            _app->removeInstanceMod(static_cast<std::uint32_t>(instanceId), std::string(fileName));
            refreshInstancesAndMods(static_cast<std::uint32_t>(instanceId));
        });

        _ui->on_check_mods([this, weakUi](int instanceId) {
            if (instanceId <= 0)
                return;
            std::uint32_t targetId = static_cast<std::uint32_t>(instanceId);

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Scanning mod dependencies and conflicts...");
            }

            enqueueTask([this, weakUi, targetId]() {
                _app->checkInstanceMods(targetId);
                slint::invoke_from_event_loop([this, weakUi, targetId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(targetId);
                    }
                });
            });
        });

        _ui->on_update_mods([this, weakUi](int instanceId) {
            if (instanceId <= 0)
                return;
            std::uint32_t targetId = static_cast<std::uint32_t>(instanceId);

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_progress(-1.0f);
                (*ui)->set_status_text("Solving Modrinth dependency graph...");
            }

            enqueueTask([this, weakUi, targetId]() {
                _app->updateInstanceMods(targetId);
                slint::invoke_from_event_loop([this, weakUi, targetId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(targetId);
                    }
                });
            });
        });

        _ui->on_open_modrinth([weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->set_modrinth_dialog_visible(true);
        });

        _ui->on_search_modrinth([this, weakUi](slint::SharedString query, slint::SharedString projectType) {
            std::string cleanQuery = trimWhitespace(std::string(query));
            std::string cleanType = trimWhitespace(std::string(projectType));
            if (cleanQuery.empty())
                return;

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_modrinth_searching(true);
                (*ui)->set_status_text("Searching Modrinth...");
            }

            enqueueTask([this, weakUi, cleanQuery, cleanType]() {
                auto hits = _app->modrinth().searchProjects(cleanQuery, cleanType, 15);
                slint::invoke_from_event_loop([this, weakUi, hits]() {
                    _lastSearchHits = hits;
                    if (auto ui = weakUi.lock())
                    {
                        std::vector<ModrinthItem> items;
                        items.reserve(hits.size());
                        for (const auto& h : hits)
                        {
                            ModrinthItem item;
                            item.project_id = h.projectId;
                            item.slug = h.slug;
                            item.title = h.title;
                            item.description = h.description;
                            item.project_type = h.projectType;
                            item.author = h.author;
                            item.downloads = formatDownloads(h.downloads);
                            items.push_back(std::move(item));
                        }
                        (*ui)->set_modrinth_results(
                            std::make_shared<slint::VectorModel<ModrinthItem>>(std::move(items))
                        );
                        (*ui)->set_modrinth_searching(false);
                        (*ui)->set_status_text(("Found " + std::to_string(hits.size()) + " Modrinth result(s).").c_str());
                    }
                });
            });
        });

        _ui->on_install_modrinth([this, weakUi](int resultIndex) {
            std::uint32_t instanceId = _selectedInstanceId.load();
            if (resultIndex < 0 || static_cast<std::size_t>(resultIndex) >= _lastSearchHits.size())
                return;

            ModrinthSearchHit selectedHit = _lastSearchHits[static_cast<std::size_t>(resultIndex)];
            if (selectedHit.projectType != "modpack" && instanceId == 0)
                return;

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_modrinth_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text(("Installing " + selectedHit.title + "...").c_str());
            }

            enqueueTask([this, weakUi, selectedHit, instanceId]() {
                bool ok = _app->installModrinthProject(selectedHit, instanceId);
                slint::invoke_from_event_loop([this, weakUi, ok, instanceId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(instanceId != 0 ? std::optional<std::uint32_t>(instanceId) : std::nullopt);
                        if (!ok)
                            (*ui)->set_status_text("Failed to install project from Modrinth.");
                    }
                });
            });
        });

        _ui->on_open_instance_folder([this](int id) {
            if (id <= 0)
                return;
            auto instance = _app->instances().getInstanceById(static_cast<std::uint32_t>(id));
            if (instance.has_value())
                openPathInDesktop(instance->gameDirectory);
        });

        _ui->on_browse_files([]() {
            openPathInDesktop(StorageHandler::getStoragePath());
        });

        _ui->on_save_settings([this, weakUi](LauncherSettings s) {
            GlobalLauncherSettings updated = _app->settings();
            updated.defaultPlayerName = trimWhitespace(std::string(s.default_player_name));
            if (updated.defaultPlayerName.empty())
                updated.defaultPlayerName = "Player";
            updated.defaultMaxMemoryMb = std::clamp(s.default_max_memory_mb, 512, 65536);
            updated.downloadWorkerCount = static_cast<std::size_t>(std::clamp(s.download_worker_count, 1, 32));
            updated.jreVendor = std::string(s.jre_vendor).empty() ? "mojang" : std::string(s.jre_vendor);
            updated.useColorOutput = s.use_color_output;
            updated.hideTerminalOnLaunch = s.hide_on_launch;

            _app->saveSettings(updated);
            refreshSettingsAndAccount();
            if (auto ui = weakUi.lock())
                (*ui)->set_status_text("Settings saved.");
        });

        _ui->on_set_offline_account([this, weakUi](slint::SharedString name) {
            std::string cleanName = trimWhitespace(std::string(name));
            if (cleanName.empty())
                return;

            AuthAccount offline;
            offline.accountType = "offline";
            offline.username = cleanName;
            AccountManager::saveActiveAccount(offline);

            refreshSettingsAndAccount();
            if (auto ui = weakUi.lock())
                (*ui)->set_status_text(("Switched to offline account '" + cleanName + "'.").c_str());
        });

        _ui->on_open_login([weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->set_login_dialog_visible(true);
        });

        _ui->on_submit_login([this, weakUi](
            slint::SharedString serverUrl,
            slint::SharedString email,
            slint::SharedString password)
        {
            std::string cleanServer = trimWhitespace(std::string(serverUrl));
            std::string cleanEmail = trimWhitespace(std::string(email));
            std::string cleanPass = std::string(password);
            if (cleanServer.empty() || cleanEmail.empty() || cleanPass.empty())
                return;

            if (auto ui = weakUi.lock())
            {
                (*ui)->set_login_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Authenticating with auth server...");
            }

            enqueueTask([this, weakUi, cleanServer, cleanEmail, cleanPass]() {
                auto account = AccountManager::loginCustomYggdrasil(cleanServer, cleanEmail, cleanPass);
                slint::invoke_from_event_loop([this, weakUi, account]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        refreshSettingsAndAccount();
                        if (!account.has_value())
                            (*ui)->set_status_text("Authentication failed. Check server URL and credentials.");
                    }
                });
            });
        });

        _ui->on_logout([this, weakUi]() {
            AccountManager::clearActiveAccount();
            refreshSettingsAndAccount();
            if (auto ui = weakUi.lock())
                (*ui)->set_status_text("Signed out.");
        });

        _ui->on_open_shared_login([weakUi]() {
            if (auto ui = weakUi.lock())
                (*ui)->set_shared_login_dialog_visible(true);
        });

        _ui->on_submit_shared_login([this, weakUi](slint::SharedString token) {
            if (!_ready.load(std::memory_order_acquire) || !_app)
                return;
            std::string cleanToken = trimWhitespace(std::string(token));
            if (cleanToken.empty())
                return;
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_shared_login_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Validating Modrinth token...");
            }
            enqueueTask([this, weakUi, cleanToken]() {
                bool ok = _app->sharedLogin(cleanToken);
                slint::invoke_from_event_loop([this, weakUi, ok]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        refreshSettingsAndAccount();
                        if (!ok)
                            (*ui)->set_status_text("Modrinth token validation failed.");
                    }
                });
            });
        });

        _ui->on_shared_logout([this, weakUi]() {
            if (!_ready.load(std::memory_order_acquire) || !_app)
                return;
            _app->sharedLogout();
            refreshSettingsAndAccount();
            if (auto ui = weakUi.lock())
                (*ui)->set_status_text("Signed out of Modrinth Shared Instances.");
        });

        _ui->on_join_shared([this, weakUi]() {
            if (!_ready.load(std::memory_order_acquire) || !_app)
                return;
            if (auto ui = weakUi.lock())
            {
                if (!_app->sharedAccountInfo().signedIn)
                {
                    (*ui)->set_shared_login_dialog_visible(true);
                    (*ui)->set_status_text("Sign in with a Modrinth token first to join a shared instance.");
                    return;
                }
                (*ui)->set_create_dialog_mode(2);
                (*ui)->set_create_dialog_visible(true);
            }
        });

        _ui->on_submit_join_shared([this, weakUi](slint::SharedString inviteRef) {
            if (!_ready.load(std::memory_order_acquire) || !_app)
                return;
            std::string cleanRef = trimWhitespace(std::string(inviteRef));
            if (cleanRef.empty())
                return;
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_create_dialog_visible(false);
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Joining shared instance...");
            }
            enqueueTask([this, weakUi, cleanRef]() {
                auto newId = _app->joinSharedInstance(cleanRef);
                slint::invoke_from_event_loop([this, weakUi, newId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        if (newId.has_value() && *newId != 0)
                        {
                            _selectedInstanceId.store(*newId);
                            refreshInstancesAndMods(*newId);
                            (*ui)->set_page(1);
                        }
                    }
                });
            });
        });

        _ui->on_share_create([this, weakUi](int id) {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;
            if (!_app->sharedAccountInfo().signedIn)
            {
                if (auto ui = weakUi.lock())
                {
                    (*ui)->set_shared_login_dialog_visible(true);
                    (*ui)->set_status_text("Sign in with a Modrinth token first to share an instance.");
                }
                return;
            }
            std::uint32_t targetId = static_cast<std::uint32_t>(id);
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Creating and publishing shared instance...");
            }
            enqueueTask([this, weakUi, targetId]() {
                _app->createSharedInstance(targetId);
                slint::invoke_from_event_loop([this, weakUi, targetId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(targetId);
                    }
                });
            });
        });

        _ui->on_share_push([this, weakUi](int id) {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;
            if (!_app->sharedAccountInfo().signedIn)
            {
                if (auto ui = weakUi.lock())
                    (*ui)->set_shared_login_dialog_visible(true);
                return;
            }
            std::uint32_t targetId = static_cast<std::uint32_t>(id);
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Publishing shared instance update...");
            }
            enqueueTask([this, weakUi, targetId]() {
                _app->pushSharedInstance(targetId);
                slint::invoke_from_event_loop([this, weakUi, targetId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(targetId);
                    }
                });
            });
        });

        _ui->on_share_invite([this, weakUi](int id) {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;
            if (!_app->sharedAccountInfo().signedIn)
            {
                if (auto ui = weakUi.lock())
                    (*ui)->set_shared_login_dialog_visible(true);
                return;
            }
            std::uint32_t targetId = static_cast<std::uint32_t>(id);
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Creating shared invite link...");
            }
            enqueueTask([this, weakUi, targetId]() {
                auto url = _app->createSharedInvite(targetId);
                slint::invoke_from_event_loop([weakUi, url]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        if (url.has_value())
                        {
                            (*ui)->set_shared_invite_url(slint::SharedString(*url));
                            (*ui)->set_shared_invite_dialog_visible(true);
                        }
                    }
                });
            });
        });

        _ui->on_share_sync([this, weakUi](int id) {
            if (id <= 0 || !_ready.load(std::memory_order_acquire) || !_app)
                return;
            if (!_app->sharedAccountInfo().signedIn)
            {
                if (auto ui = weakUi.lock())
                    (*ui)->set_shared_login_dialog_visible(true);
                return;
            }
            std::uint32_t targetId = static_cast<std::uint32_t>(id);
            if (auto ui = weakUi.lock())
            {
                (*ui)->set_busy(true);
                (*ui)->set_status_text("Syncing shared instance...");
            }
            enqueueTask([this, weakUi, targetId]() {
                _app->syncSharedInstance(targetId);
                slint::invoke_from_event_loop([this, weakUi, targetId]() {
                    if (auto ui = weakUi.lock())
                    {
                        (*ui)->set_busy(false);
                        (*ui)->set_progress(-1.0f);
                        refreshInstancesAndMods(targetId);
                    }
                });
            });
        });

        _ui->on_copy_text([weakUi](slint::SharedString text) {
            bool ok = copyTextToClipboard(std::string(text));
            if (auto ui = weakUi.lock())
                (*ui)->set_status_text(ok ? "Copied invite link to clipboard." : "Could not access clipboard; copy the URL manually.");
        });
    }

    void GuiController::refreshInstancesAndMods(std::optional<std::uint32_t> selectId)
    {
        if (!_ready.load(std::memory_order_acquire) || !_app)
            return;
        auto allInstances = _app->instances().listInstances();
        std::uint32_t runningId = _runningInstanceId.load();

        std::vector<InstanceItem> slintInstances;
        slintInstances.reserve(allInstances.size());
        for (const auto& inst : allInstances)
            slintInstances.push_back(toSlintInstance(inst, runningId));

        _ui->set_instances(
            std::make_shared<slint::VectorModel<InstanceItem>>(std::move(slintInstances))
        );

        if (allInstances.empty())
        {
            _selectedInstanceId.store(0);
            _ui->set_has_selected_instance(false);
            _ui->set_has_active_instance(false);
            _ui->set_mods(std::make_shared<slint::VectorModel<ModItem>>());
            return;
        }

        std::uint32_t targetId = selectId.value_or(_selectedInstanceId.load());
        auto selectedIt = std::find_if(allInstances.begin(), allInstances.end(), [targetId](const InstanceConfig& c) {
            return c.id == targetId;
        });
        if (selectedIt == allInstances.end())
            selectedIt = allInstances.begin();

        _selectedInstanceId.store(selectedIt->id);
        InstanceItem activeItem = toSlintInstance(*selectedIt, runningId);

        _ui->set_selected_instance(activeItem);
        _ui->set_has_selected_instance(true);
        _ui->set_active_instance(activeItem);
        _ui->set_has_active_instance(true);

        auto modEntries = _app->listInstanceMods(selectedIt->id);
        std::vector<ModItem> slintMods;
        slintMods.reserve(modEntries.size());
        for (const auto& m : modEntries)
        {
            ModItem item;
            item.file_name = m.displayName;
            item.size = formatBytes(m.sizeBytes);
            item.enabled = m.enabled;
            slintMods.push_back(std::move(item));
        }

        _ui->set_mods(std::make_shared<slint::VectorModel<ModItem>>(std::move(slintMods)));
    }

    void GuiController::refreshSettingsAndAccount()
    {
        if (!_ready.load(std::memory_order_acquire) || !_app)
            return;
        const auto& cfg = _app->settings();

        LauncherSettings slintSettings;
        slintSettings.default_player_name = cfg.defaultPlayerName;
        slintSettings.default_max_memory_mb = cfg.defaultMaxMemoryMb;
        slintSettings.download_worker_count = static_cast<int>(cfg.downloadWorkerCount);
        slintSettings.jre_vendor = cfg.jreVendor;
        slintSettings.use_color_output = cfg.useColorOutput;
        slintSettings.hide_on_launch = cfg.hideTerminalOnLaunch;
        _ui->set_settings(slintSettings);

        std::vector<slint::SharedString> vendors = {"mojang"};
        if (cfg.jreVendor != "mojang" && !cfg.jreVendor.empty())
            vendors.emplace_back(cfg.jreVendor);
        _ui->set_jre_vendors(
            std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(vendors))
        );

        auto activeAccount = AccountManager::loadActiveAccount();
        if (activeAccount.has_value())
        {
            if (activeAccount->isCustomAuth())
                _ui->set_account_name((activeAccount->username + " (" + activeAccount->authServerUrl + ")").c_str());
            else
                _ui->set_account_name((activeAccount->username + " (Offline)").c_str());
        }
        else
        {
            _ui->set_account_name("");
        }

        const auto sharedAccount = _app->sharedAccountInfo();
        _ui->set_shared_account_name(sharedAccount.signedIn ? slint::SharedString(sharedAccount.username) : slint::SharedString(""));
    }

    void GuiController::applyNewsToUi(const std::vector<NewsItem>& allItems)
    {
        applyNewsToWindow(_ui, allItems);
    }

    void GuiController::populateInitialNews()
    {
        bool cacheFresh = false;
        auto cached = loadNewsCache(cacheFresh);
        if (!cached.empty())
        {
            applyNewsToUi(toSlintNews(cached));
        }
        else
        {
            applyNewsToUi({
                {"IRMH Launcher", "Fetching latest updates from github.com/kyuQee/irmh...", "v0.1.0"}
            });
        }

        if (!cacheFresh)
            fetchGithubNewsAsync();
    }

    void GuiController::fetchGithubNewsAsync()
    {
        slint::ComponentWeakHandle<MainWindow> weakUi(_ui);
        _newsThread = std::thread([this, weakUi]() {
            std::vector<RawNewsEntry> fetched;

            // 1. Prefer published GitHub releases
            if (auto releases = fetchGithubJson(GITHUB_RELEASES_API, _newsStopping);
                releases.has_value() && releases->is_array())
            {
                for (const auto& rel : *releases)
                {
                    if (!rel.is_object() || rel.value("draft", false))
                        continue;

                    std::string tag = safeJsonString(rel, "tag_name");
                    std::string title = safeJsonString(rel, "name");
                    if (title.empty())
                        title = tag.empty() ? "Release" : ("Release " + tag);

                    std::string subtitle = cleanMarkdownLine(safeJsonString(rel, "body"));
                    if (subtitle.empty())
                        subtitle = tag.empty() ? "New release on GitHub" : ("Tag " + tag + " on GitHub");

                    std::string date = formatIsoDate(safeJsonString(rel, "published_at"));
                    fetched.push_back({std::move(title), std::move(subtitle), std::move(date)});
                }
            }

            // 2. Fallback / top-up with recent commits when releases are sparse or absent
            if (fetched.size() < 3 && !_newsStopping.load(std::memory_order_relaxed))
            {
                if (auto commits = fetchGithubJson(GITHUB_COMMITS_API, _newsStopping);
                    commits.has_value() && commits->is_array())
                {
                    for (const auto& item : *commits)
                    {
                        if (!item.is_object() || !item.contains("commit") || !item["commit"].is_object())
                            continue;

                        const auto& commit = item["commit"];
                        std::string fullMsg = safeJsonString(commit, "message");
                        std::string title;
                        std::string bodySummary;

                        std::size_t nl = fullMsg.find('\n');
                        if (nl == std::string::npos)
                        {
                            title = trimNewsWhitespace(fullMsg);
                        }
                        else
                        {
                            title = trimNewsWhitespace(fullMsg.substr(0, nl));
                            bodySummary = cleanMarkdownLine(fullMsg.substr(nl + 1));
                        }
                        if (title.empty())
                            continue;

                        std::string author = "kyuQee";
                        std::string date;
                        if (commit.contains("author") && commit["author"].is_object())
                        {
                            std::string a = safeJsonString(commit["author"], "name");
                            if (!a.empty())
                                author = a;
                            date = formatIsoDate(safeJsonString(commit["author"], "date"));
                        }

                        std::string sha = safeJsonString(item, "sha");
                        std::string shortSha = sha.size() >= 7 ? sha.substr(0, 7) : sha;
                        std::string subtitle = !bodySummary.empty()
                            ? bodySummary
                            : ("Commit " + shortSha + " by " + author);

                        fetched.push_back({std::move(title), std::move(subtitle), std::move(date)});
                        if (fetched.size() >= 10)
                            break;
                    }
                }
            }

            if (fetched.empty() || _newsStopping.load(std::memory_order_relaxed))
                return;

            saveNewsCache(fetched);
            slint::invoke_from_event_loop([weakUi, fetched = std::move(fetched)]() {
                if (auto ui = weakUi.lock())
                    applyNewsToWindow(*ui, toSlintNews(fetched));
            });
        });
    }
}

#endif // IRMH_HAS_GUI
