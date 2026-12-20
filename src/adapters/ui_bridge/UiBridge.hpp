#pragma once

#include "domain/contracts.hpp"
#include "domain/diagnostics.hpp"
#include "domain/model.hpp"
#include "domain/settings.hpp"
#include "domain/translation.hpp"

#include <boost/json.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace st::adapters::ui_bridge {

/// Truncates UTF-8 text to at most maxBytes without splitting a multi-byte sequence.
[[nodiscard]] std::string TruncateUtf8Safe(std::string_view input, std::size_t maxBytes);

/// Counts UTF-16 code units corresponding to a UTF-8 string (matching JS textarea selection offsets).
[[nodiscard]] std::int64_t CountUtf16CodeUnits(std::string_view utf8);

/// Normalizes source language labels ("" / "auto" -> "自动检测").
[[nodiscard]] std::string NormalizeSourceLanguage(std::string_view lang);

/// Normalizes target language labels ("" / "auto" / "自动检测" -> "简体中文").
[[nodiscard]] std::string NormalizeTargetLanguage(std::string_view lang);

struct CardTransferPayload {
    std::string requestId;
    std::string sourceUtf8;
    std::string translatedUtf8;
    std::string sourceLang{"自动检测"};
    std::string targetLang{"简体中文"};
    std::string status{"idle"};  // idle | running | done | cancelled | error
    std::string finishReason;    // stop | length | cancelled | error | cache_hit | ""
    bool lowConfidenceOcr{false};
    bool truncated{false};
};

struct DraftState {
    std::string sourceLang{"自动检测"};
    std::string targetLang{"简体中文"};
    std::string sourceText;
    std::int64_t cursorStart{0};
    std::int64_t cursorEnd{0};
    std::uint64_t draftRevision{0};
    std::uint64_t draftResetToken{0};
};

struct PendingFolderPreview {
    std::string directory;
    std::vector<st::domain::ModelFileInfo> candidates;
    bool preferredMissing{false};
};

struct ModelUiView {
    std::string state{"unloaded"};  // unloaded | loading | ready | translating | paused | error
    std::string activeModelId;
    std::string fileName;
    std::string resolvedDirectory;
    std::string resolvedPath;
    std::vector<st::domain::ModelFileInfo> catalog;
    std::optional<int> idleRemainingSeconds;
    std::optional<std::int64_t> loadElapsedMs;
    bool keepLoaded{false};
    bool pauseAutoLoad{false};
    bool unloadAfterCurrent{false};
    bool hasPreviousValidModel{false};
    std::size_t queuedCount{0};
    std::size_t activeCount{0};
    bool hasPendingSwitch{false};
    std::string pendingSwitchFileName;
    bool cpuFallbackActive{false};
    std::string loadStage;
    std::int64_t snapshotTimeMs{0};
    std::optional<PendingFolderPreview> pendingFolderPreview;
    std::string errorCode;
    std::string errorMessage;
};

struct HotkeyStatusUiView {
    std::string effectiveHotkey;
    bool registered{false};
    std::string requestedHotkey;
    std::string lastError;
};

struct SettingsWarningUiView {
    std::string fallbackReason;
    std::string backupPath;
    std::string message;
};

struct TranslationUiView {
    std::string requestId;
    std::uint64_t contentGeneration{1};
    std::string status{"idle"};  // idle | running | done | cancelled | error
    std::string sourceText;
    std::string sourceLang{"自动检测"};
    std::string targetLang{"简体中文"};
    std::string confirmedText;
    std::string finishReason;
    double elapsedMs{0.0};
    std::string errorCode;
    std::string errorMessage;
    bool retryable{false};
    bool fromCache{false};
    bool lowConfidenceOcr{false};
    std::vector<int> truncatedChunkIndices;
    std::size_t totalChunks{0};
};

struct LocalApiUiView {
    bool listening{false};
    std::string apiState{"disabled"};  // disabled | starting | listening | failed
    std::uint16_t port{17863};
    std::string maskedApiKey;
    std::string apiError;
};

struct OcrHealthView {
    bool ocrAvailable{false};
    std::string ocrStatus{"unverified"};  // assets_missing | unverified | assets_ready | last_ok | start_failed
    std::string ocrLastError;
    std::string ocrLastErrorAtIso;
    std::string ocrLastSuccessAtIso;
    bool ocrSelfTestRunning{false};
};

struct BuildMetadataView {
    std::string buildCommit{"unknown"};
    bool buildDirty{false};
    std::string buildTimestampUtc;
    std::string webBuildId{"unknown"};
};

