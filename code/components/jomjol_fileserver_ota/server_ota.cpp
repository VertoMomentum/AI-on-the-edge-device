#include "server_ota.h"

#include <string>
#include <new>
#include "string.h"

#include "esp_private/esp_int_wdt.h"

#include <esp_task_wdt.h>

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_system.h"
#include "esp_log.h"
#include <esp_ota_ops.h>
#include "esp_http_client.h"
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include "esp_flash_partitions.h"
#include "esp_partition.h"
#include <nvs.h>
#include "esp_app_format.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "errno.h"
#include <cJSON.h>

#include <sys/stat.h>

#include "ota_pull_helpers.h"

#include "MainFlowControl.h"
#include "server_file.h"
#include "server_help.h"
#include "server_GPIO.h"
#ifdef ENABLE_MQTT
#include "interface_mqtt.h"
#endif // ENABLE_MQTT
#include "ClassControllCamera.h"
#include "connect_wlan.h"

#include "ClassLogFile.h"

#include "Helper.h"
#include "statusled.h"
#include "basic_auth.h"
#include "../../include/defines.h"

/*an ota data write buffer ready to write to the flash*/
static char ota_write_data[SERVER_OTA_SCRATCH_BUFSIZE + 1] = {0};

static const char *TAG = "OTA";

esp_err_t handler_reboot(httpd_req_t *req);
static bool ota_update_task(std::string fn);

std::string _file_name_update;
bool initial_setup = false;

