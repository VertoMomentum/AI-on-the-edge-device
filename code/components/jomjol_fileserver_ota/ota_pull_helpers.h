#pragma once

#ifndef OTA_PULL_HELPERS_H
#define OTA_PULL_HELPERS_H

#include <cstddef>
#include <cstdint>
#include <string>

static constexpr const char *kDefaultOtaGitHubRepo = "VertoMomentum/AI-on-the-edge-device";
static constexpr const char *kOtaSettingsFilePath = "/sdcard/config/ota_settings.json";
static constexpr size_t kMaxOtaRepoLength = 128;
static constexpr size_t kMaxOtaUrlLength = 2048;
static constexpr size_t kMaxOtaFilenameLength = 100;

enum class PullOtaState
{
    IDLE,
    DOWNLOADING,
    INSTALLING,
    FAILED
};

struct OtaSettings
{
    std::string repo = kDefaultOtaGitHubRepo;
    bool includePrereleases = false;
    bool autoCheck = true;
};

const char *pullOtaStateToString(PullOtaState state);

bool isValidGitHubRepo(const std::string &repo);
bool isValidPullOtaUrl(const std::string &url);
bool isAllowedPullOtaExtension(const std::string &filename);
std::string extractFilenameFromUrl(const std::string &url);
std::string sanitizeOtaFilename(const std::string &rawFilename, const std::string &url);
bool isValidOtaMagicHeader(const std::string &filename, const uint8_t *header, size_t headerLen);
int computePullOtaProgress(int64_t downloadedBytes, int64_t totalBytes, bool completed);

#endif // OTA_PULL_HELPERS_H
