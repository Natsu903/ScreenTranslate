#include "UiBridge.hpp"
#include "domain/logger.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace st::adapters::ui_bridge {

namespace json = boost::json;

std::string TruncateUtf8Safe(std::string_view input, std::size_t maxBytes) {
    if (input.size() <= maxBytes) {
        return std::string(input);
    }
    std::size_t cut = maxBytes;
    // Walk back while at a UTF-8 continuation byte (10xxxxxx).
    while (cut > 0 && (static_cast<unsigned char>(input[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    // Verify the leading byte at `cut` starts a complete sequence within maxBytes.
    if (cut > 0) {
        const unsigned char lead = static_cast<unsigned char>(input[cut]);
        std::size_t seqLen = 1;
        if ((lead & 0x80u) == 0x00u) {
            seqLen = 1;
        } else if ((lead & 0xE0u) == 0xC0u) {
            seqLen = 2;
        } else if ((lead & 0xF0u) == 0xE0u) {
            seqLen = 3;
        } else if ((lead & 0xF8u) == 0xF0u) {
            seqLen = 4;
        }
        if (cut + seqLen <= maxBytes) {
            cut += seqLen;
        }
    }
    return std::string(input.substr(0, cut));
}

std::int64_t CountUtf16CodeUnits(std::string_view utf8) {
    std::int64_t units = 0;
    std::size_t i = 0;
    while (i < utf8.size()) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80u) {
            units += 1;
            i += 1;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < utf8.size()) {
            units += 1;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < utf8.size()) {
            units += 1;
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < utf8.size()) {
            // 4-byte UTF-8 encodes U+10000..U+10FFFF -> surrogate pair (2 UTF-16 code units).
            units += 2;
            i += 4;
        } else {
            units += 1;
            i += 1;
        }
    }
    return units;
}

std::string NormalizeSourceLanguage(std::string_view lang) {
    if (lang.empty() || lang == "auto" || lang == "自动检测") {
        return "自动检测";
    }
    return std::string(lang);
}

std::string NormalizeTargetLanguage(std::string_view lang) {
    if (lang.empty() || lang == "auto" || lang == "自动检测") {
        return "简体中文";
    }
    return std::string(lang);
}

namespace {

bool IsBlankUtf8(std::string_view text) {
    for (unsigned char ch : text) {
        if (!std::isspace(ch)) {
            return false;
        }
    }
    return true;
}

std::string SerializeEnvelope(int protocolVersion, std::uint64_t uiGeneration,
                              const std::string& requestId, const std::string& type,
                              std::uint64_t revision, json::object payload) {
    json::object env;
    env["protocolVersion"] = protocolVersion;
    env["uiGeneration"] = uiGeneration;
    env["requestId"] = requestId;
    env["type"] = type;
    env["revision"] = revision;
    env["payload"] = std::move(payload);
    return json::serialize(env);
}

bool IsAllowedExternalUrl(std::string_view url) {
    return url.rfind("https://developer.microsoft.com/", 0) == 0 ||
           url.rfind("https://learn.microsoft.com/", 0) == 0 ||
           url.rfind("https://github.com/", 0) == 0;
}

bool ValidateHotkeySyntax(const std::vector<std::string>& modifiers, const std::string& key) {
    if (modifiers.empty() || key.empty()) {
        return false;
    }
    for (const auto& m : modifiers) {
        std::string lower = m;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower != "control" && lower != "ctrl" && lower != "alt" &&
            lower != "shift" && lower != "win" && lower != "windows") {
            return false;
        }
    }
    std::string upper = key;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (upper.size() == 1) {
        const char c = upper[0];
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }
    if (upper.size() >= 2 && upper.size() <= 3 && upper[0] == 'F') {
        int fNum = 0;
        for (std::size_t i = 1; i < upper.size(); ++i) {
            if (upper[i] < '0' || upper[i] > '9') {
                return false;
            }
            fNum = fNum * 10 + (upper[i] - '0');
        }
        return fNum >= 1 && fNum <= 12;
    }
    return false;
}

std::string FormatHotkeyDisplay(const std::vector<std::string>& modifiers, const std::string& key) {
    if (modifiers.empty() || key.empty()) {
        return {};
    }
    std::string out;
    auto append = [&out](std::string_view part) {
        if (!out.empty()) out.push_back('+');
        out.append(part);
    };
    bool hasCtrl = false, hasShift = false, hasAlt = false, hasWin = false;
    for (const auto& m : modifiers) {
        std::string lower = m;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "control" || lower == "ctrl") hasCtrl = true;
        else if (lower == "shift") hasShift = true;
        else if (lower == "alt") hasAlt = true;
        else if (lower == "win" || lower == "windows") hasWin = true;
    }
    if (hasCtrl) append("Ctrl");
    if (hasShift) append("Shift");
    if (hasAlt) append("Alt");
    if (hasWin) append("Win");
    std::string upper = key;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    append(upper);
    return out;
}

json::object SettingsToJson(const st::domain::Settings& s) {
    json::object win;
    win["closeAction"] = st::domain::to_string(s.window.closeAction);
    win["reduceMotion"] = s.window.reduceMotion;
    win["theme"] = st::domain::to_string(s.window.theme);
    win["accent"] = st::domain::to_string(s.window.accent);
    win["material"] = st::domain::to_string(s.window.material);

    json::object startup;
    startup["enabled"] = s.startup.enabled;

    json::object model;
    model["locationMode"] = st::domain::to_string(s.model.locationMode);
    model["customDirectory"] = s.model.customDirectory;
    model["fileName"] = s.model.fileName;
    model["loadDelayMilliseconds"] = s.model.loadDelayMilliseconds;
    model["idleUnloadSeconds"] = s.model.idleUnloadSeconds;
    model["startupTimeoutSeconds"] = s.model.startupTimeoutSeconds;
    model["deviceMode"] = st::domain::to_string(s.model.deviceMode);

    json::object screenshot;
    json::array mods;
    for (const auto& m : s.screenshot.hotkeyModifiers) {
        mods.emplace_back(m);
    }
    screenshot["hotkeyModifiers"] = std::move(mods);
    screenshot["hotkeyVirtualKey"] = s.screenshot.hotkeyVirtualKey;
    screenshot["ocrIdleSeconds"] = s.screenshot.ocrIdleSeconds;
    screenshot["preloadDuringRecognition"] = s.screenshot.preloadDuringRecognition;

    json::object selection;
    selection["dragToTranslate"] = s.selection.dragToTranslate;
    selection["hoverToTranslate"] = s.selection.hoverToTranslate;
    selection["selectionDebounceMilliseconds"] = s.selection.selectionDebounceMilliseconds;
    selection["hoverDelayMilliseconds"] = s.selection.hoverDelayMilliseconds;
    selection["targetLanguage"] = s.selection.targetLanguage;
    json::array excl;
    for (const auto& e : s.selection.excludedApplications) {
        excl.emplace_back(e);
    }
    selection["excludedApplications"] = std::move(excl);

    json::object localApi;
    localApi["enabled"] = s.localApi.enabled;
    localApi["bindAddress"] = s.localApi.bindAddress;
    localApi["port"] = s.localApi.port;
    localApi["maxQueuedApiRequests"] = s.localApi.maxQueuedApiRequests;
    localApi["requestsPerSecond"] = s.localApi.requestsPerSecond;
    localApi["burstRequests"] = s.localApi.burstRequests;
    json::array origins;
    for (const auto& o : s.localApi.allowedOrigins) {
        origins.emplace_back(o);
    }
    localApi["allowedOrigins"] = std::move(origins);

    json::object root;
    root["schemaVersion"] = s.schemaVersion;
    root["window"] = std::move(win);
    root["startup"] = std::move(startup);
    root["model"] = std::move(model);
    root["screenshot"] = std::move(screenshot);
    root["selection"] = std::move(selection);
    root["localApi"] = std::move(localApi);
    return root;
}

}  // namespace

UiBridge::UiBridge(st::domain::ISettingsStore& settingsStore,
                   st::domain::DiagnosticsRingBuffer& diagnostics,
                   UiBridgeCallbacks callbacks)
    : settingsStore_(settingsStore),
      diagnostics_(diagnostics),
      callbacks_(std::move(callbacks)) {
#ifdef ST_BUILD_GIT_COMMIT
    buildMetadata_.buildCommit = ST_BUILD_GIT_COMMIT;
#endif
#ifdef ST_BUILD_GIT_DIRTY
    buildMetadata_.buildDirty = (ST_BUILD_GIT_DIRTY != 0);
#endif
#ifdef ST_BUILD_TIMESTAMP_UTC
    buildMetadata_.buildTimestampUtc = ST_BUILD_TIMESTAMP_UTC;
#endif
}