namespace
{

constexpr size_t kPullOtaReadBufSize = 4096;
constexpr int kPullOtaHttpRxBufSize = 4096;
constexpr int kPullOtaHttpTxBufSize = 4096;
constexpr int kPullOtaHttpTimeoutMs = 30000;
constexpr int kPullOtaMaxRedirects = 10;
constexpr int kPullOtaMaxReadTimeouts = 3;
constexpr size_t kOtaPostMaxBodySize = 4096;
constexpr uint32_t kPullOtaTaskStackSize = 10240;

struct PullOtaStatus
{
    PullOtaState state = PullOtaState::IDLE;
    int progress = 0;
    int64_t downloadedBytes = 0;
    int64_t totalBytes = 0;
    std::string filename = "";
    std::string error = "";
};

struct PullOtaTaskParams
{
    std::string url;
    std::string filename;
    int64_t expectedSize = 0;
};

SemaphoreHandle_t s_pull_ota_mutex = nullptr;
PullOtaStatus s_pull_ota_status;

void ensurePullOtaMutex()
{
    if (s_pull_ota_mutex == nullptr)
    {
        s_pull_ota_mutex = xSemaphoreCreateMutex();
    }
}

bool isPullOtaInProgress()
{
    ensurePullOtaMutex();
    bool active = false;
    if (s_pull_ota_mutex != nullptr && xSemaphoreTake(s_pull_ota_mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        active = (s_pull_ota_status.state == PullOtaState::DOWNLOADING ||
                  s_pull_ota_status.state == PullOtaState::INSTALLING);
        xSemaphoreGive(s_pull_ota_mutex);
    }
    return active;
}

PullOtaStatus getPullOtaStatusSnapshot()
{
    ensurePullOtaMutex();
    PullOtaStatus snapshot;
    if (s_pull_ota_mutex != nullptr && xSemaphoreTake(s_pull_ota_mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        snapshot = s_pull_ota_status;
        xSemaphoreGive(s_pull_ota_mutex);
    }
    return snapshot;
}

void updatePullOtaProgress(int64_t downloaded, int64_t total, PullOtaState state, bool completed)
{
    ensurePullOtaMutex();
    if (s_pull_ota_mutex != nullptr && xSemaphoreTake(s_pull_ota_mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        s_pull_ota_status.state = state;
        s_pull_ota_status.downloadedBytes = downloaded;
        s_pull_ota_status.totalBytes = (total > 0) ? total : 0;
        s_pull_ota_status.progress = computePullOtaProgress(downloaded, total, completed);
        if (state != PullOtaState::FAILED)
        {
            s_pull_ota_status.error.clear();
        }
        xSemaphoreGive(s_pull_ota_mutex);
    }
}

void setPullOtaFailed(const std::string &errorMsg)
{
    LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Pull-OTA failed: " + errorMsg);
    ensurePullOtaMutex();
    if (s_pull_ota_mutex != nullptr && xSemaphoreTake(s_pull_ota_mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        s_pull_ota_status.state = PullOtaState::FAILED;
        s_pull_ota_status.error = errorMsg;
        xSemaphoreGive(s_pull_ota_mutex);
    }
}

OtaSettings loadOtaSettings()
{
    OtaSettings settings;
    FILE *fp = fopen(kOtaSettingsFilePath, "r");
    if (fp == nullptr)
    {
        return settings;
    }

    std::string content;
    char chunk[256];
    size_t readLen = 0;
    while ((readLen = fread(chunk, 1, sizeof(chunk), fp)) > 0 && content.size() < 2048)
    {
        content.append(chunk, readLen);
    }
    fclose(fp);

    if (content.empty())
    {
        return settings;
    }

    cJSON *root = cJSON_Parse(content.c_str());
    if (root == nullptr)
    {
        LogFile.WriteToFile(ESP_LOG_WARN, TAG, "Malformed ota_settings.json, using defaults");
        return settings;
    }

    if (cJSON_IsObject(root))
    {
        cJSON *repoItem = cJSON_GetObjectItemCaseSensitive(root, "repo");
        if (cJSON_IsString(repoItem) && repoItem->valuestring != nullptr &&
            isValidGitHubRepo(repoItem->valuestring))
        {
            settings.repo = repoItem->valuestring;
        }

        cJSON *preItem = cJSON_GetObjectItemCaseSensitive(root, "includePrereleases");
        if (cJSON_IsBool(preItem))
        {
            settings.includePrereleases = cJSON_IsTrue(preItem);
        }

        cJSON *autoItem = cJSON_GetObjectItemCaseSensitive(root, "autoCheck");
        if (cJSON_IsBool(autoItem))
        {
            settings.autoCheck = cJSON_IsTrue(autoItem);
        }
    }

    cJSON_Delete(root);
    return settings;
}

bool saveOtaSettings(const OtaSettings &settings)
{
    if (!isValidGitHubRepo(settings.repo))
    {
        return false;
    }

    MakeDir("/sdcard/config");

    cJSON *root = cJSON_CreateObject();
    if (root == nullptr)
    {
        return false;
    }

    cJSON_AddStringToObject(root, "repo", settings.repo.c_str());
    cJSON_AddBoolToObject(root, "includePrereleases", settings.includePrereleases);
    cJSON_AddBoolToObject(root, "autoCheck", settings.autoCheck);

    char *jsonStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (jsonStr == nullptr)
    {
        return false;
    }

    size_t jsonLen = strlen(jsonStr);
    std::string tmpPath = std::string(kOtaSettingsFilePath) + ".tmp";

    bool saved = false;
    FILE *fp = fopen(tmpPath.c_str(), "w");
    if (fp != nullptr)
    {
        size_t written = fwrite(jsonStr, 1, jsonLen, fp);
        int closeRes = fclose(fp);
        if (written == jsonLen && closeRes == 0)
        {
            DeleteFile(kOtaSettingsFilePath);
            if (RenameFile(tmpPath, kOtaSettingsFilePath))
            {
                saved = true;
            }
            else
            {
                DeleteFile(tmpPath);
            }
        }
        else
        {
            DeleteFile(tmpPath);
        }
    }

    if (!saved)
    {
        FILE *directFp = fopen(kOtaSettingsFilePath, "w");
        if (directFp != nullptr)
        {
            size_t written = fwrite(jsonStr, 1, jsonLen, directFp);
            int closeRes = fclose(directFp);
            saved = (written == jsonLen && closeRes == 0);
        }
    }

    free(jsonStr);
    return saved;
}

esp_err_t sendJsonResponse(httpd_req_t *req, const char *httpStatus, const std::string &jsonBody)
{
    httpd_resp_set_status(req, httpStatus);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, jsonBody.c_str(), jsonBody.length());
}

esp_err_t sendJsonError(httpd_req_t *req, const char *httpStatus, const std::string &errorMsg)
{
    cJSON *root = cJSON_CreateObject();
    if (root == nullptr)
    {
        return sendJsonResponse(req, httpStatus, "{\"error\":\"Internal error\"}");
    }
    cJSON_AddStringToObject(root, "error", errorMsg.c_str());
    char *jsonStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (jsonStr == nullptr)
    {
        return sendJsonResponse(req, httpStatus, "{\"error\":\"Internal error\"}");
    }
    std::string body(jsonStr);
    free(jsonStr);
    return sendJsonResponse(req, httpStatus, body);
}

esp_err_t sendOtaSettingsJson(httpd_req_t *req, const OtaSettings &settings)
{
    cJSON *root = cJSON_CreateObject();
    if (root == nullptr)
    {
        return sendJsonError(req, HTTPD_500, "Out of memory");
    }
    cJSON_AddStringToObject(root, "repo", settings.repo.c_str());
    cJSON_AddBoolToObject(root, "includePrereleases", settings.includePrereleases);
    cJSON_AddBoolToObject(root, "autoCheck", settings.autoCheck);

    char *jsonStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (jsonStr == nullptr)
    {
        return sendJsonError(req, HTTPD_500, "Out of memory");
    }

    std::string body(jsonStr);
    free(jsonStr);
    return sendJsonResponse(req, HTTPD_200, body);
}

esp_err_t sendPullStatusJson(httpd_req_t *req)
{
    PullOtaStatus status = getPullOtaStatusSnapshot();
    cJSON *root = cJSON_CreateObject();
    if (root == nullptr)
    {
        return sendJsonError(req, HTTPD_500, "Out of memory");
    }
    cJSON_AddStringToObject(root, "state", pullOtaStateToString(status.state));
    cJSON_AddNumberToObject(root, "progress", status.progress);
    cJSON_AddNumberToObject(root, "downloadedBytes", static_cast<double>(status.downloadedBytes));
    cJSON_AddNumberToObject(root, "totalBytes", static_cast<double>(status.totalBytes));
    cJSON_AddStringToObject(root, "filename", status.filename.c_str());
    cJSON_AddStringToObject(root, "error", status.error.c_str());

    char *jsonStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (jsonStr == nullptr)
    {
        return sendJsonError(req, HTTPD_500, "Out of memory");
    }

    std::string body(jsonStr);
    free(jsonStr);
    return sendJsonResponse(req, HTTPD_200, body);
}

bool readHttpRequestBody(httpd_req_t *req, std::string &outBody, size_t maxBytes)
{
    outBody.clear();
    if (req->content_len <= 0 || static_cast<size_t>(req->content_len) > maxBytes)
    {
        return false;
    }

    size_t remaining = static_cast<size_t>(req->content_len);
    outBody.reserve(remaining);

    char buf[256];
    int timeouts = 0;
    while (remaining > 0)
    {
        size_t toRead = (remaining < sizeof(buf)) ? remaining : sizeof(buf);
        int received = httpd_req_recv(req, buf, toRead);
        if (received <= 0)
        {
            if (received == HTTPD_SOCK_ERR_TIMEOUT)
            {
                timeouts++;
                if (timeouts <= 3)
                {
                    continue;
                }
            }
            return false;
        }
        outBody.append(buf, static_cast<size_t>(received));
        remaining -= static_cast<size_t>(received);
        timeouts = 0;
    }
    return true;
}

void task_pull_ota(void *pvParameter)
{
    PullOtaTaskParams *params = static_cast<PullOtaTaskParams *>(pvParameter);
    if (params == nullptr)
    {
        setPullOtaFailed("Missing Pull-OTA parameters");
        vTaskDelete(NULL);
        return;
    }

    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Starting Pull-OTA download: " + params->filename);
    LogFile.WriteToFile(ESP_LOG_DEBUG, TAG, "Pull-OTA URL: " + params->url);

    MakeDir("/sdcard/firmware");
    delete_all_in_directory("/sdcard/firmware");

    std::string targetPath = "/sdcard/firmware/" + params->filename;
    esp_http_client_handle_t client = nullptr;
    FILE *fp = nullptr;
    uint8_t *readBuf = nullptr;
    std::string errMsg;
    bool downloadOk = false;
    int64_t downloadedBytes = 0;
    int64_t effectiveTotal = params->expectedSize;

    esp_http_client_config_t httpCfg = {};
    httpCfg.url = params->url.c_str();
    httpCfg.user_agent = "AI-on-the-edge-device-OTA";
    httpCfg.method = HTTP_METHOD_GET;
    httpCfg.timeout_ms = kPullOtaHttpTimeoutMs;
    httpCfg.buffer_size = kPullOtaHttpRxBufSize;
    httpCfg.buffer_size_tx = kPullOtaHttpTxBufSize;
    httpCfg.max_redirection_count = kPullOtaMaxRedirects;
    httpCfg.disable_auto_redirect = true;
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    httpCfg.crt_bundle_attach = esp_crt_bundle_attach;
#endif

    client = esp_http_client_init(&httpCfg);
    if (client == nullptr)
    {
        errMsg = "Failed to initialize HTTP client";
    }

    int statusCode = -1;
    int64_t contentLength = -1;

    if (errMsg.empty())
    {
        int redirects = 0;
        while (redirects <= kPullOtaMaxRedirects)
        {
            esp_err_t err = esp_http_client_open(client, 0);
            if (err != ESP_OK)
            {
                errMsg = "Failed to open connection (err=" + std::to_string(err) + ")";
                break;
            }

            contentLength = esp_http_client_fetch_headers(client);
            if (contentLength < 0)
            {
                errMsg = "Failed to fetch HTTP response headers";
                break;
            }

            statusCode = esp_http_client_get_status_code(client);
            ESP_LOGI(TAG, "Pull-OTA HTTP status=%d, content_length=%lld (redirect %d)",
                     statusCode, (long long)contentLength, redirects);

            if (statusCode == 301 || statusCode == 302 || statusCode == 303 ||
                statusCode == 307 || statusCode == 308)
            {
                if (redirects >= kPullOtaMaxRedirects)
                {
                    errMsg = "Too many HTTP redirects";
                    break;
                }

                // Drain any cached/small redirect body via esp_http_client_read so
                // response->buffer->raw_len is cleaned up even on same-host redirects.
                char drainBuf[512];
                for (int drainIter = 0; drainIter < 8; ++drainIter)
                {
                    int drained = esp_http_client_read(client, drainBuf, sizeof(drainBuf));
                    if (drained <= 0)
                    {
                        break;
                    }
                }

                err = esp_http_client_set_redirection(client);
                if (err != ESP_OK)
                {
                    errMsg = "Failed to follow HTTP redirect (err=" + std::to_string(err) + ")";
                    break;
                }

                esp_http_client_close(client);
                redirects++;
                continue;
            }

            break;
        }
    }

    if (errMsg.empty() && statusCode != 200)
    {
        errMsg = "Server returned HTTP status " + std::to_string(statusCode);
    }

    if (errMsg.empty() && contentLength > static_cast<int64_t>(MAX_FILE_SIZE))
    {
        errMsg = "Update file exceeds maximum allowed size (" + std::string(MAX_FILE_SIZE_STR) + ")";
    }

    if (errMsg.empty())
    {
        if (contentLength > 0)
        {
            effectiveTotal = contentLength;
        }
        updatePullOtaProgress(0, effectiveTotal, PullOtaState::DOWNLOADING, false);

        readBuf = static_cast<uint8_t *>(malloc(kPullOtaReadBufSize));
        if (readBuf == nullptr)
        {
            errMsg = "Out of memory allocating download buffer";
        }
    }

    if (errMsg.empty())
    {
        fp = fopen(targetPath.c_str(), "wb");
        if (fp == nullptr)
        {
            errMsg = "Failed to open destination file on SD card";
        }
    }

    uint8_t headerBytes[2] = {0, 0};
    size_t headerBytesCount = 0;

    if (errMsg.empty())
    {
        int readTimeouts = 0;
        while (true)
        {
            int readLen = esp_http_client_read(client, reinterpret_cast<char *>(readBuf), kPullOtaReadBufSize);
            if (readLen > 0)
            {
                readTimeouts = 0;

                if (downloadedBytes + readLen > static_cast<int64_t>(MAX_FILE_SIZE))
                {
                    errMsg = "Downloaded file exceeds maximum allowed size (" + std::string(MAX_FILE_SIZE_STR) + ")";
                    break;
                }

                for (int i = 0; i < readLen && headerBytesCount < sizeof(headerBytes); ++i)
                {
                    headerBytes[headerBytesCount++] = readBuf[i];
                }

                size_t written = fwrite(readBuf, 1, static_cast<size_t>(readLen), fp);
                if (written != static_cast<size_t>(readLen))
                {
                    errMsg = "Failed to write update file to SD card (disk full?)";
                    break;
                }

                downloadedBytes += readLen;
                updatePullOtaProgress(downloadedBytes, effectiveTotal, PullOtaState::DOWNLOADING, false);
            }
            else if (readLen == 0)
            {
                break;
            }
            else if (readLen == -ESP_ERR_HTTP_EAGAIN)
            {
                readTimeouts++;
                if (readTimeouts > kPullOtaMaxReadTimeouts)
                {
                    errMsg = "Download timed out";
                    break;
                }
            }
            else
            {
                errMsg = "Network error while reading update file";
                break;
            }
        }
    }

    if (fp != nullptr)
    {
        if (fclose(fp) != 0 && errMsg.empty())
        {
            errMsg = "Failed to finalize update file on SD card";
        }
        fp = nullptr;
    }

    if (errMsg.empty())
    {
        if (!esp_http_client_is_complete_data_received(client))
        {
            errMsg = "Incomplete download from server";
        }
        else if (downloadedBytes <= 0)
        {
            errMsg = "Downloaded file is empty";
        }
        else if (contentLength > 0 && downloadedBytes != contentLength)
        {
            errMsg = "Downloaded size mismatch (received " + std::to_string(downloadedBytes) +
                     " of " + std::to_string(contentLength) + " bytes)";
        }
        else if (params->expectedSize > 0 && downloadedBytes != params->expectedSize)
        {
            errMsg = "File size mismatch against release asset (received " + std::to_string(downloadedBytes) +
                     ", expected " + std::to_string(params->expectedSize) + " bytes)";
        }
        else if (!isValidOtaMagicHeader(params->filename, headerBytes, headerBytesCount))
        {
            errMsg = "Downloaded file has an invalid header for " + params->filename;
        }
        else
        {
            downloadOk = true;
        }
    }

    if (readBuf != nullptr)
    {
        free(readBuf);
        readBuf = nullptr;
    }

    if (client != nullptr)
    {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        client = nullptr;
    }

    if (!downloadOk)
    {
        unlink(targetPath.c_str());
        delete params;
        setPullOtaFailed(errMsg.empty() ? "Pull-OTA download failed" : errMsg);
        vTaskDelete(NULL);
        return;
    }

    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Pull-OTA download complete (" + std::to_string(downloadedBytes) + " bytes): " + targetPath);

    FILE *updateFile = fopen("/sdcard/update.txt", "w");
    if (updateFile == nullptr)
    {
        unlink(targetPath.c_str());
        delete params;
        setPullOtaFailed("Failed to create /sdcard/update.txt");
        vTaskDelete(NULL);
        return;
    }

    size_t pathWritten = fwrite(targetPath.c_str(), 1, targetPath.length(), updateFile);
    int updateClose = fclose(updateFile);
    if (pathWritten != targetPath.length() || updateClose != 0)
    {
        DeleteFile("/sdcard/update.txt");
        unlink(targetPath.c_str());
        delete params;
        setPullOtaFailed("Failed to write /sdcard/update.txt");
        vTaskDelete(NULL);
        return;
    }

    int64_t finalTotal = (effectiveTotal > 0) ? effectiveTotal : downloadedBytes;
    updatePullOtaProgress(downloadedBytes, finalTotal, PullOtaState::INSTALLING, true);
    delete params;

    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Pull-OTA update staged in /sdcard/update.txt; triggering reboot");

    // Allow web UI polling to observe the "installing" state before reboot sequence begins
    vTaskDelay(1500 / portTICK_PERIOD_MS);
    doReboot();

    vTaskDelete(NULL);
}

esp_err_t handler_ota_post(httpd_req_t *req)
{
    LogFile.WriteToFile(ESP_LOG_DEBUG, TAG, "handler_ota_post");

    char _query[200] = {0};
    char _valuechar[30] = {0};
    std::string _task = "";

    if (httpd_req_get_url_query_str(req, _query, sizeof(_query)) == ESP_OK)
    {
        if (httpd_query_key_value(_query, "task", _valuechar, sizeof(_valuechar)) == ESP_OK)
        {
            _task = std::string(_valuechar);
        }
    }

    std::string body;
    if (!readHttpRequestBody(req, body, kOtaPostMaxBodySize))
    {
        return sendJsonError(req, HTTPD_400, "Invalid or oversized request body");
    }

    cJSON *root = cJSON_Parse(body.c_str());
    if (root == nullptr || !cJSON_IsObject(root))
    {
        if (root != nullptr)
        {
            cJSON_Delete(root);
        }
        return sendJsonError(req, HTTPD_400, "Malformed JSON payload");
    }

    if (_task == "settings")
    {
        OtaSettings settings = loadOtaSettings();

        cJSON *repoItem = cJSON_GetObjectItemCaseSensitive(root, "repo");
        if (!cJSON_IsString(repoItem) || repoItem->valuestring == nullptr)
        {
            cJSON_Delete(root);
            return sendJsonError(req, HTTPD_400, "Missing 'repo' field");
        }

        std::string repo(repoItem->valuestring);
        if (!isValidGitHubRepo(repo))
        {
            cJSON_Delete(root);
            return sendJsonError(req, HTTPD_400, "Invalid GitHub repository format (expected owner/repo)");
        }
        settings.repo = repo;

        cJSON *preItem = cJSON_GetObjectItemCaseSensitive(root, "includePrereleases");
        if (cJSON_IsBool(preItem))
        {
            settings.includePrereleases = cJSON_IsTrue(preItem);
        }

        cJSON *autoItem = cJSON_GetObjectItemCaseSensitive(root, "autoCheck");
        if (cJSON_IsBool(autoItem))
        {
            settings.autoCheck = cJSON_IsTrue(autoItem);
        }

        cJSON_Delete(root);

        if (!saveOtaSettings(settings))
        {
            return sendJsonError(req, HTTPD_500, "Failed to persist OTA settings on SD card");
        }

        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Saved GitHub OTA settings: repo=" + settings.repo);
        return sendOtaSettingsJson(req, settings);
    }

    if (_task == "pull_start")
    {
        cJSON *urlItem = cJSON_GetObjectItemCaseSensitive(root, "url");
        if (!cJSON_IsString(urlItem) || urlItem->valuestring == nullptr)
        {
            cJSON_Delete(root);
            return sendJsonError(req, HTTPD_400, "Missing 'url' field");
        }

        std::string url(urlItem->valuestring);
        if (!isValidPullOtaUrl(url))
        {
            cJSON_Delete(root);
            return sendJsonError(req, HTTPD_400, "Invalid Pull-OTA URL (must be http:// or https://)");
        }

        std::string rawFilename;
        cJSON *fnItem = cJSON_GetObjectItemCaseSensitive(root, "filename");
        if (cJSON_IsString(fnItem) && fnItem->valuestring != nullptr)
        {
            rawFilename = fnItem->valuestring;
        }

        std::string safeFilename = sanitizeOtaFilename(rawFilename, url);
        if (safeFilename.empty())
        {
            cJSON_Delete(root);
            return sendJsonError(req, HTTPD_400, "Invalid update filename (must be a safe .zip or .bin filename)");
        }

        int64_t expectedSize = 0;
        cJSON *sizeItem = cJSON_GetObjectItemCaseSensitive(root, "expectedSize");
        if (cJSON_IsNumber(sizeItem))
        {
            if (sizeItem->valuedouble < 0 || sizeItem->valuedouble > static_cast<double>(MAX_FILE_SIZE))
            {
                cJSON_Delete(root);
                return sendJsonError(req, HTTPD_400, "Requested update file exceeds maximum allowed size (" + std::string(MAX_FILE_SIZE_STR) + ")");
            }
            expectedSize = static_cast<int64_t>(sizeItem->valuedouble);
        }

        cJSON_Delete(root);

        ensurePullOtaMutex();
        if (s_pull_ota_mutex == nullptr || xSemaphoreTake(s_pull_ota_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
        {
            return sendJsonError(req, HTTPD_500, "Failed to acquire OTA state lock");
        }

        if (s_pull_ota_status.state == PullOtaState::DOWNLOADING ||
            s_pull_ota_status.state == PullOtaState::INSTALLING)
        {
            xSemaphoreGive(s_pull_ota_mutex);
            return sendJsonError(req, "409 Conflict", "A Pull-OTA update is already in progress");
        }

        PullOtaTaskParams *params = new (std::nothrow) PullOtaTaskParams{url, safeFilename, expectedSize};
        if (params == nullptr)
        {
            xSemaphoreGive(s_pull_ota_mutex);
            return sendJsonError(req, HTTPD_500, "Out of memory");
        }

        s_pull_ota_status.state = PullOtaState::DOWNLOADING;
        s_pull_ota_status.progress = 0;
        s_pull_ota_status.downloadedBytes = 0;
        s_pull_ota_status.totalBytes = expectedSize;
        s_pull_ota_status.filename = safeFilename;
        s_pull_ota_status.error.clear();

        BaseType_t taskRes = xTaskCreate(&task_pull_ota, "task_pull_ota", kPullOtaTaskStackSize, params, tskIDLE_PRIORITY + 2, NULL);
        if (taskRes != pdPASS)
        {
            delete params;
            s_pull_ota_status.state = PullOtaState::FAILED;
            s_pull_ota_status.error = "Failed to start Pull-OTA download task";
            xSemaphoreGive(s_pull_ota_mutex);
            return sendJsonError(req, HTTPD_500, "Failed to start Pull-OTA download task");
        }

        xSemaphoreGive(s_pull_ota_mutex);

        cJSON *resp = cJSON_CreateObject();
        if (resp == nullptr)
        {
            return sendJsonResponse(req, HTTPD_200, "{\"status\":\"started\"}");
        }
        cJSON_AddStringToObject(resp, "status", "started");
        cJSON_AddStringToObject(resp, "filename", safeFilename.c_str());
        char *respStr = cJSON_PrintUnformatted(resp);
        cJSON_Delete(resp);
        if (respStr == nullptr)
        {
            return sendJsonResponse(req, HTTPD_200, "{\"status\":\"started\"}");
        }
        std::string respBody(respStr);
        free(respStr);
        return sendJsonResponse(req, HTTPD_200, respBody);
    }

    cJSON_Delete(root);
    return sendJsonError(req, HTTPD_400, "Unknown OTA POST task");
}

} // namespace

void task_do_Update_ZIP(void *pvParameter)
{
    StatusLED(AP_OR_OTA, 1, true); // Signaling an OTA update
    std::string filetype = toUpper(getFileType(_file_name_update));
    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "File: " + _file_name_update + " Filetype: " + filetype);

    if (filetype == "ZIP")
    {
        std::string in, outHtml, outHtmlTmp, outHtmlOld, outbin, zw, retfirmware;

        outHtml = "/sdcard/html";
        outHtmlTmp = "/sdcard/html_tmp";
        outHtmlOld = "/sdcard/html_old";
        outbin = "/sdcard/firmware";

        /* Remove the old and tmp html folder in case they still exist */
        removeFolder(outHtmlTmp.c_str(), TAG);
        removeFolder(outHtmlOld.c_str(), TAG);

        /* Extract the ZIP file. The content of the html folder gets extracted to the temporar folder html-temp. */
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Extracting ZIP file " + _file_name_update + "...");
        retfirmware = unzip_firmware(_file_name_update, outHtmlTmp + "/", outHtml + "/", outbin + "/", "/sdcard/", initial_setup);
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Files unzipped.");

        /* ZIP file got extracted, replace the old html folder with the new one */
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Renaming folder " + outHtml + " to " + outHtmlOld + "...");
        RenameFolder(outHtml, outHtmlOld);
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Renaming folder " + outHtmlTmp + " to " + outHtml + "...");
        RenameFolder(outHtmlTmp, outHtml);
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Deleting folder " + outHtmlOld + "...");
        removeFolder(outHtmlOld.c_str(), TAG);

        if (retfirmware.length() > 0)
        {
            LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Found firmware.bin");
            ota_update_task(retfirmware);
        }

        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Trigger reboot due to firmware update");
        doRebootOTA();
    }
    else if (filetype == "BIN")
    {
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Do firmware update - file: " + _file_name_update);
        ota_update_task(_file_name_update);
        LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Trigger reboot due to firmware update");
        doRebootOTA();
    }
    else
    {
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Only ZIP-Files support for update during startup!");
    }
}

void CheckUpdate()
{
    FILE *pfile = fopen("/sdcard/update.txt", "r");
    if (pfile == NULL)
    {
        LogFile.WriteToFile(ESP_LOG_DEBUG, TAG, "No pending update");
        return;
    }

    char zw[1024] = "";
    fgets(zw, 1024, pfile);
    _file_name_update = std::string(zw);

    if (fgets(zw, 1024, pfile))
    {
        std::string _szw = std::string(zw);
        if (_szw == "init")
        {
            LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Inital Setup triggered");
        }
    }

    fclose(pfile);
    DeleteFile("/sdcard/update.txt"); // Prevent Boot Loop!!!
    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Start update process (" + _file_name_update + ")");

    xTaskCreate(&task_do_Update_ZIP, "task_do_Update_ZIP", configMINIMAL_STACK_SIZE * 35, NULL, tskIDLE_PRIORITY + 1, NULL);
    while (1)
    {
        // wait until reboot within task_do_Update_ZIP
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}

static bool ota_update_task(std::string fn)
{
    ESP_LOGI(TAG, "Starting OTA update");

    const esp_partition_t *configured = esp_ota_get_boot_partition();
    const esp_partition_t *running = esp_ota_get_running_partition();

    if (configured != running)
    {
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Configured OTA boot partition at offset " + to_string(configured->address) + ", but running from offset " + to_string(running->address));
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "(This can happen if either the OTA boot data or preferred boot image become somehow corrupted.)");
    }

    ESP_LOGI(TAG, "Running partition type %d subtype %d (offset 0x%08x)", running->type, running->subtype, (unsigned int)running->address);

    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    ESP_LOGI(TAG, "Writing to partition subtype %d at offset 0x%x", update_partition->subtype, (unsigned int)update_partition->address);

    FILE *f = fopen(fn.c_str(), "rb"); // previously only "r
    if (f == NULL)
    {
        // File does not exist
        return false;
    }

    int data_read = fread(ota_write_data, 1, SERVER_OTA_SCRATCH_BUFSIZE, f);

    if (data_read <= 0)
    {
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Error: SSL data read error");
        return false;
    }

    esp_err_t err = ESP_OK;
    esp_ota_handle_t update_handle = 0;
    int binary_file_length = 0;
    bool image_header_was_checked = false;

    while (data_read > 0)
    {
        if (image_header_was_checked == false)
        {
            esp_app_desc_t new_app_info;
            if (data_read > sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))
            {
                // check current version with downloading
                memcpy(&new_app_info, &ota_write_data[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t)], sizeof(esp_app_desc_t));
                ESP_LOGI(TAG, "New firmware version: %s", new_app_info.version);

                esp_app_desc_t running_app_info;
                if (esp_ota_get_partition_description(running, &running_app_info) == ESP_OK)
                {
                    ESP_LOGI(TAG, "Running firmware version: %s", running_app_info.version);
                }

                const esp_partition_t *last_invalid_app = esp_ota_get_last_invalid_partition();
                esp_app_desc_t invalid_app_info;
                if (esp_ota_get_partition_description(last_invalid_app, &invalid_app_info) == ESP_OK)
                {
                    ESP_LOGI(TAG, "Last invalid firmware version: %s", invalid_app_info.version);
                }

                // check current version with last invalid partition
                if (last_invalid_app != NULL)
                {
                    if (memcmp(invalid_app_info.version, new_app_info.version, sizeof(new_app_info.version)) == 0)
                    {
                        LogFile.WriteToFile(ESP_LOG_WARN, TAG, "New version is the same as invalid version");
                        LogFile.WriteToFile(ESP_LOG_WARN, TAG, "Previously, there was an attempt to launch the firmware with " + string(invalid_app_info.version) + " version, but it failed");
                        LogFile.WriteToFile(ESP_LOG_WARN, TAG, "The firmware has been rolled back to the previous version");
                        return false;
                    }
                }

                image_header_was_checked = true;

                err = esp_ota_begin(update_partition, OTA_SIZE_UNKNOWN, &update_handle);
                if (err != ESP_OK)
                {
                    LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "esp_ota_begin failed (" + string(esp_err_to_name(err)) + ")");
                    return false;
                }
                ESP_LOGI(TAG, "esp_ota_begin succeeded");
            }
            else
            {
                LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "received package is not fit len");
                return false;
            }
        }

        err = esp_ota_write(update_handle, (const void *)ota_write_data, data_read);
        if (err != ESP_OK)
        {
            return false;
        }

        binary_file_length += data_read;
        ESP_LOGD(TAG, "Written image length %d", binary_file_length);

        data_read = fread(ota_write_data, 1, SERVER_OTA_SCRATCH_BUFSIZE, f);
    }
    fclose(f);

