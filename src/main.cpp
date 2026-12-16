#include "app/application.h"

#ifdef IRMH_HAS_GUI
#include "gui/gui_controller.h"
#endif

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace
{
    std::filesystem::path resolveExecutablePath(const char* argv0)
    {
        std::error_code errorCode;
#ifdef __linux__
        auto selfExe = std::filesystem::read_symlink("/proc/self/exe", errorCode);
        if (!errorCode && !selfExe.empty())
            return selfExe;
#endif
        auto canonicalPath = std::filesystem::weakly_canonical(argv0, errorCode);
        return errorCode ? std::filesystem::path(argv0) : canonicalPath;
    }

#ifdef _WIN32
    std::vector<std::string> splitCommandLine(const std::string& line)
    {
        std::vector<std::string> args;
        std::string current;
        bool inQuotes = false;
        for (char ch : line)
        {
            if (ch == '"')
            {
                inQuotes = !inQuotes;
            }
            else if (std::isspace(static_cast<unsigned char>(ch)) && !inQuotes)
            {
                if (!current.empty())
                {
                    args.push_back(std::move(current));
                    current.clear();
                }
            }
            else
            {
                current.push_back(ch);
            }
        }
        if (!current.empty())
            args.push_back(std::move(current));
        return args;
    }

    int runWindowsInteractiveRepl()
    {
        irmh::Application app;
        std::cout << "\033[1;34m::\033[0m \033[1mEntered IRMH Launcher environment\033[0m "
                     "(type \033[1mhelp\033[0m for commands, \033[1mquit\033[0m to leave)\n";
        std::string line;
        while (true)
        {
            std::cout << "\033[1;34m(irmh)\033[0m > " << std::flush;
            if (!std::getline(std::cin, line))
                break;
            auto args = splitCommandLine(line);
            if (args.empty())
                continue;
            if (args[0] == "quit" || args[0] == "exit")
                break;
            app.runCommand(args);
        }
        return 0;
    }
#endif

    int startInteractiveShellSession(const std::filesystem::path& irmhExecutablePath)
    {
#ifdef _WIN32
        (void)irmhExecutablePath;
        return runWindowsInteractiveRepl();
#else
        std::filesystem::path sessionDir =
            std::filesystem::current_path() / "irmh_data" / "cache" / "shell_env";
        std::error_code errorCode;
        std::filesystem::create_directories(sessionDir, errorCode);

        std::string binary = irmhExecutablePath.string();
        std::filesystem::path zshrcPath = sessionDir / ".zshrc";

        std::ofstream rcFile(zshrcPath);
        if (!rcFile.is_open())
        {
            std::cerr << "IRMH Launcher: failed to create shell session config\n";
            return 1;
        }

        rcFile << "if [[ -f \"$HOME/.zshrc\" ]]; then source \"$HOME/.zshrc\"; fi\n";
        rcFile << "export IRMH_BIN=\"" << binary << "\"\n";
        rcFile << "PROMPT=\"%F{blue}%B(irmh)%b%f ${PROMPT}\"\n\n";

        rcFile << "list()    { \"$IRMH_BIN\" list \"$@\"; }\n";
        rcFile << "create()  { \"$IRMH_BIN\" create \"$@\"; }\n";
        rcFile << "edit()    { \"$IRMH_BIN\" edit \"$@\"; }\n";
        rcFile << "import()  { \"$IRMH_BIN\" import \"$@\"; }\n";
        rcFile << "search()  { \"$IRMH_BIN\" search \"$@\"; }\n";
        rcFile << "mods()    { \"$IRMH_BIN\" mods \"$@\"; }\n";
        rcFile << "check()   { \"$IRMH_BIN\" check \"$@\"; }\n";
        rcFile << "update()  { \"$IRMH_BIN\" update \"$@\"; }\n";
        rcFile << "repair()  { \"$IRMH_BIN\" repair \"$@\"; }\n";
        rcFile << "launch()  { \"$IRMH_BIN\" launch \"$@\"; }\n";
        rcFile << "delete()  { \"$IRMH_BIN\" delete \"$@\"; }\n";
        rcFile << "account() { \"$IRMH_BIN\" account \"$@\"; }\n";
        rcFile << "config()  { \"$IRMH_BIN\" config \"$@\"; }\n";
        rcFile << "compat()  { \"$IRMH_BIN\" compat \"$@\"; }\n";
        rcFile << "shared()  { \"$IRMH_BIN\" shared \"$@\"; }\n";
        rcFile << "help()    { \"$IRMH_BIN\" help \"$@\"; }\n";
        rcFile << "quit()    { exit 0; }\n\n";

        rcFile << "echo '\\033[1;34m::\\033[0m \\033[1mEntered IRMH Launcher environment\\033[0m (type \\033[1mhelp\\033[0m for commands, \\033[1mquit\\033[0m to leave)'\n";
        rcFile.close();

        setenv("ZDOTDIR", sessionDir.string().c_str(), 1);

        char shellName[] = "zsh";
        char interactiveFlag[] = "-i";
        char* shellArgs[] = {shellName, interactiveFlag, nullptr};

        execvp("zsh", shellArgs);
        std::cerr << "IRMH Launcher: failed to launch zsh interactive session\n";
        return 1;
#endif
    }
}

int main(int argc, char* argv[])
{
    try
    {
#ifdef IRMH_HAS_GUI
        if (argc <= 1)
        {
            irmh::GuiController controller;
            return controller.run();
        }
        if (argc == 2 && std::string(argv[1]) == "--cli")
            return startInteractiveShellSession(resolveExecutablePath(argv[0]));
#else
        if (argc <= 1)
            return startInteractiveShellSession(resolveExecutablePath(argv[0]));
#endif

        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(argc - 1));
        for (int i = 1; i < argc; ++i)
            args.emplace_back(argv[i]);

        irmh::Application app;
        return app.runCommand(args);
    }
    catch (const std::exception& error)
    {
        std::cerr << "IRMH Launcher fatal error: " << error.what() << '\n';
        return 1;
    }
}
