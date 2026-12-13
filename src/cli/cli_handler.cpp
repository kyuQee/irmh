#include "cli_handler.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace irmh
{
    std::mutex Console::_logMutex;
    std::ofstream Console::_logFile;
    bool Console::_colorEnabled = true;
    bool Console::_debugStdoutEnabled = false;
    Console::LogListener Console::_logListener = nullptr;

    namespace
    {
        constexpr const char* COLOR_RESET  = "\033[0m";
        constexpr const char* COLOR_BOLD   = "\033[1m";
        constexpr const char* COLOR_BLUE   = "\033[1;34m";
        constexpr const char* COLOR_GREEN  = "\033[1;32m";
        constexpr const char* COLOR_YELLOW = "\033[1;33m";
        constexpr const char* COLOR_RED    = "\033[1;31m";
        constexpr const char* COLOR_CYAN   = "\033[1;36m";
        constexpr const char* COLOR_DIM    = "\033[2m";

        std::string currentTimestamp(const char* pattern)
        {
            auto now = std::chrono::system_clock::now();
            std::time_t rawTime = std::chrono::system_clock::to_time_t(now);
            std::tm localTime{};
#ifdef _WIN32
            localtime_s(&localTime, &rawTime);
#else
            localtime_r(&rawTime, &localTime);
#endif
            std::ostringstream stream;
            stream << std::put_time(&localTime, pattern);
            return stream.str();
        }
    }

    void Console::setColorEnabled(bool enabled)
    {
        std::lock_guard lock(_logMutex);
        _colorEnabled = enabled;
#ifdef _WIN32
        if (enabled)
        {
            HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOut != INVALID_HANDLE_VALUE && hOut != nullptr)
            {
                DWORD mode = 0;
                if (GetConsoleMode(hOut, &mode))
                    SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
            }
        }
#endif
    }

    void Console::setDebugStdoutEnabled(bool enabled)
    {
        std::lock_guard lock(_logMutex);
        _debugStdoutEnabled = enabled;
    }

    void Console::setLogListener(LogListener listener)
    {
        std::lock_guard lock(_logMutex);
        _logListener = std::move(listener);
    }

    void Console::notifyListener(const char* level, const std::string& message)
    {
        LogListener listenerCopy;
        {
            std::lock_guard lock(_logMutex);
            listenerCopy = _logListener;
        }
        if (listenerCopy)
            listenerCopy(level, message);
    }

    bool Console::initializeFileLogging(const std::filesystem::path& logsDirectory)
    {
        std::lock_guard lock(_logMutex);
        if (_logFile.is_open())
            return true;

        std::error_code errorCode;
        std::filesystem::create_directories(logsDirectory, errorCode);
        if (errorCode)
            return false;

        std::filesystem::path logFilePath =
            logsDirectory / ("irmh-" + currentTimestamp("%Y%m%d-%H%M%S") + ".log");

        _logFile.open(logFilePath, std::ios::out | std::ios::app);
        return _logFile.is_open();
    }

    void Console::shutdownFileLogging()
    {
        std::lock_guard lock(_logMutex);
        if (_logFile.is_open())
        {
            _logFile.flush();
            _logFile.close();
        }
    }

    std::string Console::formatString(const char* format, va_list args)
    {
        va_list argsCopy;
        va_copy(argsCopy, args);
        int requiredLength = std::vsnprintf(nullptr, 0, format, argsCopy);
        va_end(argsCopy);

        if (requiredLength < 0)
            return "";

        std::vector<char> buffer(static_cast<std::size_t>(requiredLength) + 1);
        std::vsnprintf(buffer.data(), buffer.size(), format, args);
        return std::string(buffer.data());
    }

    void Console::writeToLogFile(const char* level, const char* tag, const std::string& message)
    {
        if (!_logFile.is_open())
            return;

        _logFile << "[" << currentTimestamp("%H:%M:%S") << "] [" << level << "] [" << tag << "] "
                 << message << '\n';
        _logFile.flush();
    }

    void Console::section(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s::%s %s%s%s\n", COLOR_BLUE, COLOR_RESET, COLOR_BOLD, message.c_str(), COLOR_RESET);
            else
                std::printf(":: %s\n", message.c_str());

            writeToLogFile("INFO", "CLI", message);
        }
        notifyListener("INFO", message);
    }

    void Console::step(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s==>%s %s\n", COLOR_GREEN, COLOR_RESET, message.c_str());
            else
                std::printf("==> %s\n", message.c_str());

            writeToLogFile("INFO", "CLI", message);
        }
        notifyListener("STEP", message);
    }

    void Console::success(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s[OK]%s %s\n", COLOR_GREEN, COLOR_RESET, message.c_str());
            else
                std::printf("[OK] %s\n", message.c_str());

            writeToLogFile("INFO", "CLI", message);
        }
        notifyListener("OK", message);
    }

    void Console::plain(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        std::lock_guard lock(_logMutex);
        std::printf("%s\n", message.c_str());
    }

    void Console::print(const char* tag, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        std::lock_guard lock(_logMutex);
        std::printf("  %s\n", message.c_str());
        writeToLogFile("INFO", tag, message);
    }

    void Console::info(const char* tag, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s ->%s %s\n", COLOR_CYAN, COLOR_RESET, message.c_str());
            else
                std::printf(" -> %s\n", message.c_str());

            writeToLogFile("INFO", tag, message);
        }
        notifyListener("INFO", message);
    }

    void Console::warn(const char* tag, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s==> WARNING:%s %s\n", COLOR_YELLOW, COLOR_RESET, message.c_str());
            else
                std::printf("==> WARNING: %s\n", message.c_str());

            writeToLogFile("WARN", tag, message);
        }
        notifyListener("WARN", message);
    }

    void Console::error(const char* tag, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        {
            std::lock_guard lock(_logMutex);
            if (_colorEnabled)
                std::printf("%s==> ERROR:%s %s\n", COLOR_RED, COLOR_RESET, message.c_str());
            else
                std::printf("==> ERROR: %s\n", message.c_str());

            writeToLogFile("ERROR", tag, message);
        }
        notifyListener("ERROR", message);
    }

    void Console::debug(const char* tag, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string message = formatString(format, args);
        va_end(args);

        std::lock_guard lock(_logMutex);
        writeToLogFile("DEBUG", tag, message);

        if (_debugStdoutEnabled)
        {
            if (_colorEnabled)
                std::printf("%s[DEBUG] [%s] %s%s\n", COLOR_DIM, tag, message.c_str(), COLOR_RESET);
            else
                std::printf("[DEBUG] [%s] %s\n", tag, message.c_str());
        }
    }
}