    ESP_LOGI(TAG, "Total Write binary data length: %d", binary_file_length);

    err = esp_ota_end(update_handle);
    if (err != ESP_OK)
    {
        if (err == ESP_ERR_OTA_VALIDATE_FAILED)
        {
            LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Image validation failed, image is corrupted");
        }
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "esp_ota_end failed (" + string(esp_err_to_name(err)) + ")!");
        return false;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK)
    {
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "esp_ota_set_boot_partition failed (" + string(esp_err_to_name(err)) + ")!");
    }

    return true;
}

static void print_sha256(const uint8_t *image_hash, const char *label)
{
    char hash_print[HASH_LEN * 2 + 1];
    hash_print[HASH_LEN * 2] = 0;

    for (int i = 0; i < HASH_LEN; ++i)
    {
        sprintf(&hash_print[i * 2], "%02x", image_hash[i]);
    }

    ESP_LOGI(TAG, "%s: %s", label, hash_print);
}

void CheckOTAUpdate(void)
{
    ESP_LOGI(TAG, "Start CheckOTAUpdateCheck...");

    uint8_t sha_256[HASH_LEN] = {0};
    esp_partition_t partition;

    // get sha256 digest for the partition table
    partition.address = ESP_PARTITION_TABLE_OFFSET;
    partition.size = ESP_PARTITION_TABLE_MAX_LEN;
    partition.type = ESP_PARTITION_TYPE_DATA;
    esp_partition_get_sha256(&partition, sha_256);
    print_sha256(sha_256, "SHA-256 for the partition table: ");

    // get sha256 digest for bootloader
    partition.address = ESP_BOOTLOADER_OFFSET;
    partition.size = ESP_PARTITION_TABLE_OFFSET;
    partition.type = ESP_PARTITION_TYPE_APP;
    esp_partition_get_sha256(&partition, sha_256);
    print_sha256(sha_256, "SHA-256 for bootloader: ");

    // get sha256 digest for running partition
    esp_partition_get_sha256(esp_ota_get_running_partition(), sha_256);
    print_sha256(sha_256, "SHA-256 for current firmware: ");

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    esp_err_t res_stat_partition = esp_ota_get_state_partition(running, &ota_state);

    switch (res_stat_partition)
    {
    case ESP_OK:
        ESP_LOGD(TAG, "CheckOTAUpdate Partition: ESP_OK");
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY)
        {
            if (getSystemStatus() == 0)
            {
                ESP_LOGI(TAG, "Diagnostics completed successfully! Continuing execution...");
                esp_ota_mark_app_valid_cancel_rollback();
            }
            else
            {
                LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Diagnostics failed! Start rollback to the previous version...");
                esp_ota_mark_app_invalid_rollback_and_reboot();
            }
        }
        break;
    case ESP_ERR_INVALID_ARG:
        ESP_LOGD(TAG, "CheckOTAUpdate Partition: ESP_ERR_INVALID_ARG");
        break;
    case ESP_ERR_NOT_SUPPORTED:
        ESP_LOGD(TAG, "CheckOTAUpdate Partition: ESP_ERR_NOT_SUPPORTED");
        break;
    case ESP_ERR_NOT_FOUND:
        ESP_LOGD(TAG, "CheckOTAUpdate Partition: ESP_ERR_NOT_FOUND");
        break;
    }
}

