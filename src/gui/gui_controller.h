#ifndef IRMH_GUI_CONTROLLER_H
#define IRMH_GUI_CONTROLLER_H

#ifdef IRMH_HAS_GUI

#include "app/application.h"
#include "main-window.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace irmh
{
    class GuiController
    {
    public:
        GuiController();
        ~GuiController();

        GuiController(const GuiController&) = delete;
        GuiController& operator=(const GuiController&) = delete;

        int run();

    private:
        void bindUiCallbacks();
        void setupBackendHooks();
        void enqueueTask(std::function<void()> task);
        void workerLoop();
        void shutdownWorker();

        void refreshInstancesAndMods(std::optional<std::uint32_t> selectId = std::nullopt);
        void refreshSettingsAndAccount();
        void populateInitialNews();
        void applyNewsToUi(const std::vector<NewsItem>& allItems);
        void fetchGithubNewsAsync();

        std::pair<int, int> askPrompt(
            const std::string& title,
            const std::string& message,
            const std::vector<std::string>& lines,
            bool selectable,
            const std::vector<std::string>& buttons
        );

        slint::ComponentHandle<MainWindow> _ui;
        std::unique_ptr<Application> _app;
        std::atomic<bool> _ready{false};

        std::mutex _queueMutex;
        std::condition_variable _queueCv;
        std::deque<std::function<void()>> _tasks;
        bool _stopping = false;
        std::thread _workerThread;

        std::atomic<bool> _newsStopping{false};
        std::thread _newsThread;

        std::mutex _promptMutex;
        std::shared_ptr<std::promise<std::pair<int, int>>> _pendingPrompt;

        std::atomic<std::uint32_t> _selectedInstanceId{0};
        std::atomic<std::uint32_t> _runningInstanceId{0};
        std::vector<ModrinthSearchHit> _lastSearchHits;
        int _heroIndex = 0;
        std::size_t _lastSplashIndex = static_cast<std::size_t>(-1);
    };
}

#endif // IRMH_HAS_GUI

#endif
