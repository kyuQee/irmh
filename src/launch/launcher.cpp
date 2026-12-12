#include "launcher.h"

#include "cli/cli_handler.h"
#include "storage/storage_handler.h"
#include "version/version_compat.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace
{
    constexpr const char* TAG = "Launcher";

    std::string generateOfflineUuid(const std::string& username)
    {
        std::string seed = "OfflinePlayer:" + username;
        std::uint64_t high = 14695981039346656037ULL;
        std::uint64_t low = 1099511628211ULL;

        for (unsigned char ch : seed)
        {
            high ^= ch;
            high *= 1099511628211ULL;
            low ^= static_cast<std::uint64_t>(ch) << 3;
            low *= 14695981039346656037ULL;
        }

        std::ostringstream stream;
        stream << std::hex << std::setfill('0')
               << std::setw(8) << static_cast<std::uint32_t>(high >> 32) << '-'
               << std::setw(4) << static_cast<std::uint16_t>((high >> 16) & 0xFFFF) << '-'
               << std::setw(4) << static_cast<std::uint16_t>((high & 0x0FFF) | 0x3000) << '-'
               << std::setw(4) << static_cast<std::uint16_t>(((low >> 48) & 0x3FFF) | 0x8000) << '-'
               << std::setw(12) << (low & 0xFFFFFFFFFFFFULL);
        return stream.str();
    }

    class TerminalVisibilityGuard
    {
    public:
        explicit TerminalVisibilityGuard(bool shouldHide)
            : _shouldHide(shouldHide)
        {
            if (!_shouldHide)
                return;

#ifdef _WIN32
            _consoleWindow = GetConsoleWindow();
            if (_consoleWindow)
                ShowWindow(_consoleWindow, SW_HIDE);
#else
            if (std::getenv("DISPLAY") != nullptr)
            {
                FILE* pipe = popen("xdotool getactivewindow 2>/dev/null", "r");
                if (pipe)
                {
                    char buffer[64]{};
                    if (std::fgets(buffer, sizeof(buffer), pipe) != nullptr)
                    {
                        _x11WindowId = buffer;
                        while (!_x11WindowId.empty() &&
                               (_x11WindowId.back() == '\n' || _x11WindowId.back() == '\r'))
                        {
                            _x11WindowId.pop_back();
                        }
                    }
                    pclose(pipe);
                }

                if (!_x11WindowId.empty())
                {
                    std::string hideCmd = "xdotool windowunmap " + _x11WindowId + " 2>/dev/null";
                    if (std::system(hideCmd.c_str()) == 0)
                        _hidden = true;
                }
            }
#endif
        }

        ~TerminalVisibilityGuard() { restore(); }

        void restore()
        {
            if (!_shouldHide)
                return;

#ifdef _WIN32
            if (_consoleWindow)
            {
                ShowWindow(_consoleWindow, SW_SHOW);
                SetForegroundWindow(_consoleWindow);
                _consoleWindow = nullptr;
            }
#else
            if (_hidden && !_x11WindowId.empty())
            {
                std::string showCmd = "xdotool windowmap " + _x11WindowId +
                                      " && xdotool windowactivate " + _x11WindowId + " 2>/dev/null";
                [[maybe_unused]] int rc = std::system(showCmd.c_str());
                _hidden = false;
            }
#endif
        }

    private:
        bool _shouldHide = false;
#ifdef _WIN32
        HWND _consoleWindow = nullptr;
#else
        std::string _x11WindowId;
        bool _hidden = false;
#endif
    };
}

namespace irmh
{
    LaunchAccount LaunchAccount::createOffline(const std::string& username)
    {
        LaunchAccount account;
        account.username = username.empty() ? "Player" : username;
        account.uuid = generateOfflineUuid(account.username);
        account.accessToken = "0";
        account.userType = "legacy";
        return account;
    }

