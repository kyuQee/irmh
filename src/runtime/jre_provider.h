#ifndef IRMH_JRE_PROVIDER_H
#define IRMH_JRE_PROVIDER_H

#include "download/download_handler.h"

#include <filesystem>
#include <optional>
#include <string>

namespace irmh
{
    class JreProvider
    {
    public:
        virtual ~JreProvider() = default;

        virtual std::string getVendorName() const = 0;

        virtual std::optional<std::filesystem::path> ensureRuntimeInstalled(
            const std::string& runtimeComponentName,
            IntegrityMode integrityMode = IntegrityMode::FAST,
            IntegrityReport* outReport = nullptr
        ) = 0;
    };
}

#endif