struct UiBridgeCallbacks {
    std::function<bool(const std::string& jsonUtf8)> sendJsonToWeb;
    std::function<void(std::uint64_t uiGeneration)> onUiReady;
    std::function<void(std::uint64_t uiGeneration)> onSessionFlushed;
    std::function<void(const std::string& reason)> onSessionCleared;
    std::function<void(const st::domain::Settings& newSettings)> onSettingsApplied;
    std::function<st::domain::Outcome<st::domain::StartupRegistrationState>(bool enabled)>
        onSetStartupEnabled;
    std::function<st::domain::Outcome<std::string>(const std::vector<std::string>& modifiers,
                                                   const std::string& virtualKey)>
        onApplyHotkey;
    std::function<ModelUiView(const st::domain::ModelSettings& modelSettings)> onRescanModels;
    std::function<void(const std::string& requestId)> onPickFolderRequested;
    std::function<st::domain::Outcome<void>(const std::string& text)> onClipboardWrite;
    std::function<void(const std::string& url)> onOpenExternal;
    std::function<void(const std::string& requestId, const std::string& fileName)> onModelLoad;
    std::function<void(const std::string& requestId, bool forceCancel)> onModelUnload;
    std::function<void(bool keepLoaded)> onSetKeepLoaded;
    std::function<void(bool paused)> onSetPauseAutoLoad;
    std::function<void(const std::string& hostTaskId, std::uint64_t contentGeneration,
                       const std::string& sourceText, const std::string& sourceLanguage,
                       const std::string& targetLanguage, bool splitRetranslate,
                       std::vector<st::domain::TranslatedChunkRecord> priorChunks)>
        onTranslationSubmit;
    std::function<void(const std::string& requestId)> onTranslationCancel;
    std::function<void()> onCaptureScreenshot;
    std::function<void(const std::string& requestId)> onModelOpenDirectory;
    std::function<void(const std::string& requestId, const std::string& fileName,
                       const std::string& directory)>
        onModelValidate;
    std::function<void(const std::string& requestId)> onModelRestoreDefault;
    std::function<void(const std::string& requestId)> onModelRestorePrevious;
    std::function<void(const std::string& requestId)> onModelCancelSwitch;
    std::function<st::domain::Outcome<st::domain::StartupRegistrationState>()> onStartupRepair;
    std::function<st::domain::Outcome<void>()> onApiCopyKey;
    std::function<st::domain::Outcome<std::string>()> onApiRotateKey;
    std::function<void()> onOpenLogDirectory;
    std::function<void(const std::string& requestId)> onCleanupLogs;
    std::function<void(const std::string& requestId)> onRunOcrSelfTest;
};

/// Handles WebMessage protocol v1 validation, state.snapshot / state.delta sync,
/// baseRevision conflict resolution, settings.patch, and in-memory draft preservation.
class UiBridge {
public:
    static constexpr std::size_t kMaxMessageBytes = 1024 * 1024;
    static constexpr std::size_t kMaxDraftBytes = 256 * 1024;

    UiBridge(st::domain::ISettingsStore& settingsStore,
             st::domain::DiagnosticsRingBuffer& diagnostics,
             UiBridgeCallbacks callbacks);

    void SetSettings(const st::domain::Settings& settings);
    const st::domain::Settings& settings() const noexcept { return settings_; }

    void SetModelView(ModelUiView modelView);
    const ModelUiView& modelView() const noexcept { return modelView_; }

    void SetLocalApiView(LocalApiUiView apiView);
    void SetHotkeyStatus(HotkeyStatusUiView status);
    const HotkeyStatusUiView& hotkeyStatus() const noexcept { return hotkeyStatus_; }
    void SetSettingsWarning(std::optional<SettingsWarningUiView> warning);

    void SetUiGeneration(std::uint64_t generation) noexcept { uiGeneration_ = generation; }
    std::uint64_t uiGeneration() const noexcept { return uiGeneration_; }
    std::uint64_t revision() const noexcept { return revision_; }
    std::uint64_t settingsRevision() const noexcept { return settingsRevision_; }
    std::uint64_t contentGeneration() const noexcept { return contentGeneration_; }
    const DraftState& draft() const noexcept { return draft_; }
    const TranslationUiView& translationView() const noexcept { return translationView_; }

    void SetRoute(std::string route, std::string section = "");
    void SetSystemFlags(std::string accentHex, bool reduceMotion, bool highContrast = false);
    void SetOcrAvailable(bool available);
    void SetOcrHealth(OcrHealthView health);
    const OcrHealthView& ocrHealth() const noexcept { return ocrHealth_; }
    void SetBuildMetadata(BuildMetadataView meta);
    const BuildMetadataView& buildMetadata() const noexcept { return buildMetadata_; }
    void SetStartupStatus(const st::domain::StartupRegistrationState& status);

    /// Unified session clear: cancels active main-window task, increments contentGeneration and
    /// draftResetToken, clears draft and translation view, and notifies host to clear cache.
    void ClearSession(const std::string& reason = "user-clear", bool notifyHost = true);

    /// Clears the in-memory translation draft and session (forwards to ClearSession).
    void ClearDraft();

