#ifndef IRMH_JRE_PROVIDER_H
#define IRMH_JRE_PROVIDER_H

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
            const std::string& runtimeComponentName
        ) = 0;
    };
}

#endif