void UiBridge::SetSettings(const st::domain::Settings& settings) {
    settings_ = settings;
    st::domain::sanitize_settings(settings_);
    ++settingsRevision_;
    ++revision_;
}

void UiBridge::SetModelView(ModelUiView modelView) {
    modelView_ = std::move(modelView);
    ++revision_;
}

void UiBridge::SetLocalApiView(LocalApiUiView apiView) {
    apiView_ = std::move(apiView);
    ++revision_;
}

void UiBridge::SetHotkeyStatus(HotkeyStatusUiView status) {
    hotkeyStatus_ = std::move(status);
    ++revision_;
}

void UiBridge::SetSettingsWarning(std::optional<SettingsWarningUiView> warning) {
    settingsWarning_ = std::move(warning);
    ++revision_;
}

void UiBridge::SetRoute(std::string route, std::string section) {
    route_ = std::move(route);
    settingsSection_ = std::move(section);
}

void UiBridge::SetSystemFlags(std::string accentHex, bool reduceMotion, bool highContrast) {
    systemAccentHex_ = std::move(accentHex);
    systemReduceMotion_ = reduceMotion;
    highContrast_ = highContrast;
}

void UiBridge::SetOcrAvailable(bool available) {
    ocrAvailable_ = available;
    ocrHealth_.ocrAvailable = available;
    if (ocrHealth_.ocrStatus == "unverified" || ocrHealth_.ocrStatus.empty()) {
        ocrHealth_.ocrStatus = available ? "assets_ready" : "assets_missing";
    }
    ++revision_;
}

void UiBridge::SetOcrHealth(OcrHealthView health) {
    ocrAvailable_ = health.ocrAvailable;
    ocrHealth_ = std::move(health);
    ++revision_;
}

void UiBridge::SetBuildMetadata(BuildMetadataView meta) {
    buildMetadata_ = std::move(meta);
    ++revision_;
}

void UiBridge::SetStartupStatus(const st::domain::StartupRegistrationState& status) {
    startupStatus_ = status;
}

void UiBridge::ResetTranslationViewLocked() {
    translationView_ = TranslationUiView{};
    translationView_.contentGeneration = contentGeneration_;
    translationView_.sourceLang = draft_.sourceLang;
    translationView_.targetLang = draft_.targetLang;
}

void UiBridge::ClearSession(const std::string& reason, bool notifyHost) {
    const std::string activeTaskId =
        (translationView_.status == "running") ? translationView_.requestId : std::string{};
    ++contentGeneration_;
    if (!activeTaskId.empty() && callbacks_.onTranslationCancel) {
        callbacks_.onTranslationCancel(activeTaskId);
    }

    const std::string keepSourceLang = NormalizeSourceLanguage(draft_.sourceLang);
    const std::string keepTargetLang = NormalizeTargetLanguage(
        draft_.targetLang.empty() ? settings_.selection.targetLanguage : draft_.targetLang);
    const std::uint64_t nextResetToken = draft_.draftResetToken + 1;

    draft_ = DraftState{};
    draft_.sourceLang = keepSourceLang;
    draft_.targetLang = keepTargetLang;
    draft_.draftRevision = 0;
    draft_.draftResetToken = nextResetToken;

    lastChunksSource_.clear();
    lastChunks_.clear();
    ResetTranslationViewLocked();
    ++revision_;

    if (notifyHost && callbacks_.onSessionCleared) {
        callbacks_.onSessionCleared(reason);
    }
}

void UiBridge::ClearDraft() {
    ClearSession("clear-draft", true);
}

void UiBridge::LoadCardTransfer(const CardTransferPayload& payload) {
    const std::string activeTaskId =
        (translationView_.status == "running") ? translationView_.requestId : std::string{};
    ++contentGeneration_;
    if (!activeTaskId.empty() && callbacks_.onTranslationCancel) {
        callbacks_.onTranslationCancel(activeTaskId);
    }

    const std::uint64_t nextResetToken = draft_.draftResetToken + 1;
    const std::string safeSource = TruncateUtf8Safe(payload.sourceUtf8, kMaxDraftBytes);
    const std::int64_t endCursor = CountUtf16CodeUnits(safeSource);
    const std::string srcLang = NormalizeSourceLanguage(payload.sourceLang);
    const std::string tgtLang = NormalizeTargetLanguage(
        payload.targetLang.empty() ? settings_.selection.targetLanguage : payload.targetLang);

    draft_.sourceLang = srcLang;
    draft_.targetLang = tgtLang;
    draft_.sourceText = safeSource;
    draft_.cursorStart = endCursor;
    draft_.cursorEnd = endCursor;
    draft_.draftRevision = 0;
    draft_.draftResetToken = nextResetToken;
    lastChunksSource_.clear();
    lastChunks_.clear();

    translationView_ = TranslationUiView{};
    translationView_.requestId =
        payload.requestId.empty() ? std::string("card-transfer") : payload.requestId;
    translationView_.contentGeneration = contentGeneration_;
    translationView_.sourceText = safeSource;
    translationView_.sourceLang = srcLang;
    translationView_.targetLang = tgtLang;
    translationView_.confirmedText = payload.translatedUtf8;
    translationView_.lowConfidenceOcr = payload.lowConfidenceOcr;
    translationView_.fromCache = (payload.finishReason == "cache_hit");

    if (payload.status == "cancelled" || payload.finishReason == "cancelled") {
        translationView_.status = "cancelled";
        translationView_.finishReason = "cancelled";
    } else if (payload.status == "error" || payload.finishReason == "error") {
        translationView_.status = "error";
        translationView_.finishReason = "error";
    } else if (payload.status == "done" || !payload.translatedUtf8.empty()) {
        translationView_.status = "done";
        if (payload.truncated || payload.finishReason == "length") {
            translationView_.finishReason = "length";
        } else if (!payload.finishReason.empty()) {
            translationView_.finishReason = payload.finishReason;
        } else {
            translationView_.finishReason = "stop";
        }
    } else {
        translationView_.status = "idle";
        translationView_.finishReason.clear();
    }

    ++revision_;
}

void UiBridge::LoadTextInMainWindow(const std::string& sourceUtf8,
                                    const std::string& translatedUtf8) {
    CardTransferPayload p;
    p.requestId = "card-transfer";
    p.sourceUtf8 = sourceUtf8;
    p.translatedUtf8 = translatedUtf8;
    p.sourceLang = draft_.sourceLang;
    p.targetLang = settings_.selection.targetLanguage;
    p.status = translatedUtf8.empty() ? "idle" : "done";
    p.finishReason = translatedUtf8.empty() ? "" : "stop";
    LoadCardTransfer(p);
}

json::object UiBridge::BuildModelJson() const {
    json::object modelObj;
    modelObj["state"] = modelView_.state;
    modelObj["activeModelId"] = modelView_.activeModelId;
    modelObj["fileName"] = modelView_.fileName;
    modelObj["resolvedDirectory"] = modelView_.resolvedDirectory;
    modelObj["resolvedPath"] = modelView_.resolvedPath;

    json::array catalogArr;
    for (const auto& item : modelView_.catalog) {
        json::object entry;
        entry["id"] = item.modelId;
        entry["fileName"] = item.fileName;
        entry["displayName"] = item.fileName + (item.isVerifiedBaseline ? "" : " (兼容性未验证)");
        entry["sizeBytes"] = item.sizeBytes;
        entry["valid"] = item.headerValid && item.readable;
        entry["verificationLevel"] = item.verificationLevel;
        catalogArr.push_back(std::move(entry));
    }
    modelObj["catalog"] = std::move(catalogArr);
    modelObj["idleRemainingSeconds"] = modelView_.idleRemainingSeconds.has_value()
                                           ? json::value(*modelView_.idleRemainingSeconds)
                                           : json::value(nullptr);
    modelObj["loadElapsedMs"] = modelView_.loadElapsedMs.has_value()
                                    ? json::value(*modelView_.loadElapsedMs)
                                    : json::value(nullptr);
    modelObj["keepLoaded"] = modelView_.keepLoaded;
    modelObj["pauseAutoLoad"] = modelView_.pauseAutoLoad;
    modelObj["unloadAfterCurrent"] = modelView_.unloadAfterCurrent;
    modelObj["hasPreviousValidModel"] = modelView_.hasPreviousValidModel;
    modelObj["queuedCount"] = static_cast<std::uint64_t>(modelView_.queuedCount);
    modelObj["activeCount"] = static_cast<std::uint64_t>(modelView_.activeCount);
    modelObj["hasPendingSwitch"] = modelView_.hasPendingSwitch;
    modelObj["pendingSwitchFileName"] = modelView_.pendingSwitchFileName.empty()
                                            ? json::value(nullptr)
                                            : json::value(modelView_.pendingSwitchFileName);
    modelObj["cpuFallbackActive"] = modelView_.cpuFallbackActive;
    modelObj["loadStage"] =
        modelView_.loadStage.empty() ? json::value(nullptr) : json::value(modelView_.loadStage);
    modelObj["snapshotTimeMs"] = modelView_.snapshotTimeMs;
    if (modelView_.pendingFolderPreview.has_value()) {
        const auto& pfp = *modelView_.pendingFolderPreview;
        json::object pfpObj;
        pfpObj["directory"] = pfp.directory;
        pfpObj["preferredMissing"] = pfp.preferredMissing;
        json::array pfpCands;
        for (const auto& item : pfp.candidates) {
            json::object entry;
            entry["id"] = item.modelId;
            entry["fileName"] = item.fileName;
            entry["displayName"] =
                item.fileName + (item.isVerifiedBaseline ? "" : " (兼容性未验证)");
            entry["sizeBytes"] = item.sizeBytes;
            entry["valid"] = item.headerValid && item.readable;
            entry["verificationLevel"] = item.verificationLevel;
            pfpCands.push_back(std::move(entry));
        }
        pfpObj["candidates"] = std::move(pfpCands);
        modelObj["pendingFolderPreview"] = std::move(pfpObj);
    } else {
        modelObj["pendingFolderPreview"] = nullptr;
    }
    modelObj["errorCode"] =
        modelView_.errorCode.empty() ? json::value(nullptr) : json::value(modelView_.errorCode);
    modelObj["errorMessage"] =
        modelView_.errorMessage.empty() ? json::value(nullptr) : json::value(modelView_.errorMessage);
    return modelObj;
}

