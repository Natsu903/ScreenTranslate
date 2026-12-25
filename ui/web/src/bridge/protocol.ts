export const PROTOCOL_VERSION = 1 as const;
export const MAX_TEXT_BYTES = 256 * 1024;

export type UiRoute = 'translator' | 'settings' | 'diagnostics';
export type SettingsSectionId =
  | 'general'
  | 'capture'
  | 'model'
  | 'localApi'
  | 'appearance'
  | 'diagnostics';

export type ModelLifecycleState =
  | 'unloaded'
  | 'loading'
  | 'ready'
  | 'translating'
  | 'stopping'
  | 'paused'
  | 'error';

export type CloseAction = 'tray' | 'exit';
export type ThemeMode = 'system' | 'light' | 'dark';
export type AccentMode = 'brand' | 'system';
export type MaterialMode = 'auto' | 'solid';
export type ModelLocationMode = 'applicationDirectory' | 'customDirectory';
export type DeviceMode = 'automatic' | 'gpu' | 'cpu';

export interface SettingsSnapshot {
  schemaVersion: 3;
  window: {
    closeAction: CloseAction;
    reduceMotion: boolean;
    theme: ThemeMode;
    accent: AccentMode;
    material: MaterialMode;
  };
  startup: {
    enabled: boolean;
  };
  model: {
    locationMode: ModelLocationMode;
    customDirectory: string;
    fileName: string;
    loadDelayMilliseconds: number;
    idleUnloadSeconds: number;
    startupTimeoutSeconds: number;
    deviceMode: DeviceMode;
  };
  screenshot: {
    hotkeyModifiers: string[];
    hotkeyVirtualKey: string;
    ocrIdleSeconds: number;
    preloadDuringRecognition: boolean;
  };
  selection: {
    dragToTranslate: boolean;
    hoverToTranslate: boolean;
    selectionDebounceMilliseconds: number;
    hoverDelayMilliseconds: number;
    targetLanguage: string;
    excludedApplications: string[];
  };
  localApi: {
    enabled: boolean;
    bindAddress: string;
    port: number;
    maxQueuedApiRequests: number;
    requestsPerSecond: number;
    burstRequests: number;
    allowedOrigins: string[];
  };
}

export type ModelVerificationLevel =
  | 'header_valid'
  | 'manifest_verified'
  | 'runtime_loaded'
  | 'invalid';

export interface ModelCatalogItem {
  id: string;
  fileName: string;
  displayName: string;
  sizeBytes: number;
  valid: boolean;
  verificationLevel?: ModelVerificationLevel;
}

export interface PendingFolderPreview {
  directory: string;
  candidates: ModelCatalogItem[];
  preferredMissing: boolean;
}

export interface ModelSnapshot {
  state: ModelLifecycleState;
  activeModelId: string;
  fileName: string;
  resolvedDirectory: string;
  resolvedPath: string;
  catalog: ModelCatalogItem[];
  idleRemainingSeconds: number | null;
  loadElapsedMs: number | null;
  keepLoaded: boolean;
  pauseAutoLoad?: boolean;
  unloadAfterCurrent: boolean;
  hasPreviousValidModel?: boolean;
  queuedCount?: number;
  activeCount?: number;
  hasPendingSwitch?: boolean;
  pendingSwitchFileName?: string | null;
  cpuFallbackActive?: boolean;
  loadStage?: string | null;
  snapshotTimeMs?: number;
  pendingFolderPreview?: PendingFolderPreview | null;
  errorCode: string | null;
  errorMessage: string | null;
}

export interface HotkeyStatusSnapshot {
  effectiveHotkey: string;
  registered: boolean;
  requestedHotkey: string;
  lastError: string | null;
}

export interface SettingsWarningSnapshot {
  fallbackReason: string;
  backupPath: string | null;
  message: string;
}

export type LocalApiState = 'disabled' | 'starting' | 'listening' | 'failed';

export interface TranslationTaskSnapshot {
  requestId: string | null;
  contentGeneration?: number;
  status: 'idle' | 'running' | 'done' | 'cancelled' | 'error';
  sourceText: string;
  sourceLang?: string;
  targetLang?: string;
  confirmedText: string;
  pendingChunk: string;
  finishReason: 'stop' | 'length' | 'interrupted' | 'cancelled' | 'error' | 'cache_hit' | null;
  elapsedMs: number | null;
  errorCode?: string | null;
  errorMessage: string | null;
  retryable?: boolean;
  fromCache?: boolean;
  lowConfidenceOcr?: boolean;
  truncatedChunkIndices?: number[];
  totalChunks?: number;
}

export interface DraftSnapshot {
  sourceLang: string;
  targetLang: string;
  sourceText: string;
  cursorStart: number;
  cursorEnd: number;
  draftRevision?: number;
  draftResetToken?: number;
}

export type LogLevel = 'debug' | 'info' | 'warn' | 'error' | 'fatal' | 'audit';

export interface DiagnosticLogEntry {
  timestampEpochMs: number;
  isoTimestamp: string;
  level: LogLevel;
  category: string;
  event: string;
  errorCode?: string | null;
  message: string;
}

export interface LogCacheStats {
  totalFiles: number;
  totalBytes: number;
  debugCount: number;
  infoCount: number;
  warnCount: number;
  errorCount: number;
  fatalCount: number;
  auditCount: number;
  lastCleanedFiles: number;
  lastCleanedBytes: number;
}

export type OcrHealthStatus =
  | 'assets_missing'
  | 'unverified'
  | 'assets_ready'
  | 'last_ok'
  | 'start_failed';