esp_err_t handler_ota_update(httpd_req_t *req)
{
#ifdef DEBUG_DETAIL_ON
    LogFile.WriteHeapInfo("handler_ota_update - Start");
#endif

    LogFile.WriteToFile(ESP_LOG_DEBUG, TAG, "handler_ota_update");
    char _query[200];
    char _filename[100];
    char _valuechar[30];
    std::string fn = "/sdcard/firmware/";
    bool _file_del = false;
    std::string _task = "";

    if (httpd_req_get_url_query_str(req, _query, 200) == ESP_OK)
    {
        ESP_LOGD(TAG, "Query: %s", _query);

        if (httpd_query_key_value(_query, "task", _valuechar, 30) == ESP_OK)
        {
            ESP_LOGD(TAG, "task is found: %s", _valuechar);
            _task = std::string(_valuechar);
        }

        if (httpd_query_key_value(_query, "file", _filename, 100) == ESP_OK)
        {
            fn.append(_filename);
            ESP_LOGD(TAG, "File: %s", fn.c_str());
        }
        if (httpd_query_key_value(_query, "delete", _filename, 100) == ESP_OK)
        {
            fn.append(_filename);
            _file_del = true;
            ESP_LOGD(TAG, "Delete Default File: %s", fn.c_str());
        }
    }

    if (_task.compare("settings") == 0)
    {
        OtaSettings settings = loadOtaSettings();
        return sendOtaSettingsJson(req, settings);
    }

    if (_task.compare("pull_status") == 0)
    {
        return sendPullStatusJson(req);
    }

    if (_task.compare("emptyfirmwaredir") == 0)
    {
        if (isPullOtaInProgress())
        {
            return sendJsonError(req, "409 Conflict", "A Pull-OTA update is currently in progress");
        }

        ESP_LOGD(TAG, "Start empty directory /firmware");
        MakeDir("/sdcard/firmware");
        delete_all_in_directory("/sdcard/firmware");
        std::string zw = "firmware directory deleted - v2\n";
        ESP_LOGD(TAG, "%s", zw.c_str());
        printf("Ausgabe: %s\n", zw.c_str());

        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        httpd_resp_send(req, zw.c_str(), strlen(zw.c_str()));

        ESP_LOGD(TAG, "Done empty directory /firmware");
        return ESP_OK;
    }

    if (_task.compare("update") == 0)
    {
        std::string filetype = toUpper(getFileType(fn));
        if (filetype.length() == 0)
        {
            std::string zw = "Update failed - no file specified (zip, bin, tfl, tlite)";
            httpd_resp_sendstr_chunk(req, zw.c_str());
            httpd_resp_sendstr_chunk(req, NULL);
            return ESP_OK;
        }

        if ((filetype == "TFLITE") || (filetype == "TFL"))
        {
            std::string out = "/sdcard/config/" + getFileFullFileName(fn);
            DeleteFile(out);
            CopyFile(fn, out);
            DeleteFile(fn);

            const char *resp_str = "Neural Network File copied.";
            httpd_resp_sendstr_chunk(req, resp_str);
            httpd_resp_sendstr_chunk(req, NULL);
            return ESP_OK;
        }

        if ((filetype == "ZIP") || (filetype == "BIN"))
        {
            LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Update for reboot");
            FILE *pfile = fopen("/sdcard/update.txt", "w");
            fwrite(fn.c_str(), fn.length(), 1, pfile);
            fclose(pfile);

            std::string zw = "reboot\n";
            httpd_resp_sendstr_chunk(req, zw.c_str());
            httpd_resp_sendstr_chunk(req, NULL);
            ESP_LOGD(TAG, "Send reboot");
            return ESP_OK;
        }

        std::string zw = "Update failed - no valid file specified (zip, bin, tfl, tlite)!";
        httpd_resp_sendstr_chunk(req, zw.c_str());
        httpd_resp_sendstr_chunk(req, NULL);
        return ESP_OK;
    }

    if (_task.compare("unziphtml") == 0)
    {
        ESP_LOGD(TAG, "Task unziphtml");

        std::string in = "/sdcard/firmware/html.zip";
        std::string out = "/sdcard/html";

        delete_all_in_directory(out);

        unzip_file(in, out + "/");
        std::string zw = "Web Interface Update Successfull!\nNo reboot necessary";
        httpd_resp_send(req, zw.c_str(), strlen(zw.c_str()));
        return ESP_OK;
    }

    if (_file_del)
    {
        ESP_LOGD(TAG, "Delete !! _file_del: %s", fn.c_str());
        struct stat file_stat;
        int _result = stat(fn.c_str(), &file_stat);
        ESP_LOGD(TAG, "Ergebnis %d\n", _result);

        if (_result == 0)
        {
            ESP_LOGD(TAG, "Deleting file: %s", fn.c_str());
            /* Delete file */
            unlink(fn.c_str());
        }
        else
        {
            LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "File does not exist: " + fn);
        }

        /* Respond with an empty chunk to signal HTTP response completion */
        std::string zw = "file deleted\n";
        ESP_LOGD(TAG, "%s", zw.c_str());
        httpd_resp_send(req, zw.c_str(), strlen(zw.c_str()));
        return ESP_OK;
    }

    std::string zw = "ota without parameter - should not be the case!";
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, zw.c_str(), strlen(zw.c_str()));

    LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "ota without parameter - should not be the case!");

