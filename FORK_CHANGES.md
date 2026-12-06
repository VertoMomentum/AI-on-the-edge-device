# Fork Changes vs. Upstream (`jomjol/AI-on-the-edge-device`)

> [!NOTE]
> This repository is a **private, modified fork** maintained by **VertoMomentum** and is **not** provided by or affiliated with the original licensor.
>
> - **Original project & authors:** [jomjol/AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device) (jomjol & contributors)
> - **License:** Distributed under the unchanged [Dual Use License (`Licence.md`)](Licence.md) (private, non-commercial use only).

This document lists all functional, configuration, UI, and workflow differences introduced in this fork compared to upstream `jomjol/AI-on-the-edge-device`.

---

## Quick Comparison

| Area | Upstream (`jomjol/AI-on-the-edge-device`) | VertoMomentum Fork |
| :--- | :--- | :--- |
| **Rate Limiting** | Fixed `AbsoluteChange` per round or simple `RateChange` | Adds **`AdaptiveChange`** physical flow-rate envelope (`stepFloor + maxFlowRate * dt`) |
| **Anti-Spike Protection** | Rejects single readings only via rigid `MaxRateValue` | **Causal Plausibility Filter (`PlausibilityCheck`)** with physical flow envelope and multi-read post-gap confirmation (`ConfirmationsRequired`, `MaxConfirmedJump`) |
| **Digit Consistency (`checkDigitConsistency`)** | Runs before `ChangeRateThreshold`; floating-point carry logic can cascade `+10`/`+100`/`+1000` carries on jitter or misread drums | Runs **after** `ChangeRateThreshold` deadband; exact `int64_t` arithmetic; time-aware modulus escalation; detects leading `0→9` drum glitches without masking multi-digit offsets |
| **Rate Calculation Safety** | Direct division by elapsed minutes | Guards `FlowRateAct` against division by zero on sub-second intervals |
| **OTA Updates** | Manual browser file upload only (`*.zip`, `*.bin`, `*.tfl`/`*.tflite`) | Adds **GitHub Release auto-check & one-click HTTPS Pull-OTA** (direct ESP32 download to SD card, size & header validation, auto-reboot) with configurable repo, prerelease toggle, and custom URL support; manual upload preserved |
| **Web UI & Tooltips** | Standard post-processing fields | Exposes all new post-processing parameters + generated HTML tooltips; clearly identifies this build as a modified fork in header and *System → Info* |
| **Maintenance / CI** | Standard GitHub Actions build | Adds self-hosted AI worker workflows (`issue-solver.yml`, `pr-assistant.yml`) and `.agents/AGENTS.md` |

---

## 1. Post-Processing: Causal Plausibility & Anti-Spike Filter

### Motivation
Analog water and gas meters frequently suffer from transient OCR/CNN misreads (e.g. leading zeros read as `99884` instead of `00884`, mid-transition digit drums causing `+10 m³` / `+100 m³` jumps, or small analog pointer jitter triggering false `+1.00 m³` carries). In Home Assistant (`state_class: total_increasing`), a single unblocked spike permanently corrupts long-term consumption statistics.

### Key Algorithmic Changes
* **Deadband Before Carry Check:** `ChangeRateThreshold` deadband is now applied **before** (and re-applied after) `checkDigitConsistency`, so minor analog pointer jitter (e.g. `.90 → .89`) is held immediately instead of triggering false `+1.00` carries.
* **Hardened `checkDigitConsistency`:**
  * Rewritten using exact `int64_t` scaled arithmetic to eliminate floating-point rounding drift.
  * Guarded by `PreValueUse && PreValueOkay`.
  * Dynamically escalates the checked carry modulus (`1 → 10 → 100 → ...`) when elapsed time since `PreValue` allows `> 35%` of a revolution, preventing legitimate consumption across offline gaps from being misclassified as premature carries.
  * Checks high-digit consistency to safely handle leading `0→9` glitches (e.g. `00884 → 99884`) and single-digit/carry misreads while refusing to silently mask massive multi-digit offsets.