json::object UiBridge::BuildDiagnosticsJson(bool includeLogs,
                                            bool omitLogsWhenExcluded) const {
    json::object diagObj;
    diagObj["appVersion"] = "0.1.0";
    diagObj["buildCommit"] = buildMetadata_.buildCommit;
    diagObj["buildDirty"] = buildMetadata_.buildDirty;
    if (!buildMetadata_.buildTimestampUtc.empty()) {
        diagObj["buildTimestampUtc"] = buildMetadata_.buildTimestampUtc;
    }
    diagObj["webBuildId"] = buildMetadata_.webBuildId;
    diagObj["engineVersion"] = "llama-server";
    diagObj["ocrAvailable"] = ocrAvailable_;
    diagObj["ocrStatus"] = ocrHealth_.ocrStatus.empty() ? "unverified" : ocrHealth_.ocrStatus;
    diagObj["ocrLastError"] =
        ocrHealth_.ocrLastError.empty() ? json::value(nullptr) : json::value(ocrHealth_.ocrLastError);
    diagObj["ocrLastErrorAtIso"] =
        ocrHealth_.ocrLastErrorAtIso.empty() ? json::value(nullptr) : json::value(ocrHealth_.ocrLastErrorAtIso);
    diagObj["ocrLastSuccessAtIso"] =
        ocrHealth_.ocrLastSuccessAtIso.empty() ? json::value(nullptr) : json::value(ocrHealth_.ocrLastSuccessAtIso);
    diagObj["ocrSelfTestRunning"] = ocrHealth_.ocrSelfTestRunning;
    diagObj["apiListening"] = apiView_.listening;
    diagObj["apiState"] = apiView_.apiState.empty()
                              ? (apiView_.listening ? "listening"
                                                    : (settings_.localApi.enabled ? "failed" : "disabled"))
                              : apiView_.apiState;
    diagObj["apiPort"] = apiView_.listening ? apiView_.port : settings_.localApi.port;
    diagObj["maskedApiKey"] = apiView_.maskedApiKey;
    diagObj["apiError"] =
        apiView_.apiError.empty() ? json::value(nullptr) : json::value(apiView_.apiError);
    json::array logsArr;
    json::array structuredArr;
    if (auto logger = st::domain::get_global_logger()) {
        diagObj["logDirectory"] = logger->log_directory_utf8();
        if (includeLogs) {
            const auto entries = logger->recent_entries(std::nullopt, 200);
            for (const auto& rec : entries) {
                std::string line = rec.isoTimestamp + " [" +
                                   std::string(st::domain::to_upper_string(rec.level)) + "] [" +
                                   rec.category + "] [" + rec.event + "]";
                if (!rec.errorCode.empty()) {
                    line += " [code=" + rec.errorCode + "]";
                }
                line += " " + rec.message;
                logsArr.emplace_back(std::move(line));

                json::object obj;
                obj["timestampEpochMs"] = rec.timestampEpochMs;
                obj["isoTimestamp"] = rec.isoTimestamp;
                obj["level"] = std::string(st::domain::to_string(rec.level));
                obj["category"] = rec.category;
                obj["event"] = rec.event;
                if (!rec.errorCode.empty()) {
                    obj["errorCode"] = rec.errorCode;
                }
                obj["message"] = rec.message;
                structuredArr.push_back(std::move(obj));
            }
        }
        const auto st = logger->stats();
        json::object statsObj;
        statsObj["totalFiles"] = static_cast<std::uint64_t>(st.totalFiles);
        statsObj["totalBytes"] = st.totalBytes;
        statsObj["debugCount"] = static_cast<std::uint64_t>(st.debugCount);
        statsObj["infoCount"] = static_cast<std::uint64_t>(st.infoCount);
        statsObj["warnCount"] = static_cast<std::uint64_t>(st.warnCount);
        statsObj["errorCount"] = static_cast<std::uint64_t>(st.errorCount);
        statsObj["fatalCount"] = static_cast<std::uint64_t>(st.fatalCount);
        statsObj["auditCount"] = static_cast<std::uint64_t>(st.auditCount);
        statsObj["lastCleanedFiles"] = static_cast<std::uint64_t>(st.lastCleanedFiles);
        statsObj["lastCleanedBytes"] = st.lastCleanedBytes;
        diagObj["logStats"] = std::move(statsObj);
    } else if (includeLogs) {
        for (const auto& entry : diagnostics_.snapshot()) {
            logsArr.emplace_back("[" + entry.stage + "] " + entry.safeMessage);
        }
    }
    if (includeLogs || !omitLogsWhenExcluded) {
        diagObj["logEntries"] = std::move(structuredArr);
        diagObj["recentLogs"] = std::move(logsArr);
    }
    return diagObj;
}

