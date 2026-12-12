#ifndef IRMH_MOD_UPDATER_H
#define IRMH_MOD_UPDATER_H

#include "download/download_handler.h"
#include "instance/instance_manager.h"

#include <string>

namespace irmh
{
    class ModUpdater
    {
    public:
        static bool updateInstanceMods(
            const InstanceConfig& instance,
            DownloadHandler& downloadHandler,
            const std::string& targetMinecraftVersion = ""
        );
    };
}

#endif
