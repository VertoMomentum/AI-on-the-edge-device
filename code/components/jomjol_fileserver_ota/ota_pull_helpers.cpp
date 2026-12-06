#include "ota_pull_helpers.h"

#include <cctype>

namespace
{

bool isRepoChar(unsigned char c)
{
    return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
}

bool isSafeFilenameChar(unsigned char c)
{
    return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-' || c == '(' || c == ')';
}

bool startsWithCaseInsensitive(const std::string &str, const char *prefix)
{
    size_t i = 0;
    while (prefix[i] != '\0')
    {
        if (i >= str.size())
        {
            return false;
        }
        if (std::tolower(static_cast<unsigned char>(str[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i])))
        {
            return false;
        }
        ++i;
    }
    return true;
}

bool endsWithCaseInsensitive(const std::string &str, const char *suffix)
{
    size_t suffixLen = 0;
    while (suffix[suffixLen] != '\0')
    {
        ++suffixLen;
    }
    if (str.size() < suffixLen)
    {
        return false;
    }
    size_t offset = str.size() - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i)
    {
        if (std::tolower(static_cast<unsigned char>(str[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i])))
        {
            return false;
        }
    }
    return true;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

std::string percentDecodeSegment(const std::string &input)
{
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i)
    {
        if (input[i] == '%' && i + 2 < input.size())
        {
            int hi = hexValue(input[i + 1]);
            int lo = hexValue(input[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
                if (decoded == 0)
                {
                    return ""; // Reject embedded NUL
                }
                out.push_back(static_cast<char>(decoded));
                i += 2;
                continue;
            }
        }
        out.push_back(input[i]);
    }
    return out;
}

} // namespace

const char *pullOtaStateToString(PullOtaState state)
{
    switch (state)
    {
    case PullOtaState::IDLE:
        return "idle";
    case PullOtaState::DOWNLOADING:
        return "downloading";
    case PullOtaState::INSTALLING:
        return "installing";
    case PullOtaState::FAILED:
        return "failed";
    }
    return "idle";
}

bool isValidGitHubRepo(const std::string &repo)
{
    if (repo.empty() || repo.size() > kMaxOtaRepoLength)
    {
        return false;
    }

    size_t slashPos = repo.find('/');
    if (slashPos == std::string::npos || slashPos == 0 || slashPos + 1 >= repo.size())
    {
        return false;
    }
    if (repo.find('/', slashPos + 1) != std::string::npos)
    {
        return false;
    }

    std::string owner = repo.substr(0, slashPos);
    std::string name = repo.substr(slashPos + 1);

    if (owner == "." || owner == ".." || name == "." || name == "..")
    {
        return false;
    }

    for (char c : owner)
    {
        if (!isRepoChar(static_cast<unsigned char>(c)))
        {
            return false;
        }
    }
    for (char c : name)
    {
        if (!isRepoChar(static_cast<unsigned char>(c)))
        {
            return false;
        }
    }

    return true;
}

bool isValidPullOtaUrl(const std::string &url)
{
    if (url.empty() || url.size() > kMaxOtaUrlLength)
    {
        return false;
    }

    size_t hostStart = 0;
    if (startsWithCaseInsensitive(url, "https://"))
    {
        hostStart = 8;
    }
    else if (startsWithCaseInsensitive(url, "http://"))
    {
        hostStart = 7;
    }
    else
    {
        return false;
    }

    if (hostStart >= url.size())
    {
        return false;
    }

    unsigned char firstHostChar = static_cast<unsigned char>(url[hostStart]);
    if (firstHostChar == '/' || firstHostChar == '?' || firstHostChar == '#' ||
        firstHostChar == ':' || firstHostChar == '@' || std::isspace(firstHostChar) != 0)
    {
        return false;
    }

    for (char ch : url)
    {
        unsigned char uc = static_cast<unsigned char>(ch);
        if (uc <= 0x20 || uc >= 0x7F || uc == '"' || uc == '<' || uc == '>')
        {
            return false;
        }
    }

    return true;
}

bool isAllowedPullOtaExtension(const std::string &filename)
{
    return endsWithCaseInsensitive(filename, ".zip") ||
           endsWithCaseInsensitive(filename, ".bin");
}

std::string extractFilenameFromUrl(const std::string &url)
{
    size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos)
    {
        return "";
    }

    size_t pathStart = url.find('/', schemeEnd + 3);
    if (pathStart == std::string::npos)
    {
        return "";
    }

    size_t pathEnd = url.find_first_of("?#", pathStart);
    std::string path = (pathEnd == std::string::npos)
                           ? url.substr(pathStart)
                           : url.substr(pathStart, pathEnd - pathStart);

    size_t lastSlash = path.find_last_of('/');
    if (lastSlash == std::string::npos || lastSlash + 1 >= path.size())
    {
        return "";
    }

    std::string rawSegment = path.substr(lastSlash + 1);
    return percentDecodeSegment(rawSegment);
}

std::string sanitizeOtaFilename(const std::string &rawFilename, const std::string &url)
{
    std::string candidate = rawFilename.empty() ? extractFilenameFromUrl(url) : rawFilename;

    if (candidate.empty() || candidate.size() > kMaxOtaFilenameLength)
    {
        return "";
    }

    // Explicitly reject hidden files and path traversal patterns
    if (candidate[0] == '.' ||
        candidate.find("..") != std::string::npos ||
        candidate.find('/') != std::string::npos ||
        candidate.find('\\') != std::string::npos)
    {
        return "";
    }

    for (char ch : candidate)
    {
        if (!isSafeFilenameChar(static_cast<unsigned char>(ch)))
        {
            return "";
        }
    }

    if (!isAllowedPullOtaExtension(candidate))
    {
        return "";
    }

    return candidate;
}

bool isValidOtaMagicHeader(const std::string &filename, const uint8_t *header, size_t headerLen)
{
    if (header == nullptr || headerLen == 0)
    {
        return false;
    }

    if (endsWithCaseInsensitive(filename, ".zip"))
    {
        return headerLen >= 2 && header[0] == 'P' && header[1] == 'K';
    }

    if (endsWithCaseInsensitive(filename, ".bin"))
    {
        // Standard ESP32 app image magic byte (ESP_IMAGE_HEADER_MAGIC = 0xE9)
        return headerLen >= 1 && header[0] == 0xE9;
    }

    return false;
}

int computePullOtaProgress(int64_t downloadedBytes, int64_t totalBytes, bool completed)
{
    if (completed)
    {
        return 100;
    }
    if (totalBytes <= 0 || downloadedBytes <= 0)
    {
        return 0;
    }
    if (downloadedBytes >= totalBytes)
    {
        return 99;
    }
    int pct = static_cast<int>((downloadedBytes * 100) / totalBytes);
    if (pct < 0)
        return 0;
    if (pct > 99)
        return 99;
    return pct;
}