export interface DiagnosticsSnapshot {
  appVersion: string;
  buildCommit?: string;
  buildDirty?: boolean;
  buildTimestampUtc?: string;
  webBuildId?: string;
  engineVersion: string;
  ocrAvailable: boolean;
  ocrStatus?: OcrHealthStatus;
  ocrLastError?: string | null;
  ocrLastErrorAtIso?: string | null;
  ocrLastSuccessAtIso?: string | null;
  ocrSelfTestRunning?: boolean;
  apiListening: boolean;
  apiState?: LocalApiState;
  apiPort: number;
  maskedApiKey?: string;
  apiError?: string | null;
  recentLogs: string[];
  logDirectory?: string;
  logEntries?: DiagnosticLogEntry[];
  logStats?: LogCacheStats;
}

export interface AppStateSnapshot {
  revision: number;
  settingsRevision?: number;
  uiGeneration: number;
  route: UiRoute;
  settingsSection?: SettingsSectionId;
  systemAccentHex: string | null;
  systemReduceMotion: boolean;
  highContrast?: boolean;
  hotkeyStatus?: HotkeyStatusSnapshot;
  settingsWarning?: SettingsWarningSnapshot | null;
  startupStatus?: {
    registered: boolean;
    stalePath: boolean;
    targetPath: string;
  };
  settings: SettingsSnapshot;
  model: ModelSnapshot;
  translation: TranslationTaskSnapshot;
  draft: DraftSnapshot;
  diagnostics: DiagnosticsSnapshot;
}

export const OUTGOING_MESSAGE_TYPES = [
  'ui.hello',
  'ui.ready',
  'session.flush',
  'session.clear',
  'translation.submit',
  'translation.cancel',
  'model.load',
  'model.unload',
  'model.openDirectory',
  'model.rescan',
  'model.validate',
  'model.restoreDefault',
  'model.restorePrevious',
  'model.cancelSwitch',
  'model.confirmFolder',
  'model.cancelFolderPreview',
  'settings.patch',
  'dialog.pickFolder',
  'clipboard.write',
  'shell.openExternal',
  'api.copyKey',
  'api.rotateKey',
  'screenshot.capture',
  'startup.repair',
  'diagnostics.openLogDir',
  'diagnostics.cleanupLogs',
  'diagnostics.refreshLogs',
  'diagnostics.runOcrSelfTest',
] as const;

export type OutgoingMessageType = (typeof OUTGOING_MESSAGE_TYPES)[number];

export interface OutgoingMessage<T = Record<string, unknown>> {
  protocolVersion: typeof PROTOCOL_VERSION;
  uiGeneration: number;
  requestId: string;
  type: OutgoingMessageType;
  baseRevision?: number;
  baseSettingsRevision?: number;
  payload: T;
}

export const INCOMING_MESSAGE_TYPES = [
  'state.snapshot',
  'state.delta',
  'ui.navigate',
  'ui.disposing',
  'translation.delta',
  'translation.done',
  'translation.failed',
  'operation.failed',
  'clipboard.result',
  'api.rotateKeyResult',
  'model.validateResult',
] as const;

export type IncomingMessageType = (typeof INCOMING_MESSAGE_TYPES)[number];

export interface IncomingEnvelope {
  protocolVersion: number;
  uiGeneration: number;
  requestId?: string;
  type: IncomingMessageType;
  revision?: number;
  payload: Record<string, unknown>;
}

const INCOMING_TYPES: ReadonlySet<string> = new Set<string>(INCOMING_MESSAGE_TYPES);

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

export function parseIncomingMessage(raw: unknown): IncomingEnvelope | null {
  let obj: unknown = raw;
  if (typeof raw === 'string') {
    try {
      obj = JSON.parse(raw) as unknown;
    } catch {
      return null;
    }
  }
  if (!isRecord(obj)) return null;
  if (obj.protocolVersion !== PROTOCOL_VERSION) return null;
  if (typeof obj.uiGeneration !== 'number' || !Number.isFinite(obj.uiGeneration)) return null;
  if (typeof obj.type !== 'string' || !INCOMING_TYPES.has(obj.type)) return null;
  if (obj.payload !== undefined && !isRecord(obj.payload)) return null;

  return {
    protocolVersion: obj.protocolVersion,
    uiGeneration: obj.uiGeneration,
    requestId: typeof obj.requestId === 'string' ? obj.requestId : undefined,
    type: obj.type as IncomingMessageType,
    revision: typeof obj.revision === 'number' ? obj.revision : undefined,
    payload: isRecord(obj.payload) ? obj.payload : {},
  };
}

export function getUtf8ByteLength(text: string): number {
  return new TextEncoder().encode(text).length;
}

export const SUPPORTED_LANGUAGES: readonly string[] = [
  '自动检测',
  '简体中文',
  '繁体中文',
  '英语',
  '日语',
  '韩语',
  '法语',
  '德语',
  '西班牙语',
  '俄语',
];

export const TARGET_LANGUAGES: readonly string[] = SUPPORTED_LANGUAGES.filter(
  (lang) => lang !== '自动检测',
);

export function normalizeSourceLanguage(lang: string | undefined | null): string {
  if (!lang || lang === 'auto' || lang === '自动检测') {
    return '自动检测';
  }
  return lang;
}

export function normalizeTargetLanguage(lang: string | undefined | null): string {
  if (!lang || lang === 'auto' || lang === '自动检测') {
    return '简体中文';
  }
  return lang;
}