* **Causal Flow-Rate Envelope & Multi-Read Confirmation:**
  * Normal readings within the physical instant envelope (`stepFloor + effMaxFlowRate * min(dtMin, 15.0)`) are accepted immediately.
  * Larger jumps (for example after Wi-Fi/power outages) are only eligible if they are physically reachable within the elapsed gap at `effMaxFlowRate`, remain below `MaxConfirmedJump`, and are confirmed by `ConfirmationsRequired` consecutive consistent readings.
  * Physically impossible jumps (e.g. `+8 m³`, `+88 m³`, `+888 m³`) are rejected immediately and never forwarded to MQTT/Home Assistant.
* **Division-by-Zero Guard:** `FlowRateAct` safely handles sub-second intervals (`dtMin < 1/60`).

### New & Extended `[PostProcessing]` Parameters

| Config Key (`config.ini`) | Web UI Label | Default | Visibility | Description |
| :--- | :--- | :---: | :---: | :--- |
| `<NUMBER>.MaxRateType` | Maximum Rate Type | `AdaptiveChange` | Standard | Adds `AdaptiveChange` alongside `AbsoluteChange` and `RateChange`. Uses `MaxRateValue` (per minute) as the adaptive physical flow rate. |
| `<NUMBER>.PlausibilityCheck` | Plausibility Anti-Spike Filter | `true` | Standard | Enables the causal physical flow-rate envelope and multi-read post-gap confirmation filter. |
| `<NUMBER>.MaxFlowRate` | Maximum Plausible Flow Rate (per min) | `0.05` | Standard | Maximum physically plausible flow rate in meter units per minute (e.g. `0.05` m³/min = `50 l/min` = `3.0 m³/h`). Overridden by `MaxRateValue` when `MaxRateType = AdaptiveChange`. |
| `<NUMBER>.MaxConfirmedJump` | Maximum Post-Gap Confirmed Jump | `3.0` | Expert | Hard upper limit for any single confirmed recovery jump after an outage/gap. |
| `<NUMBER>.ConfirmationsRequired` | Confirmations Required (Post-Gap) | `3` | Expert | Number of consecutive consistent readings required to accept a physically reachable post-gap jump exceeding the instant envelope. |

All new parameters are integrated across:
* Firmware C++ parsing & post-processing (`code/components/jomjol_flowcontroll/`)
* Default configuration (`sd-card/config/config.ini`)
* Web UI configuration template & JS parser (`sd-card/html/edit_config_template.html`, `sd-card/html/readconfigparam.js`)
* Parameter tooltip documentation (`param-docs/parameter-pages/PostProcessing/`)
* Unit tests (`code/test/components/jomjol-flowcontroll/`, `code/test/test_suite_flowcontroll.cpp`)

### Recommended `[PostProcessing]` Settings (Residential Water Meter)

```ini
[PostProcessing]
PreValueUse = true
PreValueAgeStartup = 720
main.AllowNegativeRates = false
main.MaxRateValue = 0.05
main.MaxRateType = AdaptiveChange
main.PlausibilityCheck = true
main.ExtendedResolution = true
main.ChangeRateThreshold = 2
main.CheckDigitIncreaseConsistency = false
```

---

## 2. OTA Updates: GitHub Release Auto-Check & One-Click Pull-OTA

### Motivation
Upstream OTA requires manually downloading a release `.zip` archive to a computer or phone and uploading it back to the ESP32 through the browser. This fork adds GitHub Release detection directly on the **OTA Update** page and lets the ESP32 pull and validate update packages over HTTPS/HTTP on its own.

### Web UI Features (`sd-card/html/ota_page.html`)
* **Installed Firmware Display & Release Link:** Shows the currently installed firmware version (`/info?type=FirmwareVersion`, `/info?type=GitTag`) and links directly to the configured repository's GitHub Releases page.
* **GitHub Release Auto-Check:** Queries `https://api.github.com/repos/<owner>/<repo>/releases?per_page=10` from the browser (automatically on page load when enabled, or on demand via **Check for Updates**), selects the preferred `AI-on-the-edge-device__update__*.zip` asset (falling back to `*.bin`), compares semantic versions against the installed tag, and shows status badges (*Update Available*, *Up to Date*, *Prerelease*, *Dev Build*).
* **Configurable Settings:** Persists GitHub repository (`owner/repo`), **Include prereleases**, and **Automatically check for updates on page load** on the SD card (`/sdcard/config/ota_settings.json`).
* **One-Click & Custom URL Pull-OTA:** Triggers on-device download and installation for the detected GitHub release or any manually entered `https://` / `http://` update URL, with live progress polling (automatically resumes if the page is reloaded mid-download) and automatic post-reboot reconnection.
* **Manual Upload Preserved:** Existing browser file upload OTA (`*.zip`, `*.bin`, `*.tfl`/`*.tflite` with MD5 validation) remains fully available.