json::object UiBridge::BuildSnapshotPayload() const {
    json::object modelObj = BuildModelJson();

    json::object translationObj;
    translationObj["requestId"] =
        translationView_.requestId.empty() ? json::value(nullptr) : json::value(translationView_.requestId);
    translationObj["contentGeneration"] = translationView_.contentGeneration;
    translationObj["status"] = translationView_.status;
    translationObj["sourceText"] = translationView_.sourceText;
    translationObj["sourceLang"] = translationView_.sourceLang;
    translationObj["targetLang"] = translationView_.targetLang;
    translationObj["confirmedText"] = translationView_.confirmedText;
    translationObj["pendingChunk"] = "";
    translationObj["finishReason"] =
        translationView_.finishReason.empty() ? json::value(nullptr) : json::value(translationView_.finishReason);
    translationObj["elapsedMs"] =
        translationView_.elapsedMs > 0.0 ? json::value(translationView_.elapsedMs) : json::value(nullptr);
    translationObj["errorCode"] =
        translationView_.errorCode.empty() ? json::value(nullptr) : json::value(translationView_.errorCode);
    translationObj["errorMessage"] =
        translationView_.errorMessage.empty() ? json::value(nullptr) : json::value(translationView_.errorMessage);
    translationObj["retryable"] = translationView_.retryable;
    translationObj["fromCache"] = translationView_.fromCache;
    translationObj["lowConfidenceOcr"] = translationView_.lowConfidenceOcr;
    json::array truncIdxArr;
    for (int idx : translationView_.truncatedChunkIndices) {
        truncIdxArr.emplace_back(idx);
    }
    translationObj["truncatedChunkIndices"] = std::move(truncIdxArr);
    translationObj["totalChunks"] = static_cast<std::uint64_t>(translationView_.totalChunks);

    json::object draftObj;
    draftObj["sourceLang"] = NormalizeSourceLanguage(draft_.sourceLang);
    draftObj["targetLang"] = NormalizeTargetLanguage(draft_.targetLang);
    draftObj["sourceText"] = draft_.sourceText;
    draftObj["cursorStart"] = draft_.cursorStart;
    draftObj["cursorEnd"] = draft_.cursorEnd;
    draftObj["draftRevision"] = draft_.draftRevision;
    draftObj["draftResetToken"] = draft_.draftResetToken;

    json::object diagObj = BuildDiagnosticsJson(route_ == "diagnostics");

    json::object startupObj;
    startupObj["registered"] = startupStatus_.enabled;
    startupObj["stalePath"] = startupStatus_.stalePath;
    startupObj["targetPath"] = startupStatus_.targetPath;

    json::object hotkeyObj;
    hotkeyObj["effectiveHotkey"] = hotkeyStatus_.effectiveHotkey;
    hotkeyObj["registered"] = hotkeyStatus_.registered;
    hotkeyObj["requestedHotkey"] = hotkeyStatus_.requestedHotkey.empty()
                                         ? FormatHotkeyDisplay(settings_.screenshot.hotkeyModifiers,
                                                               settings_.screenshot.hotkeyVirtualKey)
                                         : hotkeyStatus_.requestedHotkey;
    hotkeyObj["lastError"] = hotkeyStatus_.lastError.empty()
                                 ? json::value(nullptr)
                                 : json::value(hotkeyStatus_.lastError);

    json::object snapshot;
    snapshot["revision"] = revision_;
    snapshot["settingsRevision"] = settingsRevision_;
    snapshot["uiGeneration"] = uiGeneration_;
    snapshot["route"] = route_;
    if (!settingsSection_.empty()) {
        snapshot["settingsSection"] = settingsSection_;
    }
    snapshot["systemAccentHex"] =
        systemAccentHex_.empty() ? json::value(nullptr) : json::value(systemAccentHex_);
    snapshot["systemReduceMotion"] = systemReduceMotion_;
    snapshot["highContrast"] = highContrast_;
    snapshot["settings"] = SettingsToJson(settings_);
    snapshot["hotkeyStatus"] = std::move(hotkeyObj);
    if (settingsWarning_.has_value()) {
        json::object warnObj;
        warnObj["fallbackReason"] = settingsWarning_->fallbackReason;
        warnObj["backupPath"] = settingsWarning_->backupPath.empty()
                                    ? json::value(nullptr)
                                    : json::value(settingsWarning_->backupPath);
        warnObj["message"] = settingsWarning_->message;
        snapshot["settingsWarning"] = std::move(warnObj);
    } else {
        snapshot["settingsWarning"] = nullptr;
    }
    snapshot["startupStatus"] = std::move(startupObj);
    snapshot["model"] = std::move(modelObj);
    snapshot["translation"] = std::move(translationObj);
    snapshot["draft"] = std::move(draftObj);
    snapshot["diagnostics"] = std::move(diagObj);
    return snapshot;
}

void UiBridge::SendSnapshot(const std::string& requestId) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "state.snapshot",
                                              revision_, BuildSnapshotPayload());
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendModelDelta(const std::string& requestId) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["model"] = BuildModelJson();
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "state.delta",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendLocalApiDelta(const std::string& requestId) {
    SendDiagnosticsDelta(requestId, false);
}