    bool Launcher::launch(
        const InstanceConfig& instance,
        const ResolvedMinecraftVersion& version,
        const std::filesystem::path& javaExecutable,
        const LaunchAccount& account,
        bool hideTerminalDuringSession,
        bool waitForProcessExit,
        const std::function<void()>& onProcessStarted)
    {
#ifdef _WIN32
        constexpr char CLASSPATH_SEPARATOR = ';';
#else
        constexpr char CLASSPATH_SEPARATOR = ':';
#endif

        std::ostringstream classpathStream;
        for (std::size_t i = 0; i < version.classpathEntries.size(); ++i)
        {
            if (i > 0)
                classpathStream << CLASSPATH_SEPARATOR;
            classpathStream << version.classpathEntries[i].string();
        }

        std::vector<std::string> commandArgs = {
            javaExecutable.string(),
            "-Xmx" + std::to_string(instance.maxMemoryMb) + "M"
        };

        if (!account.authServerUrl.empty() && !account.authlibInjectorJarPath.empty())
        {
            Console::info(TAG, "Injecting authlib-injector (%s)", account.authServerUrl.c_str());
            commandArgs.push_back(
                "-javaagent:" + account.authlibInjectorJarPath.string() + "=" + account.authServerUrl
            );
            commandArgs.push_back("-Dauthlibinjector.side=client");
        }

        commandArgs.push_back("-cp");
        commandArgs.push_back(classpathStream.str());
        commandArgs.push_back(version.mainClass);
        commandArgs.push_back("--username");
        commandArgs.push_back(account.username);
        commandArgs.push_back("--version");
        commandArgs.push_back(version.versionId);
        commandArgs.push_back("--gameDir");
        commandArgs.push_back(instance.gameDirectory.string());
        commandArgs.push_back("--assetsDir");
        commandArgs.push_back(StorageHandler::getAssetsPath().string());
        commandArgs.push_back("--assetIndex");
        commandArgs.push_back(version.assetIndexId);
        commandArgs.push_back("--uuid");
        commandArgs.push_back(account.uuid);
        commandArgs.push_back("--accessToken");
        commandArgs.push_back(account.accessToken);
        commandArgs.push_back("--userType");
        commandArgs.push_back(account.userType);

        std::string authModeLabel = account.authServerUrl.empty() ? "offline" : account.authServerUrl;
        Console::step("Launching '%s' (MC %s, user: %s, auth: %s)...",
                      instance.name.c_str(), version.versionId.c_str(),
                      account.username.c_str(), authModeLabel.c_str());

        const bool shouldWait = hideTerminalDuringSession || waitForProcessExit;

#ifdef _WIN32
        std::ostringstream commandLine;
        for (const auto& arg : commandArgs)
            commandLine << "\"" << arg << "\" ";

        std::string cmdStr = commandLine.str();
        STARTUPINFOA startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        PROCESS_INFORMATION processInfo{};

        if (!CreateProcessA(
                nullptr, cmdStr.data(), nullptr, nullptr, FALSE,
                0, nullptr, instance.gameDirectory.string().c_str(),
                &startupInfo, &processInfo))
        {
            Console::error(TAG, "CreateProcessA failed");
            return false;
        }

        if (onProcessStarted)
            onProcessStarted();

        bool cleanExit = true;
        if (shouldWait)
        {
            TerminalVisibilityGuard guard(hideTerminalDuringSession);
            WaitForSingleObject(processInfo.hProcess, INFINITE);
            DWORD exitCode = 0;
            GetExitCodeProcess(processInfo.hProcess, &exitCode);
            guard.restore();

            if (exitCode == 0)
            {
                Console::success("Minecraft closed cleanly.");
            }
            else
            {
                Console::error(TAG, "Minecraft exited/crashed with code %lu", exitCode);
                cleanExit = false;
            }
        }

        CloseHandle(processInfo.hProcess);
        CloseHandle(processInfo.hThread);
        return cleanExit;
#else
        pid_t pid = fork();
        if (pid < 0)
        {
            Console::error(TAG, "fork() failed");
            return false;
        }

        if (pid == 0)
        {
            std::error_code errorCode;
            std::filesystem::current_path(instance.gameDirectory, errorCode);

            std::vector<char*> argv;
            argv.reserve(commandArgs.size() + 1);
            for (auto& arg : commandArgs)
                argv.push_back(arg.data());
            argv.push_back(nullptr);

            execvp(argv[0], argv.data());
            _exit(127);
        }

        Console::success("Minecraft started (PID: %d)", pid);

        if (onProcessStarted)
            onProcessStarted();

        if (shouldWait)
        {
            TerminalVisibilityGuard guard(hideTerminalDuringSession);
            int status = 0;
            waitpid(pid, &status, 0);
            guard.restore();

            if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            {
                Console::success("Minecraft closed cleanly.");
            }
            else if (WIFEXITED(status))
            {
                Console::error(TAG, "Minecraft exited/crashed with code %d", WEXITSTATUS(status));
                return false;
            }
            else if (WIFSIGNALED(status))
            {
                Console::error(TAG, "Minecraft terminated by signal %d", WTERMSIG(status));
                return false;
            }
        }

        return true;
#endif
    }
}
