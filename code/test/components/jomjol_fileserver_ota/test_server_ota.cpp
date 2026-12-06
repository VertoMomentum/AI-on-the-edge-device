#include <unity.h>
#include <ota_pull_helpers.h>

void test_ota_repo_validation()
{
    TEST_ASSERT_TRUE(isValidGitHubRepo("VertoMomentum/AI-on-the-edge-device"));
    TEST_ASSERT_TRUE(isValidGitHubRepo("jomjol/AI-on-the-edge-device"));
    TEST_ASSERT_TRUE(isValidGitHubRepo("user_1.test-org/repo_2.name-x"));

    TEST_ASSERT_FALSE(isValidGitHubRepo(""));
    TEST_ASSERT_FALSE(isValidGitHubRepo("noslash"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("/repo"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("owner/"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("owner/repo/extra"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("../repo"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("owner/.."));
    TEST_ASSERT_FALSE(isValidGitHubRepo("./repo"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("owner/repo with space"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("owner/repo?foo=bar"));
    TEST_ASSERT_FALSE(isValidGitHubRepo("https://github.com/owner/repo"));
}

void test_ota_url_validation()
{
    TEST_ASSERT_TRUE(isValidPullOtaUrl("https://github.com/VertoMomentum/AI-on-the-edge-device/releases/download/v1.0.0/AI-on-the-edge-device__update__v1.0.0.zip"));
    TEST_ASSERT_TRUE(isValidPullOtaUrl("http://192.168.1.10:8080/firmware.bin"));
    TEST_ASSERT_TRUE(isValidPullOtaUrl("HTTPS://example.com/ota.zip?token=abc123"));

    TEST_ASSERT_FALSE(isValidPullOtaUrl(""));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("ftp://example.com/update.zip"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("file:///sdcard/firmware.bin"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("https://"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("https:///path/file.zip"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("https://example.com/with space.zip"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("https://example.com/bad\nheader.zip"));
    TEST_ASSERT_FALSE(isValidPullOtaUrl("javascript:alert(1)"));
}

void test_ota_filename_sanitization()
{
    const std::string ghUrl =
        "https://github.com/VertoMomentum/AI-on-the-edge-device/releases/download/v1.0.0/AI-on-the-edge-device__update__v1.0.0.zip";

    // Explicit valid filenames
    TEST_ASSERT_EQUAL_STRING(
        "AI-on-the-edge-device__update__v1.0.0.zip",
        sanitizeOtaFilename("AI-on-the-edge-device__update__v1.0.0.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "firmware.bin",
        sanitizeOtaFilename("firmware.bin", "https://example.com/other.bin").c_str());

    // Derived from URL (including query string)
    TEST_ASSERT_EQUAL_STRING(
        "AI-on-the-edge-device__update__v1.0.0.zip",
        sanitizeOtaFilename("", ghUrl + "?sig=abc123#frag").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "firmware_v1.bin",
        sanitizeOtaFilename("", "http://192.168.1.2/files/firmware_v1.bin").c_str());

    // Path traversal and unsafe filename rejection
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("../update.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("sub/update.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("sub\\update.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("..zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename(".hidden.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("bad name.zip", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("evil.txt", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("index.html", ghUrl).c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("", "https://example.com/download/..%2Fevil.zip").c_str());
    TEST_ASSERT_EQUAL_STRING("", sanitizeOtaFilename("", "https://example.com/no-extension").c_str());
}

void test_ota_magic_header_and_progress()
{
    const uint8_t zipHdr[2] = {'P', 'K'};
    const uint8_t binHdr[2] = {0xE9, 0x04};
    const uint8_t htmlHdr[2] = {'<', '!'};

    TEST_ASSERT_TRUE(isValidOtaMagicHeader("update.zip", zipHdr, sizeof(zipHdr)));
    TEST_ASSERT_TRUE(isValidOtaMagicHeader("UPDATE.ZIP", zipHdr, sizeof(zipHdr)));
    TEST_ASSERT_FALSE(isValidOtaMagicHeader("update.zip", htmlHdr, sizeof(htmlHdr)));
    TEST_ASSERT_FALSE(isValidOtaMagicHeader("update.zip", zipHdr, 1));

    TEST_ASSERT_TRUE(isValidOtaMagicHeader("firmware.bin", binHdr, sizeof(binHdr)));
    TEST_ASSERT_FALSE(isValidOtaMagicHeader("firmware.bin", htmlHdr, sizeof(htmlHdr)));
    TEST_ASSERT_FALSE(isValidOtaMagicHeader("firmware.txt", binHdr, sizeof(binHdr)));

    TEST_ASSERT_EQUAL_INT(0, computePullOtaProgress(0, 1000, false));
    TEST_ASSERT_EQUAL_INT(0, computePullOtaProgress(500, 0, false));
    TEST_ASSERT_EQUAL_INT(50, computePullOtaProgress(500, 1000, false));
    TEST_ASSERT_EQUAL_INT(99, computePullOtaProgress(1000, 1000, false));
    TEST_ASSERT_EQUAL_INT(100, computePullOtaProgress(1000, 1000, true));

    TEST_ASSERT_EQUAL_STRING("idle", pullOtaStateToString(PullOtaState::IDLE));
    TEST_ASSERT_EQUAL_STRING("downloading", pullOtaStateToString(PullOtaState::DOWNLOADING));
    TEST_ASSERT_EQUAL_STRING("installing", pullOtaStateToString(PullOtaState::INSTALLING));
    TEST_ASSERT_EQUAL_STRING("failed", pullOtaStateToString(PullOtaState::FAILED));
}

void test_server_ota()
{
    test_ota_repo_validation();
    test_ota_url_validation();
    test_ota_filename_sanitization();
    test_ota_magic_header_and_progress();
}
