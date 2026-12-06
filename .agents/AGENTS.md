# Project: AI-on-the-Edge Device (VertoMomentum Fork)

This repository is a modified private fork of [jomjol/AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device) for digitizing analog water, gas, and electricity meters on an **ESP32-CAM** using ESP-IDF, PlatformIO, and TensorFlow Lite Micro.

---

## 1. Repository Layout

* **`code/`** — PlatformIO / ESP-IDF C++ firmware project (`code/platformio.ini`, default env: `esp32cam`).
  * `code/main/` — Firmware entrypoint (`main.cpp`).
  * `code/components/jomjol_flowcontroll/` — Core digitization pipeline (`ClassFlowPostProcessing`, `ClassFlowDefineTypes`, alignment, CNN evaluation, plausibility checks).
  * `code/components/` — Submodules (`esp32-camera`, `esp-nn`, `esp-tflite-micro`, `stb`, `esp-protocols`) and internal ESP-IDF components (MQTT, Web server, InfluxDB, Webhook, GPIO, logging).
  * `code/test/` — On-device ESP32 Unity test suites (note: there is no PlatformIO `[env:native]` target in `code/platformio.ini`).
* **`sd-card/html/`** — Web UI source files (`index.html`, `info.html`, `edit_config_template.html`, `readconfigparam.js`, etc.).
* **`sd-card/config/`** — Default `config.ini` and neural network model files.
* **`param-docs/parameter-pages/`** — Markdown documentation files used by `tools/parameter-tooltip-generator/generate-param-doc-tooltips.py` during CI builds to generate `edit_config.html` tooltips.

---

## 2. Build & Verification

Always run PlatformIO commands from inside `code/`:

```bash
cd code
pio run --environment esp32cam
```

### Important Build & Git Hygiene Rules
* **Submodules:** Ensure Git submodules are initialized (`git submodule update --init --recursive`) before building.
* **Do NOT commit generated build artifacts:**
  * `code/dependencies.lock` is rewritten by ESP-IDF's component manager during `pio run` with local machine paths. Do **not** commit changes to `code/dependencies.lock` unless you intentionally modified an `idf_component.yml`.
  * `code/managed_components/`, `code/.pio/`, `code/main/version.cpp`, and `sd-card/html/version.txt` are auto-generated and must never be committed.
  * `sd-card/html/edit_config.html` is generated from `sd-card/html/edit_config_template.html` during CI; always edit `edit_config_template.html` and do **not** commit a generated `edit_config.html`.

---

## 3. Coding & Configuration Conventions

* **Language:** Keep all code, comments, config parameter docs, and Web UI text in **English**.
* **C++ / ESP-IDF Constraints:**
  * The firmware compiles with `-fno-exceptions`. Never use C++ exceptions (`try`/`catch`/`throw`).
  * Be mindful of ESP32 DRAM/PSRAM and FreeRTOS stack limits. Avoid large stack allocations and always pair dynamic allocations with proper cleanup.
  * Follow the surrounding style of the file you are editing so diffs against upstream stay minimal and clean.
* **Adding or Changing Configuration Parameters:**
  Whenever you add or modify a parameter in `[PostProcessing]` or another section, keep all places in sync:
  1. C++ types & parser/handler (`code/components/jomjol_flowcontroll/`).
  2. Default config (`sd-card/config/config.ini`).
  3. Web UI config template (`sd-card/html/edit_config_template.html`) and JS parser (`sd-card/html/readconfigparam.js`).
  4. Tooltip Markdown file (`param-docs/parameter-pages/<Section>/<Param>.md`).
  5. Unit tests under `code/test/` when touching post-processing or parsing logic.
* **Security & Secrets:** Never hardcode Wi-Fi passwords, MQTT credentials, API tokens, or local private IP addresses.
* **Fork Changelog:** Whenever you add or modify user-facing features in this fork, update [`FORK_CHANGES.md`](../FORK_CHANGES.md) (and the short summary in `README.md` if it is a major feature) so differences from upstream `jomjol/AI-on-the-edge-device` remain clearly documented.

---

## 4. Licensing & Attribution Rules

* **Project License:** This project is governed by the **Dual Use License** in [`Licence.md`](../Licence.md) (private, non-commercial use only).
* **Mandatory Obligations (Section 2 of `Licence.md`):**
  * **Never modify or remove** `Licence.md`.
  * **Preserve attribution** to the original source and authors (`https://github.com/jomjol/AI-on-the-edge-device`).
  * **Preserve fork notices** in `README.md`, `sd-card/html/index.html`, and `sd-card/html/info.html` that clearly mark this repository and firmware as a modified private fork (`VertoMomentum`) not provided by the original licensor.