    /// Loads rich card transfer state into the main window draft and translation view.
    void LoadCardTransfer(const CardTransferPayload& payload);

    /// Loads source and translated text into the main window draft (legacy wrapper).
    void LoadTextInMainWindow(const std::string& sourceUtf8, const std::string& translatedUtf8);

    /// Processes a raw UTF-8 JSON message received from WebView2.
    void HandleIncomingJson(std::uint64_t sourceUiGeneration, const std::string& jsonUtf8);

    /// Pushes a full state.snapshot to the frontend.
    void SendSnapshot(const std::string& requestId = "host-sync");

    /// Pushes a lightweight state.delta containing only the model view (C02).
    void SendModelDelta(const std::string& requestId = "model-delta");

    /// Pushes a lightweight state.delta containing only local API status fields (C02).
    void SendLocalApiDelta(const std::string& requestId = "api-delta");

    /// Pushes a lightweight state.delta containing diagnostics status (optionally with logs).
    void SendDiagnosticsDelta(const std::string& requestId = "diag-delta", bool includeLogs = false);

    /// Pushes a navigation command (e.g. from tray "模型目录与设置…") to the frontend.
    void SendNavigate(const std::string& route, const std::string& section = "");

    /// Pushes an operation.failed message to the frontend.
    void SendOperationFailed(const std::string& requestId, const std::string& code,
                             const std::string& message);

    /// Pushes a clipboard.result acknowledgment to the frontend.
    void SendClipboardResult(const std::string& requestId, bool ok,
                             const std::string& errorCode = "",
                             const std::string& errorMessage = "");

    /// Pushes an api.rotateKeyResult acknowledgment to the frontend.
    void SendApiRotateKeyResult(const std::string& requestId, bool ok,
                                const std::string& maskedApiKey = "",
                                const std::string& errorMessage = "");

    /// Pushes a model.validateResult acknowledgment to the frontend.
    void SendModelValidateResult(const std::string& requestId, const std::string& fileName,
                                 bool ok, const std::string& verificationLevel,
                                 const std::string& errorCode = "",
                                 const std::string& errorMessage = "");

    /// Updates custom directory after native IFileOpenDialog completes.
    void ApplyPickedModelFolder(const std::string& folderUtf8);

    /// Updates in-memory translation state and pushes streaming delta / done / failed to WebView2.
    /// Events whose requestId or contentGeneration do not match the active task are silently dropped.
    void OnTranslationQueued(const std::string& requestId, std::uint64_t contentGen,
                             const std::string& sourceText);
    void OnTranslationDelta(const std::string& requestId, std::uint64_t contentGen,
                            const std::string& delta);
    void OnTranslationDone(const std::string& requestId, std::uint64_t contentGen,
                           const std::string& text, const std::string& finishReason,
                           double elapsedMs, bool fromCache = false,
                           std::vector<st::domain::TranslatedChunkRecord> chunks = {});
    void OnTranslationFailed(const std::string& requestId, std::uint64_t contentGen,
                             const std::string& code, const std::string& message,
                             bool retryable = false);

private:
    boost::json::object BuildModelJson() const;
    boost::json::object BuildDiagnosticsJson(bool includeLogs,
                                             bool omitLogsWhenExcluded = false) const;
    boost::json::object BuildSnapshotPayload() const;
    void HandleSettingsPatch(const std::string& requestId,
                             const boost::json::object& msgObj,
                             const boost::json::object& payload);
    void HandleSessionFlush(const boost::json::object& payload);
    void HandleTranslationSubmit(const boost::json::object& payload);
    void ResetTranslationViewLocked();

    st::domain::ISettingsStore& settingsStore_;
    st::domain::DiagnosticsRingBuffer& diagnostics_;
    UiBridgeCallbacks callbacks_;

    st::domain::Settings settings_;
    ModelUiView modelView_;
    LocalApiUiView apiView_;
    HotkeyStatusUiView hotkeyStatus_;
    std::optional<SettingsWarningUiView> settingsWarning_;
    TranslationUiView translationView_;
    DraftState draft_;
    std::string route_{"translator"};
    std::string settingsSection_;
    std::string systemAccentHex_;
    bool systemReduceMotion_{false};
    bool highContrast_{false};
    bool ocrAvailable_{false};
    OcrHealthView ocrHealth_;
    BuildMetadataView buildMetadata_;
    st::domain::StartupRegistrationState startupStatus_;

    std::uint64_t uiGeneration_{0};
    std::uint64_t revision_{1};
    std::uint64_t settingsRevision_{1};
    std::map<std::string, std::uint64_t> sectionRevisions_;
    std::uint64_t contentGeneration_{1};
    std::uint64_t nextTaskSeq_{0};
    std::string lastChunksSource_;
    std::vector<st::domain::TranslatedChunkRecord> lastChunks_;
};

}  // namespace st::adapters::ui_bridge