void UiBridge::SendDiagnosticsDelta(const std::string& requestId, bool includeLogs) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["diagnostics"] = BuildDiagnosticsJson(includeLogs, true);
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "state.delta",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendNavigate(const std::string& route, const std::string& section) {
    route_ = route;
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["route"] = route;
    if (!section.empty()) {
        payload["section"] = section;
    }
    const std::string msg =
        SerializeEnvelope(1, uiGeneration_, "host-nav", "ui.navigate", revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendOperationFailed(const std::string& requestId, const std::string& code,
                                   const std::string& message) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["code"] = code;
    payload["message"] = message;
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "operation.failed",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendClipboardResult(const std::string& requestId, bool ok,
                                   const std::string& errorCode,
                                   const std::string& errorMessage) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["requestId"] = requestId;
    payload["ok"] = ok;
    payload["errorCode"] = errorCode.empty() ? json::value(nullptr) : json::value(errorCode);
    payload["errorMessage"] =
        errorMessage.empty() ? json::value(nullptr) : json::value(errorMessage);
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "clipboard.result",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendApiRotateKeyResult(const std::string& requestId, bool ok,
                                      const std::string& maskedApiKey,
                                      const std::string& errorMessage) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["ok"] = ok;
    payload["maskedApiKey"] =
        maskedApiKey.empty() ? json::value(nullptr) : json::value(maskedApiKey);
    payload["errorMessage"] =
        errorMessage.empty() ? json::value(nullptr) : json::value(errorMessage);
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "api.rotateKeyResult",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::SendModelValidateResult(const std::string& requestId, const std::string& fileName,
                                       bool ok, const std::string& verificationLevel,
                                       const std::string& errorCode,
                                       const std::string& errorMessage) {
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["fileName"] = fileName;
    payload["ok"] = ok;
    payload["verificationLevel"] = verificationLevel;
    payload["errorCode"] = errorCode.empty() ? json::value(nullptr) : json::value(errorCode);
    payload["errorMessage"] =
        errorMessage.empty() ? json::value(nullptr) : json::value(errorMessage);
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "model.validateResult",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::HandleIncomingJson(std::uint64_t sourceUiGeneration, const std::string& jsonUtf8) {
    if (jsonUtf8.size() > kMaxMessageBytes) {
        diagnostics_.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Warning, "ui_bridge",
            st::domain::ErrorCode::InvalidArgument, "Rejected oversized WebMessage"});
        st::domain::log_warn("ui_bridge", "oversized_webmessage",
                             "Rejected oversized WebMessage bytes=" + std::to_string(jsonUtf8.size()),
                             "invalid_argument");
        return;
    }

    boost::system::error_code ec;
    json::value val = json::parse(jsonUtf8, ec);
    if (ec || !val.is_object()) {
        diagnostics_.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Warning, "ui_bridge",
            st::domain::ErrorCode::InvalidArgument, "Rejected malformed JSON WebMessage"});
        st::domain::log_warn("ui_bridge", "malformed_webmessage",
                             "Rejected malformed JSON WebMessage", "invalid_argument");
        return;
    }

    const auto& obj = val.as_object();
    const auto* pv = obj.if_contains("protocolVersion");
    const auto* typeVal = obj.if_contains("type");
    const auto* reqVal = obj.if_contains("requestId");
    const auto* payloadVal = obj.if_contains("payload");
    if (!pv || !pv->is_int64() || pv->as_int64() != 1 || !typeVal || !typeVal->is_string() ||
        !reqVal || !reqVal->is_string() || !payloadVal || !payloadVal->is_object()) {
        diagnostics_.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Warning, "ui_bridge",
            st::domain::ErrorCode::InvalidArgument,
            "Rejected WebMessage missing required protocol_v1 fields"});
        st::domain::log_warn("ui_bridge", "invalid_webmessage",
                             "Rejected WebMessage missing required protocol_v1 fields",
                             "invalid_argument");
        return;
    }

    const std::string type = std::string(typeVal->as_string());
    const std::string requestId = std::string(reqVal->as_string());
    if (requestId.empty() || requestId.size() > 128) {
        return;
    }

    if (sourceUiGeneration != uiGeneration_) {
        return;
    }

    if (const auto* msgGen = obj.if_contains("uiGeneration")) {
        if (msgGen->is_int64() && msgGen->as_int64() != 0 &&
            static_cast<std::uint64_t>(msgGen->as_int64()) != uiGeneration_) {
            if (type != "ui.hello") {
                return;
            }
        }
    }

    const auto& payload = payloadVal->as_object();

    if (type == "ui.hello") {
        SendSnapshot(requestId);
        return;
    }
    if (type == "ui.ready") {
        if (callbacks_.onUiReady) {
            callbacks_.onUiReady(uiGeneration_);
        }
        return;
    }
    if (type == "session.flush") {
        HandleSessionFlush(payload);
        if (callbacks_.onSessionFlushed) {
            callbacks_.onSessionFlushed(uiGeneration_);
        }
        return;
    }
    if (type == "session.clear") {
        ClearSession("user-clear", true);
        SendSnapshot(requestId);
        return;
    }
    if (type == "settings.patch") {
        HandleSettingsPatch(requestId, obj, payload);
        return;
    }
    if (type == "dialog.pickFolder") {
        if (callbacks_.onPickFolderRequested) {
            callbacks_.onPickFolderRequested(requestId);
        }
        return;
    }
    if (type == "clipboard.write") {
        if (const auto* textVal = payload.if_contains("text"); textVal && textVal->is_string()) {
            if (callbacks_.onClipboardWrite) {
                const auto res = callbacks_.onClipboardWrite(std::string(textVal->as_string()));
                if (res.has_value()) {
                    SendClipboardResult(requestId, true);
                } else {
                    SendClipboardResult(requestId, false,
                                        std::string(st::domain::to_string(res.error().code)),
                                        res.error().safeMessage);
                }
            } else {
                SendClipboardResult(requestId, false, "clipboard_unavailable",
                                    "剪贴板暂时不可用，原文已保留。");
            }
        } else {
            SendClipboardResult(requestId, false, "invalid_request",
                                "剪贴板写入内容无效。");
        }
        return;
    }
    if (type == "shell.openExternal") {
        if (const auto* urlVal = payload.if_contains("url"); urlVal && urlVal->is_string()) {
            const std::string url(urlVal->as_string());
            if (IsAllowedExternalUrl(url) && callbacks_.onOpenExternal) {
                callbacks_.onOpenExternal(url);
            }
        }
        return;
    }
    if (type == "model.load") {
        std::string fileName;
        if (const auto* fn = payload.if_contains("fileName"); fn && fn->is_string()) {
            fileName = std::string(fn->as_string());
        }
        if (callbacks_.onModelLoad) {
            callbacks_.onModelLoad(requestId, fileName);
        }
        return;
    }
    if (type == "model.unload") {
        std::string mode = "now";
        if (const auto* m = payload.if_contains("mode"); m && m->is_string()) {
            mode = std::string(m->as_string());
        }
        bool boolVal = true;
        if (const auto* v = payload.if_contains("value"); v && v->is_bool()) {
            boolVal = v->as_bool();
        }
        if (mode == "keepLoaded") {
            if (callbacks_.onSetKeepLoaded) {
                callbacks_.onSetKeepLoaded(boolVal);
            }
            return;
        }
        if (mode == "pause") {
            if (callbacks_.onSetPauseAutoLoad) {
                callbacks_.onSetPauseAutoLoad(boolVal);
            }
            return;
        }
        bool forceCancel = (mode == "forceCancel");
        if (const auto* fc = payload.if_contains("forceCancel"); fc && fc->is_bool()) {
            forceCancel = fc->as_bool();
        }
        if (callbacks_.onModelUnload) {
            callbacks_.onModelUnload(requestId, forceCancel);
        }
        return;
    }
    if (type == "translation.submit") {
        HandleTranslationSubmit(payload);
        return;
    }
    if (type == "screenshot.capture") {
        if (callbacks_.onCaptureScreenshot) {
            callbacks_.onCaptureScreenshot();
        }
        return;
    }
    if (type == "model.openDirectory") {
        if (callbacks_.onModelOpenDirectory) {
            callbacks_.onModelOpenDirectory(requestId);
        }
        return;
    }
    if (type == "model.rescan") {
        if (callbacks_.onRescanModels) {
            modelView_ = callbacks_.onRescanModels(settings_.model);
            ++revision_;
            SendSnapshot(requestId);
        }
        return;
    }
    if (type == "model.validate") {
        std::string fileName = settings_.model.fileName;
        std::string directory;
        if (const auto* fn = payload.if_contains("fileName"); fn && fn->is_string()) {
            fileName = std::string(fn->as_string());
        }
        if (const auto* dir = payload.if_contains("directory"); dir && dir->is_string()) {
            directory = std::string(dir->as_string());
        }
        if (callbacks_.onModelValidate) {
            callbacks_.onModelValidate(requestId, fileName, directory);
        }
        return;
    }
    if (type == "model.confirmFolder") {
        if (!modelView_.pendingFolderPreview.has_value()) {
            SendSnapshot(requestId);
            return;
        }
        std::string fileName;
        if (const auto* fn = payload.if_contains("fileName"); fn && fn->is_string()) {
            fileName = std::string(fn->as_string());
        }
        if (!fileName.empty() && !st::domain::is_safe_leaf_filename(fileName)) {
            SendOperationFailed(requestId, "model_invalid", "所选模型文件名无效。");
            return;
        }
        auto next = settings_;
        next.model.locationMode = st::domain::LocationMode::CustomDirectory;
        next.model.customDirectory = modelView_.pendingFolderPreview->directory;
        if (!fileName.empty()) {
            next.model.fileName = fileName;
        }
        st::domain::sanitize_settings(next);
        const auto saveRes = settingsStore_.save(next);
        if (!saveRes.has_value()) {
            SendOperationFailed(requestId, "settings_save_failed",
                                "设置未保存，已保留原设置。");
            SendSnapshot(requestId);
            return;
        }
        settings_ = std::move(next);
        ++settingsRevision_;
        sectionRevisions_["model"] = settingsRevision_;
        modelView_.pendingFolderPreview.reset();
        if (callbacks_.onRescanModels) {
            modelView_ = callbacks_.onRescanModels(settings_.model);
        }
        ++revision_;
        if (callbacks_.onSettingsApplied) {
            callbacks_.onSettingsApplied(settings_);
        }
        SendSnapshot(requestId);
        return;
    }
    if (type == "model.cancelFolderPreview") {
        modelView_.pendingFolderPreview.reset();
        ++revision_;
        SendSnapshot(requestId);
        return;
    }
    if (type == "model.restoreDefault") {
        if (callbacks_.onModelRestoreDefault) {
            callbacks_.onModelRestoreDefault(requestId);
        }
        return;
    }
    if (type == "model.restorePrevious") {
        if (callbacks_.onModelRestorePrevious) {
            callbacks_.onModelRestorePrevious(requestId);
        }
        return;
    }
    if (type == "model.cancelSwitch") {
        if (callbacks_.onModelCancelSwitch) {
            callbacks_.onModelCancelSwitch(requestId);
        }
        return;
    }
    if (type == "startup.repair") {
        if (callbacks_.onStartupRepair) {
            auto res = callbacks_.onStartupRepair();
            if (!res.has_value()) {
                SendOperationFailed(requestId, "startup_registration_failed",
                                    res.error().safeMessage);
            } else {
                startupStatus_ = res.value();
                settings_.startup.enabled = startupStatus_.enabled;
                (void)settingsStore_.save(settings_);
                ++revision_;
            }
            SendSnapshot(requestId);
        }
        return;
    }
    if (type == "translation.cancel") {
        std::string targetReqId = requestId;
        if (const auto* rid = payload.if_contains("requestId"); rid && rid->is_string()) {
            targetReqId = std::string(rid->as_string());
        }
        if (callbacks_.onTranslationCancel) {
            callbacks_.onTranslationCancel(targetReqId);
        }
        return;
    }
    if (type == "api.copyKey") {
        if (callbacks_.onApiCopyKey) {
            const auto res = callbacks_.onApiCopyKey();
            if (res.has_value()) {
                SendClipboardResult(requestId, true);
            } else {
                SendClipboardResult(requestId, false,
                                    std::string(st::domain::to_string(res.error().code)),
                                    res.error().safeMessage);
            }
        } else {
            SendClipboardResult(requestId, false, "clipboard_unavailable",
                                "剪贴板暂时不可用，原文已保留。");
        }
        return;
    }
    if (type == "api.rotateKey") {
        if (callbacks_.onApiRotateKey) {
            const auto res = callbacks_.onApiRotateKey();
            if (res.has_value()) {
                apiView_.maskedApiKey = res.value();
                ++revision_;
                SendApiRotateKeyResult(requestId, true, res.value());
                SendSnapshot(requestId);
            } else {
                SendApiRotateKeyResult(requestId, false, "", res.error().safeMessage);
                SendOperationFailed(requestId, "api_key_rotate_failed", res.error().safeMessage);
            }
        }
        return;
    }
    if (type == "diagnostics.openLogDir") {
        if (callbacks_.onOpenLogDirectory) {
            callbacks_.onOpenLogDirectory();
        }
        return;
    }
    if (type == "diagnostics.cleanupLogs") {
        if (callbacks_.onCleanupLogs) {
            callbacks_.onCleanupLogs(requestId);
        }
        return;
    }
    if (type == "diagnostics.refreshLogs") {
        route_ = "diagnostics";
        SendDiagnosticsDelta(requestId, true);
        return;
    }
    if (type == "diagnostics.runOcrSelfTest") {
        if (callbacks_.onRunOcrSelfTest) {
            callbacks_.onRunOcrSelfTest(requestId);
        }
        return;
    }
}