#ifdef DEBUG_DETAIL_ON
    LogFile.WriteHeapInfo("handler_ota_update - Done");
#endif

    return ESP_OK;
}

void hard_restart()
{
    esp_task_wdt_config_t twdt_config = {
        .timeout_ms = 1,
        .idle_core_mask = (1 << portNUM_PROCESSORS) - 1, // Bitmask of all cores
        .trigger_panic = true,
    };
    ESP_ERROR_CHECK(esp_task_wdt_init(&twdt_config));

    esp_task_wdt_add(NULL);
    while (true)
        ;
}

void task_reboot(void *DeleteMainFlow)
{
    // write a reboot, to identify a reboot by purpouse
    FILE *pfile = fopen("/sdcard/reboot.txt", "w");
    std::string _s_zw = "reboot";
    fwrite(_s_zw.c_str(), strlen(_s_zw.c_str()), 1, pfile);
    fclose(pfile);

    vTaskDelay(3000 / portTICK_PERIOD_MS);

    if ((bool)DeleteMainFlow)
    {
        DeleteMainFlowTask(); // Kill autoflow task if executed in extra task, if not don't kill parent task
    }

    Camera.LightOnOff(false);
    StatusLEDOff();

/* Stop service tasks */
#ifdef ENABLE_MQTT
    MQTTdestroy_client(true);
#endif // ENABLE_MQTT
    gpio_handler_destroy();

    esp_camera_return_all();
    esp_camera_deinit();

    if (CAM_PIN_PWDN != GPIO_NUM_NC)
    {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << CAM_PIN_PWDN),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&io_conf);

        // Kamera komplett ausschalten
        ESP_LOGI(TAG, "Camera power down");
        gpio_set_level(CAM_PIN_PWDN, 1);
    }
    
    WIFIDestroy();

    vTaskDelay(3000 / portTICK_PERIOD_MS);
    esp_restart(); // Reset type: CPU reset (Reset both CPUs)

    vTaskDelay(5000 / portTICK_PERIOD_MS);
    hard_restart(); // Reset type: System reset (Triggered by watchdog), if esp_restart stalls (WDT needs to be activated)

    LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "Reboot failed!");
    vTaskDelete(NULL); // Delete this task if it comes to this point
}

