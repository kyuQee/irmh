#ifndef IRMH_MOJANG_JRE_PROVIDER_H
#define IRMH_MOJANG_JRE_PROVIDER_H

#include "jre_provider.h"
#include "download/download_handler.h"

namespace irmh
{
    class MojangJreProvider : public JreProvider
    {
    public:
        explicit MojangJreProvider(DownloadHandler& downloadHandler);

        std::string getVendorName() const override { return "Mojang"; }

        std::optional<std::filesystem::path> ensureRuntimeInstalled(
            const std::string& runtimeComponentName,
            IntegrityMode integrityMode = IntegrityMode::FAST,
            IntegrityReport* outReport = nullptr
        ) override;

    private:
        DownloadHandler& _downloadHandler;

        static std::string detectMojangPlatformKey();
    };
}

#endif