void UiBridge::HandleTranslationSubmit(const json::object& payload) {
    // A03: single active main-window translation task gate.
    if (translationView_.status == "running") {
        return;
    }

    // Check reset token so a submit sent before a clear/lock/card-import cannot resurrect stale text.
    if (const auto* rt = payload.if_contains("draftResetToken"); rt && rt->is_int64()) {
        const auto token = static_cast<std::uint64_t>(std::max<std::int64_t>(0, rt->as_int64()));
        if (token < draft_.draftResetToken) {
            return;
        }
    }

    std::string sourceText = draft_.sourceText;
    if (const auto* st = payload.if_contains("sourceText"); st && st->is_string()) {
        sourceText = std::string(st->as_string());
    }
    if (IsBlankUtf8(sourceText)) {
        return;
    }

    std::string sourceLang = draft_.sourceLang;
    if (const auto* sl = payload.if_contains("sourceLang"); sl && sl->is_string()) {
        sourceLang = std::string(sl->as_string());
    }
    sourceLang = NormalizeSourceLanguage(sourceLang);

    std::string targetLang = settings_.selection.targetLanguage;
    if (const auto* tl = payload.if_contains("targetLang"); tl && tl->is_string()) {
        targetLang = std::string(tl->as_string());
    }
    targetLang = NormalizeTargetLanguage(targetLang);

    bool splitRetranslate = false;
    if (const auto* sr = payload.if_contains("splitRetranslate"); sr && sr->is_bool()) {
        splitRetranslate = sr->as_bool();
    }

    // A04: atomically commit submitted draft BEFORE registering/emitting task snapshot.
    const std::string safeDraft = TruncateUtf8Safe(sourceText, kMaxDraftBytes);
    const std::int64_t maxCursor = CountUtf16CodeUnits(safeDraft);
    draft_.sourceText = safeDraft;
    draft_.sourceLang = sourceLang;
    draft_.targetLang = targetLang;
    if (const auto* cs = payload.if_contains("cursorStart"); cs && cs->is_int64()) {
        draft_.cursorStart = std::clamp<std::int64_t>(cs->as_int64(), 0, maxCursor);
    } else {
        draft_.cursorStart = std::clamp<std::int64_t>(draft_.cursorStart, 0, maxCursor);
    }
    if (const auto* ce = payload.if_contains("cursorEnd"); ce && ce->is_int64()) {
        draft_.cursorEnd = std::clamp<std::int64_t>(ce->as_int64(), 0, maxCursor);
    } else {
        draft_.cursorEnd = std::clamp<std::int64_t>(draft_.cursorEnd, 0, maxCursor);
    }
    if (const auto* dr = payload.if_contains("draftRevision"); dr && dr->is_int64()) {
        const auto incomingRev =
            static_cast<std::uint64_t>(std::max<std::int64_t>(0, dr->as_int64()));
        if (incomingRev > draft_.draftRevision) {
            draft_.draftRevision = incomingRev;
        }
    }

    // A03: allocate host-authoritative unique task ID (never collides across WebView recreations).
    const std::string hostTaskId = "main-" + std::to_string(++nextTaskSeq_);
    const std::uint64_t taskContentGen = contentGeneration_;

    translationView_ = TranslationUiView{};
    translationView_.requestId = hostTaskId;
    translationView_.contentGeneration = taskContentGen;
    translationView_.status = "running";
    translationView_.sourceText = sourceText;
    translationView_.sourceLang = sourceLang;
    translationView_.targetLang = targetLang;
    ++revision_;
    SendSnapshot(hostTaskId);

    std::vector<st::domain::TranslatedChunkRecord> priorChunks;
    if (splitRetranslate && !lastChunks_.empty() && sourceText == lastChunksSource_) {
        priorChunks = lastChunks_;
    }

    if (callbacks_.onTranslationSubmit) {
        callbacks_.onTranslationSubmit(hostTaskId, taskContentGen, sourceText, sourceLang,
                                       targetLang, splitRetranslate, std::move(priorChunks));
    }
}

void UiBridge::OnTranslationQueued(const std::string& requestId, std::uint64_t contentGen,
                                   const std::string& sourceText) {
    if (contentGen != contentGeneration_ || requestId != translationView_.requestId) {
        return;
    }
    translationView_.status = "running";
    translationView_.sourceText = sourceText;
    translationView_.confirmedText.clear();
    translationView_.finishReason.clear();
    translationView_.elapsedMs = 0.0;
    translationView_.errorCode.clear();
    translationView_.errorMessage.clear();
    translationView_.retryable = false;
    translationView_.fromCache = false;
    ++revision_;
    SendSnapshot(requestId);
}