void doReboot()
{
    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "Reboot triggered by Software (5s)");
    LogFile.WriteToFile(ESP_LOG_WARN, TAG, "Reboot in 5sec");

    BaseType_t xReturned = xTaskCreate(&task_reboot, "task_reboot", configMINIMAL_STACK_SIZE * 4, (void *)true, 10, NULL);
    if (xReturned != pdPASS)
    {
        LogFile.WriteToFile(ESP_LOG_ERROR, TAG, "task_reboot not created -> force reboot without killing flow");
        task_reboot((void *)false);
    }
    vTaskDelay(10000 / portTICK_PERIOD_MS); // Prevent serving web client fetch response until system is shuting down
}

void doRebootOTA()
{
    LogFile.WriteToFile(ESP_LOG_WARN, TAG, "Reboot in 5sec");

    Camera.LightOnOff(false);
    StatusLEDOff();

    esp_camera_return_all();
    esp_camera_deinit();

    if (CAM_PIN_PWDN != GPIO_NUM_NC)
    {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << CAM_PIN_PWDN),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&io_conf);

        // Kamera komplett ausschalten
        ESP_LOGI(TAG, "Camera power down");
        gpio_set_level(CAM_PIN_PWDN, 1);
    }

    vTaskDelay(5000 / portTICK_PERIOD_MS);
    esp_restart(); // Reset type: CPU reset (Reset both CPUs)

    vTaskDelay(5000 / portTICK_PERIOD_MS);
    hard_restart(); // Reset type: System reset (Triggered by watchdog), if esp_restart stalls (WDT needs to be activated)
}

