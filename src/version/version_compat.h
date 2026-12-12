#ifndef IRMH_VERSION_COMPAT_H
#define IRMH_VERSION_COMPAT_H

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace irmh
{
    struct Version
    {
        int major = 0;
        int minor = 0;
        int patch = 0;
        std::string preRelease;
        std::string raw;

        static std::optional<Version> parse(const std::string& versionText);

        int compare(const Version& other) const;
        bool operator==(const Version& other) const { return compare(other) == 0; }
        bool operator!=(const Version& other) const { return compare(other) != 0; }
        bool operator<(const Version& other) const { return compare(other) < 0; }
        bool operator<=(const Version& other) const { return compare(other) <= 0; }
        bool operator>(const Version& other) const { return compare(other) > 0; }
        bool operator>=(const Version& other) const { return compare(other) >= 0; }
    };

    enum class CompareOperator
    {
        EQUAL,
        NOT_EQUAL,
        LESS,
        LESS_OR_EQUAL,
        GREATER,
        GREATER_OR_EQUAL,
        CARET,
        TILDE
    };

    struct VersionConstraint
    {
        CompareOperator op = CompareOperator::EQUAL;
        Version targetVersion;

        static std::vector<VersionConstraint> parseExpression(const std::string& expression);
        bool isSatisfiedBy(const Version& candidate) const;
    };

    struct PackageDescriptor
    {
        std::string id;
        std::string version;
        std::unordered_map<std::string, std::string> dependencies;
        std::unordered_map<std::string, std::string> conflicts;
    };

    struct CompatibilityReport
    {
        bool isCompatible = true;
        std::vector<std::string> errors;
        std::vector<std::string> warnings;
    };

    class CompatibilityResolver
    {
    public:
        static bool satisfiesExpression(
            const std::string& versionText,
            const std::string& constraintExpression
        );

        static CompatibilityReport resolvePackages(
            const std::vector<PackageDescriptor>& installedPackages
        );
    };
}

#endif
