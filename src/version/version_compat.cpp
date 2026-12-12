#include "version_compat.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace irmh
{
    static std::string trimWhitespace(const std::string& text)
    {
        auto start = std::find_if_not(text.begin(), text.end(), [](unsigned char ch) {
            return std::isspace(ch);
        });
        auto end = std::find_if_not(text.rbegin(), text.rend(), [](unsigned char ch) {
            return std::isspace(ch);
        }).base();

        if (start >= end)
            return "";
        return std::string(start, end);
    }

    static bool hasSuffix(const std::string& s, const char* suffix)
    {
        std::size_t len = std::char_traits<char>::length(suffix);
        return s.size() >= len && s.compare(s.size() - len, len, suffix) == 0;
    }

    std::optional<Version> Version::parse(const std::string& versionText)
    {
        std::string cleaned = trimWhitespace(versionText);
        if (cleaned.empty())
            return std::nullopt;

        Version parsed;
        parsed.raw = cleaned;

        std::size_t buildMetaPos = cleaned.find('+');
        if (buildMetaPos != std::string::npos)
            cleaned = cleaned.substr(0, buildMetaPos);

        std::size_t dashPos = cleaned.find('-');
        if (dashPos != std::string::npos)
        {
            parsed.preRelease = cleaned.substr(dashPos + 1);
            cleaned = cleaned.substr(0, dashPos);
        }

        std::stringstream stream(cleaned);
        std::string segment;
        std::vector<int> numericParts;

        while (std::getline(stream, segment, '.'))
        {
            if (segment.empty())
                return std::nullopt;
            try
            {
                numericParts.push_back(std::stoi(segment));
            }
            catch (...)
            {
                return std::nullopt;
            }
        }

        if (numericParts.empty())
            return std::nullopt;

        parsed.major = numericParts[0];
        if (numericParts.size() > 1)
            parsed.minor = numericParts[1];
        if (numericParts.size() > 2)
            parsed.patch = numericParts[2];

        return parsed;
    }

    int Version::compare(const Version& other) const
    {
        if (major != other.major)
            return major < other.major ? -1 : 1;
        if (minor != other.minor)
            return minor < other.minor ? -1 : 1;
        if (patch != other.patch)
            return patch < other.patch ? -1 : 1;

        if (preRelease.empty() && !other.preRelease.empty())
            return 1;
        if (!preRelease.empty() && other.preRelease.empty())
            return -1;
        if (preRelease != other.preRelease)
            return preRelease < other.preRelease ? -1 : 1;

        return 0;
    }

    std::vector<VersionConstraint> VersionConstraint::parseExpression(const std::string& expression)
    {
        std::vector<VersionConstraint> constraints;
        std::stringstream stream(expression);
        std::string token;

        while (std::getline(stream, token, ','))
        {
            token = trimWhitespace(token);
            if (token.empty() || token == "*")
                continue;

            CompareOperator op = CompareOperator::EQUAL;
            std::string versionPart = token;

            if (token.rfind(">=", 0) == 0)      { op = CompareOperator::GREATER_OR_EQUAL; versionPart = token.substr(2); }
            else if (token.rfind("<=", 0) == 0) { op = CompareOperator::LESS_OR_EQUAL;    versionPart = token.substr(2); }
            else if (token.rfind("!=", 0) == 0) { op = CompareOperator::NOT_EQUAL;        versionPart = token.substr(2); }
            else if (token.rfind("==", 0) == 0) { op = CompareOperator::EQUAL;            versionPart = token.substr(2); }
            else if (token[0] == '>')           { op = CompareOperator::GREATER;          versionPart = token.substr(1); }
            else if (token[0] == '<')           { op = CompareOperator::LESS;             versionPart = token.substr(1); }
            else if (token[0] == '=')           { op = CompareOperator::EQUAL;            versionPart = token.substr(1); }
            else if (token[0] == '^')           { op = CompareOperator::CARET;            versionPart = token.substr(1); }
            else if (token[0] == '~')           { op = CompareOperator::TILDE;            versionPart = token.substr(1); }

            versionPart = trimWhitespace(versionPart);
            if (hasSuffix(versionPart, ".x") || hasSuffix(versionPart, ".X") || hasSuffix(versionPart, ".*"))
            {
                versionPart = versionPart.substr(0, versionPart.size() - 2);
                if (op == CompareOperator::EQUAL)
                    op = CompareOperator::TILDE;
            }

            auto parsedVersion = Version::parse(versionPart);
            if (parsedVersion.has_value())
                constraints.push_back({op, *parsedVersion});
        }

        return constraints;
    }

    bool VersionConstraint::isSatisfiedBy(const Version& candidate) const
    {
        switch (op)
        {
        case CompareOperator::EQUAL:            return candidate == targetVersion;
        case CompareOperator::NOT_EQUAL:        return candidate != targetVersion;
        case CompareOperator::LESS:             return candidate < targetVersion;
        case CompareOperator::LESS_OR_EQUAL:    return candidate <= targetVersion;
        case CompareOperator::GREATER:          return candidate > targetVersion;
        case CompareOperator::GREATER_OR_EQUAL: return candidate >= targetVersion;
        case CompareOperator::CARET:
            return candidate >= targetVersion && candidate.major == targetVersion.major;
        case CompareOperator::TILDE:
            return candidate >= targetVersion &&
                   candidate.major == targetVersion.major &&
                   candidate.minor == targetVersion.minor;
        }
        return false;
    }

    bool CompatibilityResolver::satisfiesExpression(
        const std::string& versionText,
        const std::string& constraintExpression)
    {
        auto candidate = Version::parse(versionText);
        if (!candidate.has_value())
            return false;

        std::size_t start = 0;
        while (start <= constraintExpression.size())
        {
            std::size_t orPos = constraintExpression.find("||", start);
            std::string branch = (orPos == std::string::npos)
                ? constraintExpression.substr(start)
                : constraintExpression.substr(start, orPos - start);

            auto constraints = VersionConstraint::parseExpression(branch);
            bool branchOk = true;
            for (const auto& constraint : constraints)
            {
                if (!constraint.isSatisfiedBy(*candidate))
                {
                    branchOk = false;
                    break;
                }
            }
            if (branchOk)
                return true;

            if (orPos == std::string::npos)
                break;
            start = orPos + 2;
        }
        return false;
    }

    CompatibilityReport CompatibilityResolver::resolvePackages(
        const std::vector<PackageDescriptor>& installedPackages)
    {
        CompatibilityReport report;
        std::unordered_map<std::string, PackageDescriptor> packageIndex;

        for (const auto& package : installedPackages)
        {
            if (packageIndex.count(package.id))
            {
                report.isCompatible = false;
                report.errors.push_back("Duplicate package detected: " + package.id);
                continue;
            }
            packageIndex[package.id] = package;
        }

        for (const auto& package : installedPackages)
        {
            for (const auto& [dependencyId, requiredRange] : package.dependencies)
            {
                auto found = packageIndex.find(dependencyId);
                if (found == packageIndex.end())
                {
                    report.isCompatible = false;
                    report.errors.push_back(
                        package.id + " requires missing dependency '" + dependencyId + "' (" + requiredRange + ")"
                    );
                    continue;
                }

                if (!satisfiesExpression(found->second.version, requiredRange))
                {
                    report.isCompatible = false;
                    report.errors.push_back(
                        package.id + " requires '" + dependencyId + " " + requiredRange +
                        "', found " + found->second.version
                    );
                }
            }

            for (const auto& [conflictId, conflictRange] : package.conflicts)
            {
                auto found = packageIndex.find(conflictId);
                if (found != packageIndex.end() &&
                    satisfiesExpression(found->second.version, conflictRange))
                {
                    report.isCompatible = false;
                    report.errors.push_back(
                        package.id + " conflicts with '" + conflictId + " " + found->second.version +
                        "' (rule: " + conflictRange + ")"
                    );
                }
            }
        }

        return report;
    }
}
