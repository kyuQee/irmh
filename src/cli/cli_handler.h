#ifndef IRMH_CLI_HANDLER_H
#define IRMH_CLI_HANDLER_H

#include <cstdarg>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>

namespace irmh
{
    class Console
    {
    public:
        using LogListener = std::function<void(const std::string& level, const std::string& message)>;

        static bool initializeFileLogging(const std::filesystem::path& logsDirectory);
        static void shutdownFileLogging();
        static void setColorEnabled(bool enabled);
        static void setDebugStdoutEnabled(bool enabled);
        static void setLogListener(LogListener listener);

        // Clean user-facing Pacman/Yay-style output
        static void section(const char* format, ...);
        static void step(const char* format, ...);
        static void success(const char* format, ...);
        static void plain(const char* format, ...);

        // Structured logging (debug goes to log file only by default)
        static void print(const char* tag, const char* format, ...);
        static void info(const char* tag, const char* format, ...);
        static void warn(const char* tag, const char* format, ...);
        static void error(const char* tag, const char* format, ...);
        static void debug(const char* tag, const char* format, ...);

    private:
        static std::string formatString(const char* format, va_list args);
        static void writeToLogFile(const char* level, const char* tag, const std::string& message);
        static void notifyListener(const char* level, const std::string& message);

        static std::mutex _logMutex;
        static std::ofstream _logFile;
        static bool _colorEnabled;
        static bool _debugStdoutEnabled;
        static LogListener _logListener;
    };
}

#endif