void UiBridge::OnTranslationDelta(const std::string& requestId, std::uint64_t contentGen,
                                  const std::string& delta) {
    if (contentGen != contentGeneration_ || requestId != translationView_.requestId) {
        return;
    }
    translationView_.confirmedText.append(delta);
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["requestId"] = requestId;
    payload["contentGeneration"] = contentGen;
    payload["delta"] = delta;
    payload["chunk"] = delta;
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "translation.delta",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::OnTranslationDone(const std::string& requestId, std::uint64_t contentGen,
                                 const std::string& text, const std::string& finishReason,
                                 double elapsedMs, bool fromCache,
                                 std::vector<st::domain::TranslatedChunkRecord> chunks) {
    if (contentGen != contentGeneration_ || requestId != translationView_.requestId) {
        return;
    }
    const bool cached = fromCache || (finishReason == "cache_hit");
    translationView_.status = (finishReason == "cancelled") ? "cancelled" : "done";
    translationView_.confirmedText = text;
    translationView_.finishReason = finishReason;
    translationView_.elapsedMs = elapsedMs;
    translationView_.errorCode.clear();
    translationView_.errorMessage.clear();
    translationView_.retryable = false;
    translationView_.fromCache = cached;
    translationView_.truncatedChunkIndices.clear();
    translationView_.totalChunks = chunks.size();
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        if (chunks[i].finishReason == "length" || chunks[i].finishReason == "interrupted") {
            translationView_.truncatedChunkIndices.push_back(static_cast<int>(i));
        }
    }
    if (!chunks.empty()) {
        lastChunksSource_ = translationView_.sourceText;
        lastChunks_ = std::move(chunks);
    } else if (finishReason == "stop") {
        lastChunksSource_.clear();
        lastChunks_.clear();
    }
    ++revision_;
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["requestId"] = requestId;
    payload["contentGeneration"] = contentGen;
    payload["text"] = text;
    payload["finishReason"] = finishReason;
    payload["elapsedMs"] = elapsedMs;
    payload["fromCache"] = cached;
    json::array truncIdxArr;
    for (int idx : translationView_.truncatedChunkIndices) {
        truncIdxArr.emplace_back(idx);
    }
    payload["truncatedChunkIndices"] = std::move(truncIdxArr);
    payload["totalChunks"] = static_cast<std::uint64_t>(translationView_.totalChunks);
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "translation.done",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::OnTranslationFailed(const std::string& requestId, std::uint64_t contentGen,
                                   const std::string& code, const std::string& message,
                                   bool retryable) {
    if (contentGen != contentGeneration_ || requestId != translationView_.requestId) {
        return;
    }
    const bool isCancelled = (code == "cancelled");
    translationView_.status = isCancelled ? "cancelled" : "error";
    translationView_.finishReason = isCancelled ? "cancelled" : "error";
    translationView_.errorCode = code;
    translationView_.errorMessage = isCancelled ? std::string{} : message;
    translationView_.retryable = retryable && !isCancelled;
    ++revision_;
    if (!callbacks_.sendJsonToWeb) {
        return;
    }
    json::object payload;
    payload["requestId"] = requestId;
    payload["contentGeneration"] = contentGen;
    payload["code"] = code;
    payload["message"] = message;
    payload["retryable"] = translationView_.retryable;
    const std::string msg = SerializeEnvelope(1, uiGeneration_, requestId, "translation.failed",
                                              revision_, std::move(payload));
    callbacks_.sendJsonToWeb(msg);
}

void UiBridge::HandleSessionFlush(const json::object& payload) {
    if (const auto* rt = payload.if_contains("draftResetToken"); rt && rt->is_int64()) {
        const auto token = static_cast<std::uint64_t>(std::max<std::int64_t>(0, rt->as_int64()));
        if (token < draft_.draftResetToken) {
            return;
        }
    }
    if (const auto* dr = payload.if_contains("draftRevision"); dr && dr->is_int64()) {
        const auto incomingRev =
            static_cast<std::uint64_t>(std::max<std::int64_t>(0, dr->as_int64()));
        if (incomingRev < draft_.draftRevision) {
            return;
        }
        draft_.draftRevision = incomingRev;
    }

    if (const auto* v = payload.if_contains("sourceLang"); v && v->is_string()) {
        draft_.sourceLang = NormalizeSourceLanguage(std::string_view(v->as_string()));
    }
    if (const auto* v = payload.if_contains("targetLang"); v && v->is_string()) {
        draft_.targetLang = NormalizeTargetLanguage(std::string_view(v->as_string()));
    }
    if (const auto* v = payload.if_contains("sourceText"); v && v->is_string()) {
        draft_.sourceText = TruncateUtf8Safe(std::string_view(v->as_string()), kMaxDraftBytes);
    }
    const std::int64_t maxCursor = CountUtf16CodeUnits(draft_.sourceText);
    if (const auto* v = payload.if_contains("cursorStart"); v && v->is_int64()) {
        draft_.cursorStart = std::clamp<std::int64_t>(v->as_int64(), 0, maxCursor);
    } else {
        draft_.cursorStart = std::clamp<std::int64_t>(draft_.cursorStart, 0, maxCursor);
    }
    if (const auto* v = payload.if_contains("cursorEnd"); v && v->is_int64()) {
        draft_.cursorEnd = std::clamp<std::int64_t>(v->as_int64(), 0, maxCursor);
    } else {
        draft_.cursorEnd = std::clamp<std::int64_t>(draft_.cursorEnd, 0, maxCursor);
    }
}

void UiBridge::HandleSettingsPatch(const std::string& requestId,
                                   const json::object& msgObj,
                                   const json::object& payload) {
    const auto* baseSettingsRevVal = msgObj.if_contains("baseSettingsRevision");
    const auto* baseRevVal = msgObj.if_contains("baseRevision");
    if (!baseSettingsRevVal && (!baseRevVal || !baseRevVal->is_int64())) {
        SendOperationFailed(requestId, "invalid_request",
                            "settings.patch requires baseRevision or baseSettingsRevision");
        return;
    }

    const bool usingSettingsRev = (baseSettingsRevVal && baseSettingsRevVal->is_int64());
    const auto baseRev = static_cast<std::uint64_t>(
        usingSettingsRev ? baseSettingsRevVal->as_int64() : baseRevVal->as_int64());
    const auto currentRev = usingSettingsRev ? settingsRevision_ : revision_;

    // If outdated, merge non-conflicting sections; reject only if the same section changed concurrently.
    if (baseRev != currentRev) {
        if (!usingSettingsRev && baseRev < settingsRevision_) {
            // Fall through to per-section check using baseRev.
        }
        bool sectionConflict = false;
        for (const auto& kv : payload) {
            const std::string sec(kv.key());
            auto it = sectionRevisions_.find(sec);
            if (it != sectionRevisions_.end() && it->second > baseRev) {
                sectionConflict = true;
                break;
            }
        }
        if (sectionConflict) {
            SendOperationFailed(requestId, "settings_conflict",
                                "该设置项刚刚已被更新，已同步最新状态，请重试。");
            SendSnapshot(requestId);
            return;
        }
    }

    const st::domain::Settings prevSettings = settings_;
    st::domain::Settings next = settings_;
    bool modelChanged = false;
    bool startupChanged = false;
    bool hotkeyChanged = false;
    bool requestedStartupEnabled = next.startup.enabled;
    std::vector<std::string> touchedSections;

    if (const auto* w = payload.if_contains("window"); w && w->is_object()) {
        const auto& wo = w->as_object();
        if (const auto* v = wo.if_contains("closeAction"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "tray") next.window.closeAction = st::domain::CloseAction::Tray;
            else if (s == "exit") next.window.closeAction = st::domain::CloseAction::Exit;
        }
        if (const auto* v = wo.if_contains("reduceMotion"); v && v->is_bool()) {
            next.window.reduceMotion = v->as_bool();
        }
        if (const auto* v = wo.if_contains("theme"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "system") next.window.theme = st::domain::ThemeMode::System;
            else if (s == "light") next.window.theme = st::domain::ThemeMode::Light;
            else if (s == "dark") next.window.theme = st::domain::ThemeMode::Dark;
        }
        if (const auto* v = wo.if_contains("accent"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "brand") next.window.accent = st::domain::AccentMode::Brand;
            else if (s == "system") next.window.accent = st::domain::AccentMode::System;
        }
        if (const auto* v = wo.if_contains("material"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "auto") next.window.material = st::domain::MaterialMode::Auto;
            else if (s == "solid") next.window.material = st::domain::MaterialMode::Solid;
        }
    }

    if (const auto* st = payload.if_contains("startup"); st && st->is_object()) {
        if (const auto* v = st->as_object().if_contains("enabled"); v && v->is_bool()) {
            startupChanged = (v->as_bool() != next.startup.enabled);
            requestedStartupEnabled = v->as_bool();
        }
    }

    if (const auto* m = payload.if_contains("model"); m && m->is_object()) {
        const auto& mo = m->as_object();
        if (const auto* v = mo.if_contains("locationMode"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "applicationDirectory") {
                next.model.locationMode = st::domain::LocationMode::ApplicationDirectory;
                modelChanged = true;
            } else if (s == "customDirectory") {
                next.model.locationMode = st::domain::LocationMode::CustomDirectory;
                modelChanged = true;
            }
        }
        if (const auto* v = mo.if_contains("customDirectory"); v && v->is_string()) {
            next.model.customDirectory = std::string(v->as_string());
            modelChanged = true;
        }
        if (const auto* v = mo.if_contains("fileName"); v && v->is_string()) {
            const std::string leaf(v->as_string());
            if (!st::domain::is_safe_leaf_filename(leaf)) {
                SendOperationFailed(requestId, "model_invalid",
                                    "Model fileName must be a safe leaf filename.");
                return;
            }
            next.model.fileName = leaf;
            modelChanged = true;
        }
        if (const auto* v = mo.if_contains("loadDelayMilliseconds"); v && v->is_int64()) {
            next.model.loadDelayMilliseconds = static_cast<int>(v->as_int64());
        }
        if (const auto* v = mo.if_contains("idleUnloadSeconds"); v && v->is_int64()) {
            next.model.idleUnloadSeconds = static_cast<int>(v->as_int64());
        }
        if (const auto* v = mo.if_contains("startupTimeoutSeconds"); v && v->is_int64()) {
            next.model.startupTimeoutSeconds = static_cast<int>(v->as_int64());
        }
        if (const auto* v = mo.if_contains("deviceMode"); v && v->is_string()) {
            const auto s = v->as_string();
            if (s == "automatic") next.model.deviceMode = st::domain::DeviceMode::Automatic;
            else if (s == "gpu") next.model.deviceMode = st::domain::DeviceMode::Gpu;
            else if (s == "cpu") next.model.deviceMode = st::domain::DeviceMode::Cpu;
        }
    }

    if (const auto* sc = payload.if_contains("screenshot"); sc && sc->is_object()) {
        const auto& sco = sc->as_object();
        const auto oldMods = next.screenshot.hotkeyModifiers;
        const auto oldVk = next.screenshot.hotkeyVirtualKey;
        if (const auto* mods = sco.if_contains("hotkeyModifiers"); mods && mods->is_array()) {
            next.screenshot.hotkeyModifiers.clear();
            for (const auto& item : mods->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    next.screenshot.hotkeyModifiers.emplace_back(item.as_string());
                }
            }
        }
        if (const auto* vk = sco.if_contains("hotkeyVirtualKey"); vk && vk->is_string()) {
            next.screenshot.hotkeyVirtualKey = std::string(vk->as_string());
        }
        if (next.screenshot.hotkeyModifiers != oldMods ||
            next.screenshot.hotkeyVirtualKey != oldVk) {
            hotkeyChanged = true;
        }
        if (const auto* idle = sco.if_contains("ocrIdleSeconds"); idle && idle->is_int64()) {
            next.screenshot.ocrIdleSeconds = static_cast<int>(idle->as_int64());
        }
        if (const auto* pre = sco.if_contains("preloadDuringRecognition"); pre && pre->is_bool()) {
            next.screenshot.preloadDuringRecognition = pre->as_bool();
        }
    }

    if (const auto* sel = payload.if_contains("selection"); sel && sel->is_object()) {
        const auto& so = sel->as_object();
        if (const auto* v = so.if_contains("dragToTranslate"); v && v->is_bool()) {
            next.selection.dragToTranslate = v->as_bool();
        }
        if (const auto* v = so.if_contains("hoverToTranslate"); v && v->is_bool()) {
            next.selection.hoverToTranslate = v->as_bool();
        }
        if (const auto* v = so.if_contains("targetLanguage"); v && v->is_string()) {
            next.selection.targetLanguage = std::string(v->as_string());
        }
        if (const auto* v = so.if_contains("selectionDebounceMilliseconds"); v && v->is_int64()) {
            next.selection.selectionDebounceMilliseconds = static_cast<int>(v->as_int64());
        }
        if (const auto* v = so.if_contains("hoverDelayMilliseconds"); v && v->is_int64()) {
            next.selection.hoverDelayMilliseconds = static_cast<int>(v->as_int64());
        }
        if (const auto* arr = so.if_contains("excludedApplications"); arr && arr->is_array()) {
            next.selection.excludedApplications.clear();
            for (const auto& item : arr->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    next.selection.excludedApplications.emplace_back(item.as_string());
                }
            }
        }
    }

    if (const auto* api = payload.if_contains("localApi"); api && api->is_object()) {
        const auto& ao = api->as_object();
        if (const auto* v = ao.if_contains("enabled"); v && v->is_bool()) {
            next.localApi.enabled = v->as_bool();
        }
        if (const auto* v = ao.if_contains("port"); v && v->is_int64()) {
            next.localApi.port = static_cast<std::uint16_t>(
                std::clamp<std::int64_t>(v->as_int64(), 1024, 65535));
        }
        if (const auto* v = ao.if_contains("maxQueuedApiRequests"); v && v->is_int64()) {
            next.localApi.maxQueuedApiRequests = static_cast<int>(v->as_int64());
        }
        if (const auto* v = ao.if_contains("requestsPerSecond"); v && v->is_int64()) {
            next.localApi.requestsPerSecond = static_cast<int>(v->as_int64());
        }
        if (const auto* v = ao.if_contains("burstRequests"); v && v->is_int64()) {
            next.localApi.burstRequests = static_cast<int>(v->as_int64());
        }
        if (const auto* origins = ao.if_contains("allowedOrigins"); origins && origins->is_array()) {
            next.localApi.allowedOrigins.clear();
            for (const auto& item : origins->as_array()) {
                if (item.is_string() && !item.as_string().empty()) {
                    next.localApi.allowedOrigins.emplace_back(item.as_string());
                }
            }
        }
    }

    st::domain::sanitize_settings(next);

    // 1. Validate hotkey syntax before touching any OS state.
    if (hotkeyChanged && !next.screenshot.hotkeyVirtualKey.empty()) {
        if (!ValidateHotkeySyntax(next.screenshot.hotkeyModifiers,
                                  next.screenshot.hotkeyVirtualKey)) {
            hotkeyStatus_.requestedHotkey = FormatHotkeyDisplay(
                next.screenshot.hotkeyModifiers, next.screenshot.hotkeyVirtualKey);
            hotkeyStatus_.lastError = "不支持该按键，请使用修饰键 + 字母、数字或 F1–F12";
            SendOperationFailed(requestId, "hotkey_invalid", hotkeyStatus_.lastError);
            SendSnapshot(requestId);
            return;
        }
    }

    // 2. Apply startup registration before persisting.
    bool startupApplied = false;
    if (startupChanged && callbacks_.onSetStartupEnabled) {
        auto regResult = callbacks_.onSetStartupEnabled(requestedStartupEnabled);
        if (!regResult.has_value()) {
            SendOperationFailed(requestId, "startup_registration_failed",
                                regResult.error().safeMessage);
            SendSnapshot(requestId);
            return;
        }
        next.startup.enabled = regResult.value().enabled;
        startupApplied = true;
    }

    // 3. Apply screenshot hotkey BEFORE saving settings; abort cleanly on conflict.
    bool hotkeyApplied = false;
    const HotkeyStatusUiView prevHotkeyStatus = hotkeyStatus_;
    if (hotkeyChanged && callbacks_.onApplyHotkey) {
        const auto hkRes = callbacks_.onApplyHotkey(next.screenshot.hotkeyModifiers,
                                                    next.screenshot.hotkeyVirtualKey);
        if (!hkRes.has_value()) {
            if (startupApplied && callbacks_.onSetStartupEnabled) {
                (void)callbacks_.onSetStartupEnabled(prevSettings.startup.enabled);
            }
            hotkeyStatus_.requestedHotkey = FormatHotkeyDisplay(
                next.screenshot.hotkeyModifiers, next.screenshot.hotkeyVirtualKey);
            hotkeyStatus_.lastError = hkRes.error().safeMessage;
            SendOperationFailed(requestId, "hotkey_conflict", hkRes.error().safeMessage);
            SendSnapshot(requestId);
            return;
        }
        hotkeyStatus_.effectiveHotkey = hkRes.value();
        hotkeyStatus_.registered = !next.screenshot.hotkeyVirtualKey.empty();
        hotkeyStatus_.requestedHotkey = FormatHotkeyDisplay(
            next.screenshot.hotkeyModifiers, next.screenshot.hotkeyVirtualKey);
        hotkeyStatus_.lastError.clear();
        hotkeyApplied = true;
    }

    // 4. Persist settings; roll back OS side effects on save failure.
    const auto saveOutcome = settingsStore_.save(next);
    if (!saveOutcome.has_value()) {
        if (startupApplied && callbacks_.onSetStartupEnabled) {
            (void)callbacks_.onSetStartupEnabled(prevSettings.startup.enabled);
        }
        if (hotkeyApplied && callbacks_.onApplyHotkey) {
            (void)callbacks_.onApplyHotkey(prevSettings.screenshot.hotkeyModifiers,
                                           prevSettings.screenshot.hotkeyVirtualKey);
            hotkeyStatus_ = prevHotkeyStatus;
        }
        diagnostics_.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Error, "settings",
            saveOutcome.error().code, saveOutcome.error().safeMessage});
        st::domain::log_error("settings", "save_failed", saveOutcome.error().safeMessage,
                              std::string(st::domain::to_string(saveOutcome.error().code)));
        SendOperationFailed(requestId, "settings_save_failed", "设置未保存，已保留原设置。");
        SendSnapshot(requestId);
        return;
    }

    {
        std::string sections;
        for (const auto& kv : payload) {
            const std::string key(kv.key());
            touchedSections.push_back(key);
            if (!sections.empty()) sections += ',';
            sections += key;
        }
        st::domain::log_audit("settings", "settings_patched",
                              "Applied settings patch sections=[" + sections + "]");
    }

    settings_ = std::move(next);
    ++settingsRevision_;
    for (const auto& sec : touchedSections) {
        sectionRevisions_[sec] = settingsRevision_;
    }
    if (modelChanged && callbacks_.onRescanModels) {
        modelView_ = callbacks_.onRescanModels(settings_.model);
    }

    ++revision_;
    if (callbacks_.onSettingsApplied) {
        callbacks_.onSettingsApplied(settings_);
    }

    SendSnapshot(requestId);
}