### Firmware Pull-OTA Backend & Endpoints (`code/components/jomjol_fileserver_ota/`)

| Endpoint | Method | Description |
| :--- | :---: | :--- |
| `/ota?task=settings` | `GET` / `POST` | Loads or persists GitHub OTA settings in `/sdcard/config/ota_settings.json` (`repo`, `includePrereleases`, `autoCheck`). |
| `/ota?task=pull_start` | `POST` | Validates JSON payload (`url`, optional `filename`, optional `expectedSize`), rejects concurrent runs (`409 Conflict`), and launches the asynchronous `task_pull_ota` FreeRTOS task. |
| `/ota?task=pull_status` | `GET` | Returns live Pull-OTA JSON status (`state`: `idle` / `downloading` / `installing` / `failed`, `progress`, `downloadedBytes`, `totalBytes`, `filename`, `error`). |

### Persisted Settings (`/sdcard/config/ota_settings.json`)

| JSON Key | Default | Description |
| :--- | :---: | :--- |
| `repo` | `VertoMomentum/AI-on-the-edge-device` | GitHub repository (`owner/repo`) queried for releases. |
| `includePrereleases` | `false` | Whether prerelease GitHub releases (e.g. `v1.0.0-rc1`) are offered. |
| `autoCheck` | `true` | Automatically check GitHub Releases when opening the OTA Update page. |

### Safety, TLS & Build Details
* **HTTPS & Redirect Support:** Enables `CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS=y`, `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y`, `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_CMN=y`, `CONFIG_MBEDTLS_DEFAULT_MEM_ALLOC=y`, and `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` in `code/sdkconfig.defaults`, with explicit redirect handling (up to 10 hops for GitHub CDN release redirects) and 4 KB chunk streaming to `/sdcard/firmware/`.
* **Input & Binary Validation (`ota_pull_helpers.h/.cpp`):**
  * Strict `owner/repo` validation, `http://`/`https://` URL validation, and safe filename sanitization (rejects path traversal, hidden files, spaces, and disallowed extensions; Pull-OTA permits only `.zip` and `.bin`).
  * Enforces `MAX_FILE_SIZE` (8 MB), verifies full transfer, `Content-Length` / `expectedSize` match, and binary magic headers (`PK` for `.zip`, `0xE9` ESP32 image magic byte for `.bin`) before writing `/sdcard/update.txt` and triggering reboot. Partial or invalid downloads are deleted automatically.
* **HTTP Server & Unit Tests:** Increases `max_uri_handlers` from `41` to `45` in `code/main/server_main.cpp` and adds Unity tests in `code/test/components/jomjol_fileserver_ota/test_server_ota.cpp` (registered in `code/test/test_suite_flowcontroll.cpp`).

---

## 3. Web UI & License Attribution

In compliance with Section 2 (*Obligation to Private Derivatives*) of [`Licence.md`](Licence.md):
* `Licence.md` is preserved unchanged.
* `README.md`, `sd-card/html/index.html`, and `sd-card/html/info.html` clearly identify this repository and firmware as a modified private fork (`VertoMomentum`) based on [jomjol/AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device) and not an official release by the original licensor.

---

## 4. Repository Automation & Developer Tooling

* `.github/workflows/issue-solver.yml` & `.github/workflows/pr-assistant.yml` — Self-hosted sandboxed AI worker workflows (`vertomomentum-ai-worker[bot]`) pinned strictly to the fork repository (`GH_REPO`), initializing recursive submodules and verifying builds with `cd code && pio run --environment esp32cam`.
* `.agents/AGENTS.md` — Project architecture, build hygiene, and license guidelines for contributors and automation.
* `.gitignore` — Ignores auto-generated `code/managed_components/` and local root `/AGENTS.md`.