esp_err_t handler_reboot(httpd_req_t *req)
{
#ifdef DEBUG_DETAIL_ON
    LogFile.WriteHeapInfo("handler_reboot - Start");
#endif

    LogFile.WriteToFile(ESP_LOG_DEBUG, TAG, "handler_reboot");
    LogFile.WriteToFile(ESP_LOG_INFO, TAG, "!!! System will restart within 5 sec!!!");

    std::string response =
        "<html><head><script>"
        "function m(h) {"
        "document.getElementById('t').innerHTML=h;"
        "setInterval(function (){h +='.'; document.getElementById('t').innerHTML=h;"
        "fetch('reboot_page.html',{mode: 'no-cors'}).then(r=>{parent.location.href=('index.html');})}, 1000);"
        "}</script></head></html><body style='font-family: arial'><h3 id=t></h3>"
        "<script>m('Rebooting!<br>The page will automatically reload in around 25..60s.<br><br>');</script>"
        "</body></html>";

    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, response.c_str(), strlen(response.c_str()));

    doReboot();

#ifdef DEBUG_DETAIL_ON
    LogFile.WriteHeapInfo("handler_reboot - Done");
#endif

    return ESP_OK;
}

void register_server_ota_sdcard_uri(httpd_handle_t server)
{
    ESP_LOGI(TAG, "Registering URI handlers");
    ensurePullOtaMutex();

    httpd_uri_t camuri = {};
    camuri.method = HTTP_GET;
    camuri.uri = "/ota";
    camuri.handler = APPLY_BASIC_AUTH_FILTER(handler_ota_update);
    camuri.user_ctx = (void *)"Do OTA";
    httpd_register_uri_handler(server, &camuri);

    camuri.method = HTTP_POST;
    camuri.uri = "/ota";
    camuri.handler = APPLY_BASIC_AUTH_FILTER(handler_ota_post);
    camuri.user_ctx = (void *)"Do OTA POST";
    httpd_register_uri_handler(server, &camuri);

    camuri.method = HTTP_GET;
    camuri.uri = "/reboot";
    camuri.handler = APPLY_BASIC_AUTH_FILTER(handler_reboot);
    camuri.user_ctx = (void *)"Reboot";
    httpd_register_uri_handler(server, &camuri);
}