void UiBridge::ApplyPickedModelFolder(const std::string& folderUtf8) {
    if (folderUtf8.empty()) {
        return;
    }

    st::domain::ModelSettings probe = settings_.model;
    probe.locationMode = st::domain::LocationMode::CustomDirectory;
    probe.customDirectory = folderUtf8;
    st::domain::Settings tmp;
    tmp.model = probe;
    st::domain::sanitize_settings(tmp);
    probe = tmp.model;

    if (callbacks_.onRescanModels) {
        const ModelUiView scanned = callbacks_.onRescanModels(probe);
        const bool preferredMissing =
            !probe.fileName.empty() &&
            std::none_of(scanned.catalog.begin(), scanned.catalog.end(),
                         [&](const st::domain::ModelFileInfo& item) {
                             return item.fileName == probe.fileName;
                         });
        if (preferredMissing) {
            // Do NOT overwrite active settings_.model immediately; show preview for user confirmation.
            PendingFolderPreview preview;
            preview.directory = folderUtf8;
            preview.candidates = scanned.catalog;
            preview.preferredMissing = true;
            modelView_.pendingFolderPreview = std::move(preview);
            ++revision_;
            SendSnapshot("pick-folder");
            return;
        }
        modelView_ = scanned;
        modelView_.pendingFolderPreview.reset();
    }

    settings_.model = probe;
    const auto saveOutcome = settingsStore_.save(settings_);
    if (!saveOutcome.has_value()) {
        diagnostics_.push(st::domain::DiagnosticEntry{
            0, st::domain::DiagnosticLevel::Error, "settings",
            saveOutcome.error().code, saveOutcome.error().safeMessage});
        st::domain::log_error("settings", "pick_folder_save_failed", saveOutcome.error().safeMessage,
                              std::string(st::domain::to_string(saveOutcome.error().code)));
        SendOperationFailed("pick-folder", "settings_save_failed",
                            "设置未保存，已保留原设置。");
        SendSnapshot("pick-folder");
        return;
    }

    ++settingsRevision_;
    sectionRevisions_["model"] = settingsRevision_;
    ++revision_;
    if (callbacks_.onSettingsApplied) {
        callbacks_.onSettingsApplied(settings_);
    }
    SendSnapshot("pick-folder");
}

}  // namespace st::adapters::ui_bridge
