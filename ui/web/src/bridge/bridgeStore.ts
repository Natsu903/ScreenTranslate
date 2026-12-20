import { useSyncExternalStore } from 'react';
import { MockBridge } from './mockBridge';
import {
  type AppStateSnapshot,
  type DraftSnapshot,
  type IncomingEnvelope,
  type OutgoingMessage,
  type OutgoingMessageType,
  PROTOCOL_VERSION,
  type SettingsSectionId,
  type UiRoute,
  getUtf8ByteLength,
  MAX_TEXT_BYTES,
  normalizeSourceLanguage,
  normalizeTargetLanguage,
} from './protocol';

declare global {
  interface Window {
    chrome?: {
      webview?: {
        postMessage: (message: unknown) => void;
        addEventListener: (type: 'message', listener: (event: MessageEvent<unknown>) => void) => void;
        removeEventListener: (
          type: 'message',
          listener: (event: MessageEvent<unknown>) => void,
        ) => void;
      };
    };
  }
  const __USE_MOCK_BRIDGE__: boolean;
}

export interface ClipboardResultEvent {
  requestId: string;
  ok: boolean;
  errorCode: string | null;
  errorMessage: string | null;
}

export interface ModelValidateResultEvent {
  requestId: string;
  fileName: string;
  ok: boolean;
  verificationLevel: string;
  errorCode: string | null;
  errorMessage: string | null;
}

export interface ApiRotateKeyResultEvent {
  requestId: string;
  ok: boolean;
  maskedApiKey: string | null;
  errorMessage: string | null;
}

export interface UiStoreState {
  connected: boolean;
  hostMissing: boolean;
  handshakeTimedOut: boolean;
  snapshot: AppStateSnapshot | null;
  route: UiRoute;
  routeDirection: 'forward' | 'back';
  settingsSection: SettingsSectionId;
  draftError: string | null;
  lastOperationError: string | null;
  lastValidateResult: ModelValidateResultEvent | null;
  lastRotateKeyResult: ApiRotateKeyResultEvent | null;
  previousDraftBackup: DraftSnapshot | null;
  scrollPositionByRoute: Record<UiRoute, number>;
}

const DEFAULT_SNAPSHOT: AppStateSnapshot = {
  revision: 0,
  uiGeneration: 0,
  route: 'translator',
  systemAccentHex: null,
  systemReduceMotion: false,
  highContrast: false,
  settings: {
    schemaVersion: 3,
    window: {
      closeAction: 'tray',
      reduceMotion: false,
      theme: 'system',
      accent: 'brand',
      material: 'auto',
    },
    startup: { enabled: false },
    model: {
      locationMode: 'applicationDirectory',
      customDirectory: '',
      fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
      loadDelayMilliseconds: 0,
      idleUnloadSeconds: 120,
      startupTimeoutSeconds: 30,
      deviceMode: 'automatic',
    },
    screenshot: {
      hotkeyModifiers: ['control', 'alt'],
      hotkeyVirtualKey: 'T',
      ocrIdleSeconds: 15,
      preloadDuringRecognition: true,
    },
    selection: {
      dragToTranslate: false,
      hoverToTranslate: false,
      selectionDebounceMilliseconds: 120,
      hoverDelayMilliseconds: 550,
      targetLanguage: '简体中文',
      excludedApplications: [],
    },
    localApi: {
      enabled: true,
      bindAddress: '127.0.0.1',
      port: 17863,
      maxQueuedApiRequests: 12,
      requestsPerSecond: 5,
      burstRequests: 8,
      allowedOrigins: [
        'chrome-extension://amkbmndfnliijdhojkpoglbnaaahippg',
        'chrome-extension://bpoadfkcbjbfhfodiogcnhhhpibjhbnh',
      ],
    },
  },
  model: {
    state: 'unloaded',
    activeModelId: '',
    fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
    resolvedDirectory: '',
    resolvedPath: '',
    catalog: [],
    idleRemainingSeconds: null,
    loadElapsedMs: null,
    keepLoaded: false,
    unloadAfterCurrent: false,
    errorCode: null,
    errorMessage: null,
  },
  translation: {
    requestId: null,
    contentGeneration: 1,
    status: 'idle',
    sourceText: '',
    sourceLang: '自动检测',
    targetLang: '简体中文',
    confirmedText: '',
    pendingChunk: '',
    finishReason: null,
    elapsedMs: null,
    errorCode: null,
    errorMessage: null,
    retryable: false,
    fromCache: false,
    lowConfidenceOcr: false,
  },
  draft: {
    sourceLang: '自动检测',
    targetLang: '简体中文',
    sourceText: '',
    cursorStart: 0,
    cursorEnd: 0,
    draftRevision: 0,
    draftResetToken: 0,
  },
  diagnostics: {
    appVersion: '0.1.0',
    buildCommit: 'unknown',
    buildDirty: false,
    webBuildId: 'unknown',
    engineVersion: 'llama.cpp',
    ocrAvailable: true,
    ocrStatus: 'assets_ready',
    ocrLastError: null,
    ocrLastErrorAtIso: null,
    ocrLastSuccessAtIso: null,
    ocrSelfTestRunning: false,
    apiListening: false,
    apiPort: 17863,
    maskedApiKey: '',
    apiError: null,
    recentLogs: [],
  },
};

export class BridgeStore {
  private state: UiStoreState = {
    connected: false,
    hostMissing: false,
    handshakeTimedOut: false,
    snapshot: null,
    route: 'translator',
    routeDirection: 'forward',
    settingsSection: 'general',
    draftError: null,
    lastOperationError: null,
    lastValidateResult: null,
    lastRotateKeyResult: null,
    previousDraftBackup: null,
    scrollPositionByRoute: {
      translator: 0,
      settings: 0,
      diagnostics: 0,
    },
  };

  private listeners = new Set<() => void>();
  private reqCounter = 0;
  private uiGeneration = 0;
  private localDraftRevision = 0;
  private ackedDraftResetToken = 0;
  private awaitingHostTaskId = false;
  private draftSyncTimer: number | null = null;
  private handshakeTimer: number | null = null;
  private pendingClipboardCallbacks = new Map<string, (ev: ClipboardResultEvent) => void>();
  private mockBridge: MockBridge | null = null;
  private initialized = false;
  private readySent = false;

  subscribe = (listener: () => void): (() => void) => {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  };

  getSnapshot = (): UiStoreState => this.state;

  getLocalDraftRevision = (): number => this.localDraftRevision;

  init(options?: { allowMock?: boolean }): void {
    if (this.initialized) return;
    this.initialized = true;

    const webview = typeof window !== 'undefined' ? window.chrome?.webview : undefined;
    const allowMock =
      options?.allowMock !== undefined
        ? options.allowMock
        : typeof __USE_MOCK_BRIDGE__ !== 'undefined' && __USE_MOCK_BRIDGE__;

    if (webview) {
      webview.addEventListener('message', this.handleWebViewMessage);
      this.startHandshakeTimer();
      this.send('ui.hello', {});
    } else if (allowMock) {
      this.mockBridge = new MockBridge(this.handleEnvelope);
      this.send('ui.hello', {});
    } else {
      // B08: strictly no mock bridge in production builds when host webview is absent.
      this.state = {
        ...this.state,
        connected: false,
        hostMissing: true,
        handshakeTimedOut: false,
        snapshot: null,
      };
      this.emitChange();
      return;
    }

    if (typeof document !== 'undefined') {
      document.addEventListener('visibilitychange', this.handleVisibilityChange);
    }
  }

  private startHandshakeTimer(): void {
    this.clearHandshakeTimer();
    this.handshakeTimer = window.setTimeout(() => {
      this.handshakeTimer = null;
      if (!this.state.connected && !this.state.hostMissing) {
        this.state = {
          ...this.state,
          handshakeTimedOut: true,
        };
        this.emitChange();
      }
    }, 3000);
  }

  private clearHandshakeTimer(): void {
    if (this.handshakeTimer !== null) {
      window.clearTimeout(this.handshakeTimer);
      this.handshakeTimer = null;
    }
  }

  retryConnect(): void {
    const webview = typeof window !== 'undefined' ? window.chrome?.webview : undefined;
    if (!webview && !this.mockBridge) {
      this.state = {
        ...this.state,
        connected: false,
        hostMissing: true,
        handshakeTimedOut: false,
      };
      this.emitChange();
      return;
    }
    this.state = {
      ...this.state,
      handshakeTimedOut: false,
    };
    this.emitChange();
    if (webview) {
      this.startHandshakeTimer();
    }
    this.send('ui.hello', {});
  }

  markUiReady(): void {
    if (this.readySent) return;
    this.readySent = true;
    this.send('ui.ready', {});
  }

  private handleVisibilityChange = (): void => {
    if (document.visibilityState === 'hidden') {
      this.flushSession();
    }
  };

  private handleWebViewMessage = (event: MessageEvent<unknown>): void => {
    const raw = event.data;
    const envelope = this.parseRaw(raw);
    if (envelope) {
      this.handleEnvelope(envelope);
    }
  };

  private parseRaw(raw: unknown): IncomingEnvelope | null {
    if (typeof raw === 'object' && raw !== null && 'protocolVersion' in raw) {
      const rec = raw as Record<string, unknown>;
      if (rec.protocolVersion !== PROTOCOL_VERSION || typeof rec.type !== 'string') {
        return null;
      }
      return {
        protocolVersion: PROTOCOL_VERSION,
        uiGeneration: typeof rec.uiGeneration === 'number' ? rec.uiGeneration : this.uiGeneration,
        requestId: typeof rec.requestId === 'string' ? rec.requestId : undefined,
        type: rec.type as IncomingEnvelope['type'],
        revision: typeof rec.revision === 'number' ? rec.revision : undefined,
        payload:
          typeof rec.payload === 'object' && rec.payload !== null
            ? (rec.payload as Record<string, unknown>)
            : {},
      };
    }
    if (typeof raw === 'string') {
      try {
        return this.parseRaw(JSON.parse(raw) as unknown);
      } catch {
        return null;
      }
    }
    return null;
  }

  private handleEnvelope = (msg: IncomingEnvelope): void => {
    if (msg.uiGeneration < this.uiGeneration) {
      return;
    }

    switch (msg.type) {
      case 'state.snapshot': {
        this.clearHandshakeTimer();
        const rawSnap = msg.payload as unknown as AppStateSnapshot;
        const isInitialConnect = !this.state.connected;
        this.uiGeneration = rawSnap.uiGeneration ?? msg.uiGeneration;

        const incomingDraft: DraftSnapshot = {
          ...rawSnap.draft,
          sourceLang: normalizeSourceLanguage(rawSnap.draft?.sourceLang),
          targetLang: normalizeTargetLanguage(rawSnap.draft?.targetLang),
          draftRevision: rawSnap.draft?.draftRevision ?? 0,
          draftResetToken: rawSnap.draft?.draftResetToken ?? 0,
        };
        const currentDraft = this.state.snapshot?.draft ?? DEFAULT_SNAPSHOT.draft;
        let resolvedDraft: DraftSnapshot = incomingDraft;
        let nextBackup = this.state.previousDraftBackup;

        const incomingResetToken = incomingDraft.draftResetToken ?? 0;
        const incomingDraftRev = incomingDraft.draftRevision ?? 0;

        if (incomingResetToken > this.ackedDraftResetToken) {
          // Host performed a Clear/Lock/CardTransfer: accept host draft.
          // If this is a card transfer replacing a non-empty draft, offer one-click Undo (B05).
          if (
            msg.requestId === 'card-transfer' &&
            currentDraft.sourceText.trim().length > 0 &&
            incomingDraft.sourceText !== currentDraft.sourceText
          ) {
            nextBackup = { ...currentDraft };
          } else if (incomingDraft.sourceText.length === 0) {
            nextBackup = null;
          }
          this.ackedDraftResetToken = incomingResetToken;
          this.localDraftRevision = incomingDraftRev;
          resolvedDraft = incomingDraft;
        } else if (!isInitialConnect && this.localDraftRevision > incomingDraftRev) {
          // A04: keep newer local draft instead of letting a stale snapshot revert it.
          resolvedDraft = currentDraft;
        } else {
          this.localDraftRevision = incomingDraftRev;
        }

        const currentTr = this.state.snapshot?.translation ?? DEFAULT_SNAPSHOT.translation;
        const incomingTr = rawSnap.translation ?? DEFAULT_SNAPSHOT.translation;
        let resolvedTr = {
          ...incomingTr,
          contentGeneration: incomingTr.contentGeneration ?? currentTr.contentGeneration ?? 1,
          sourceLang: normalizeSourceLanguage(incomingTr.sourceLang ?? resolvedDraft.sourceLang),
          targetLang: normalizeTargetLanguage(incomingTr.targetLang ?? resolvedDraft.targetLang),
          errorCode: incomingTr.errorCode ?? null,
          errorMessage: incomingTr.errorMessage ?? null,
          retryable: Boolean(incomingTr.retryable),
          fromCache: Boolean(incomingTr.fromCache),
          lowConfidenceOcr: Boolean(incomingTr.lowConfidenceOcr),
          truncatedChunkIndices: Array.isArray(incomingTr.truncatedChunkIndices)
            ? incomingTr.truncatedChunkIndices
            : [],
          totalChunks: typeof incomingTr.totalChunks === 'number' ? incomingTr.totalChunks : 0,
        };

        if (incomingTr.requestId && incomingTr.status === 'running') {
          this.awaitingHostTaskId = false;
        }

        // B15: preserve visible error/cancelled state across unrelated background snapshots
        // when the snapshot carries the exact same task and doesn't clear it.
        if (
          !isInitialConnect &&
          currentTr &&
          (currentTr.status === 'error' || currentTr.status === 'cancelled') &&
          incomingTr.requestId === currentTr.requestId &&
          (incomingTr.contentGeneration ?? 1) === (currentTr.contentGeneration ?? 1) &&
          incomingTr.status === 'idle'
        ) {
          resolvedTr = {
            ...currentTr,
            contentGeneration: currentTr.contentGeneration ?? 1,
            sourceLang: normalizeSourceLanguage(currentTr.sourceLang ?? resolvedDraft.sourceLang),
            targetLang: normalizeTargetLanguage(currentTr.targetLang ?? resolvedDraft.targetLang),
            errorCode: currentTr.errorCode ?? null,
            errorMessage: currentTr.errorMessage ?? null,
            retryable: Boolean(currentTr.retryable),
            fromCache: Boolean(currentTr.fromCache),
            lowConfidenceOcr: Boolean(currentTr.lowConfidenceOcr),
            truncatedChunkIndices: currentTr.truncatedChunkIndices ?? [],
            totalChunks: currentTr.totalChunks ?? 0,
          };
        }

        const prevDiag = this.state.snapshot?.diagnostics;
        const incomingDiag = rawSnap.diagnostics;
        const keepExistingLogs =
          !isInitialConnect &&
          prevDiag &&
          this.state.route === 'diagnostics' &&
          (!incomingDiag.logEntries || incomingDiag.logEntries.length === 0) &&
          (!incomingDiag.recentLogs || incomingDiag.recentLogs.length === 0) &&
          ((prevDiag.logEntries?.length ?? 0) > 0 || (prevDiag.recentLogs?.length ?? 0) > 0);
        const resolvedDiag = keepExistingLogs
          ? {
              ...incomingDiag,
              logEntries: prevDiag.logEntries,
              recentLogs: prevDiag.recentLogs,
            }
          : incomingDiag;

        const resolvedModel = {
          ...rawSnap.model,
          snapshotTimeMs:
            typeof rawSnap.model?.snapshotTimeMs === 'number' && rawSnap.model.snapshotTimeMs > 0
              ? rawSnap.model.snapshotTimeMs
              : Date.now(),
        };

        const snap: AppStateSnapshot = {
          ...rawSnap,
          model: resolvedModel,
          draft: resolvedDraft,
          translation: resolvedTr,
          diagnostics: resolvedDiag,
        };

        this.state = {
          ...this.state,
          connected: true,
          hostMissing: false,
          handshakeTimedOut: false,
          snapshot: snap,
          draftError:
            getUtf8ByteLength(resolvedDraft.sourceText) > MAX_TEXT_BYTES
              ? this.state.draftError
              : null,
          previousDraftBackup: nextBackup,
          route: isInitialConnect ? (snap.route ?? this.state.route) : this.state.route,
          settingsSection:
            isInitialConnect && snap.settingsSection
              ? snap.settingsSection
              : this.state.settingsSection,
          // B15: never wipe lastOperationError unconditionally on background state.snapshot.
          lastOperationError: this.state.lastOperationError,
        };
        this.emitChange();
        break;
      }
      case 'state.delta': {
        if (!this.state.snapshot) break;
        const delta = msg.payload as Partial<AppStateSnapshot>;
        const prevSnap = this.state.snapshot;
        const mergedModel = delta.model
          ? {
              ...delta.model,
              snapshotTimeMs:
                typeof delta.model.snapshotTimeMs === 'number' && delta.model.snapshotTimeMs > 0
                  ? delta.model.snapshotTimeMs
                  : Date.now(),
            }
          : prevSnap.model;
        const mergedDiag = delta.diagnostics
          ? {
              ...prevSnap.diagnostics,
              ...delta.diagnostics,
              logEntries:
                delta.diagnostics.logEntries !== undefined
                  ? delta.diagnostics.logEntries
                  : prevSnap.diagnostics.logEntries,
              recentLogs:
                delta.diagnostics.recentLogs !== undefined
                  ? delta.diagnostics.recentLogs
                  : prevSnap.diagnostics.recentLogs,
            }
          : prevSnap.diagnostics;
        const nextSnap: AppStateSnapshot = {
          ...prevSnap,
          ...delta,
          model: mergedModel,
          diagnostics: mergedDiag,
          revision: msg.revision ?? prevSnap.revision + 1,
        };
        this.state = {
          ...this.state,
          snapshot: nextSnap,
        };
        this.emitChange();
        break;
      }
      case 'ui.navigate': {
        const nextRoute = msg.payload.route as UiRoute | undefined;
        const section = msg.payload.section as SettingsSectionId | undefined;
        if (nextRoute) {
          this.navigate(nextRoute, section);
        }
        break;
      }
      case 'ui.disposing':
      case 'session.flush' as IncomingEnvelope['type']: {
        this.flushSession();
        break;
      }
      case 'translation.delta': {
        if (!this.state.snapshot) break;
        const prev = this.state.snapshot.translation;
        const eventReqId =
          typeof msg.payload.requestId === 'string' ? msg.payload.requestId : msg.requestId;
        const eventGen =
          typeof msg.payload.contentGeneration === 'number'
            ? msg.payload.contentGeneration
            : prev.contentGeneration;
        if (
          prev.contentGeneration !== undefined &&
          eventGen !== undefined &&
          eventGen !== prev.contentGeneration
        ) {
          break;
        }
        if (prev.requestId && eventReqId && eventReqId !== prev.requestId && !this.awaitingHostTaskId) {
          break;
        }
        this.awaitingHostTaskId = false;
        const chunk =
          typeof msg.payload.delta === 'string'
            ? msg.payload.delta
            : typeof msg.payload.chunk === 'string'
              ? msg.payload.chunk
              : '';
        const elapsedMs =
          typeof msg.payload.elapsedMs === 'number' ? msg.payload.elapsedMs : null;
        this.state = {
          ...this.state,
          snapshot: {
            ...this.state.snapshot,
            translation: {
              ...prev,
              requestId: eventReqId ?? prev.requestId,
              status: 'running',
              confirmedText: prev.confirmedText + prev.pendingChunk,
              pendingChunk: chunk,
              elapsedMs: elapsedMs ?? prev.elapsedMs,
            },
          },
        };
        this.emitChange();
        break;
      }
      case 'translation.done': {
        if (!this.state.snapshot) break;
        const prev = this.state.snapshot.translation;
        const eventReqId =
          typeof msg.payload.requestId === 'string' ? msg.payload.requestId : msg.requestId;
        const eventGen =
          typeof msg.payload.contentGeneration === 'number'
            ? msg.payload.contentGeneration
            : prev.contentGeneration;
        if (
          prev.contentGeneration !== undefined &&
          eventGen !== undefined &&
          eventGen !== prev.contentGeneration
        ) {
          break;
        }
        if (prev.requestId && eventReqId && eventReqId !== prev.requestId && !this.awaitingHostTaskId) {
          break;
        }
        this.awaitingHostTaskId = false;
        const finishReason =
          (msg.payload.finishReason as AppStateSnapshot['translation']['finishReason']) ?? 'stop';
        const fromCache =
          Boolean(msg.payload.fromCache) || finishReason === 'cache_hit';
        const elapsedMs =
          typeof msg.payload.elapsedMs === 'number' ? msg.payload.elapsedMs : prev.elapsedMs;
        const finalText =
          typeof msg.payload.text === 'string' && msg.payload.text.length > 0
            ? msg.payload.text
            : prev.confirmedText + prev.pendingChunk;
        const truncatedChunkIndices = Array.isArray(msg.payload.truncatedChunkIndices)
          ? (msg.payload.truncatedChunkIndices as number[])
          : [];
        const totalChunks =
          typeof msg.payload.totalChunks === 'number' ? msg.payload.totalChunks : 0;
        this.state = {
          ...this.state,
          snapshot: {
            ...this.state.snapshot,
            translation: {
              ...prev,
              requestId: eventReqId ?? prev.requestId,
              status: finishReason === 'cancelled' ? 'cancelled' : 'done',
              confirmedText: finalText,
              pendingChunk: '',
              finishReason,
              fromCache,
              errorCode: null,
              errorMessage: null,
              retryable: false,
              elapsedMs,
              truncatedChunkIndices,
              totalChunks,
            },
          },
        };
        this.emitChange();
        break;
      }
      case 'translation.failed': {
        if (!this.state.snapshot) break;
        const prev = this.state.snapshot.translation;
        const eventReqId =
          typeof msg.payload.requestId === 'string' ? msg.payload.requestId : msg.requestId;
        const eventGen =
          typeof msg.payload.contentGeneration === 'number'
            ? msg.payload.contentGeneration
            : prev.contentGeneration;
        if (
          prev.contentGeneration !== undefined &&
          eventGen !== undefined &&
          eventGen !== prev.contentGeneration
        ) {
          break;
        }
        if (prev.requestId && eventReqId && eventReqId !== prev.requestId && !this.awaitingHostTaskId) {
          break;
        }
        this.awaitingHostTaskId = false;
        const code = typeof msg.payload.code === 'string' ? msg.payload.code : 'unknown';
        const message =
          typeof msg.payload.message === 'string' ? msg.payload.message : '翻译失败，请重试。';
        const isCancelled = code === 'cancelled';
        const retryable = Boolean(msg.payload.retryable) && !isCancelled;
        this.state = {
          ...this.state,
          snapshot: {
            ...this.state.snapshot,
            translation: {
              ...prev,
              requestId: eventReqId ?? prev.requestId,
              status: isCancelled ? 'cancelled' : 'error',
              confirmedText: prev.confirmedText + prev.pendingChunk,
              pendingChunk: '',
              finishReason: isCancelled ? 'cancelled' : 'error',
              errorCode: code,
              errorMessage: isCancelled ? null : message,
              retryable,
            },
          },
        };
        this.emitChange();
        break;
      }
      case 'clipboard.result': {
        const reqId =
          typeof msg.payload.requestId === 'string'
            ? msg.payload.requestId
            : (msg.requestId ?? '');
        const ev: ClipboardResultEvent = {
          requestId: reqId,
          ok: Boolean(msg.payload.ok),
          errorCode: typeof msg.payload.errorCode === 'string' ? msg.payload.errorCode : null,
          errorMessage:
            typeof msg.payload.errorMessage === 'string' ? msg.payload.errorMessage : null,
        };
        const cb = this.pendingClipboardCallbacks.get(reqId);
        if (cb) {
          this.pendingClipboardCallbacks.delete(reqId);
          cb(ev);
        }
        if (!ev.ok) {
          this.state = {
            ...this.state,
            lastOperationError: ev.errorMessage ?? '剪贴板暂时不可用，原文已保留。',
          };
          this.emitChange();
        }
        break;
      }
      case 'model.validateResult': {
        const ev: ModelValidateResultEvent = {
          requestId: msg.requestId ?? '',
          fileName: typeof msg.payload.fileName === 'string' ? msg.payload.fileName : '',
          ok: Boolean(msg.payload.ok),
          verificationLevel:
            typeof msg.payload.verificationLevel === 'string'
              ? msg.payload.verificationLevel
              : 'invalid',
          errorCode: typeof msg.payload.errorCode === 'string' ? msg.payload.errorCode : null,
          errorMessage:
            typeof msg.payload.errorMessage === 'string' ? msg.payload.errorMessage : null,
        };
        this.state = {
          ...this.state,
          lastValidateResult: ev,
          lastOperationError: ev.ok ? this.state.lastOperationError : (ev.errorMessage ?? '模型校验未通过。'),
        };
        this.emitChange();
        break;
      }
      case 'api.rotateKeyResult': {
        const ev: ApiRotateKeyResultEvent = {
          requestId: msg.requestId ?? '',
          ok: Boolean(msg.payload.ok),
          maskedApiKey:
            typeof msg.payload.maskedApiKey === 'string' ? msg.payload.maskedApiKey : null,
          errorMessage:
            typeof msg.payload.errorMessage === 'string' ? msg.payload.errorMessage : null,
        };
        this.state = {
          ...this.state,
          lastRotateKeyResult: ev,
          lastOperationError: ev.ok ? this.state.lastOperationError : (ev.errorMessage ?? '密钥轮换失败。'),
        };
        this.emitChange();
        break;
      }
      case 'operation.failed': {
        const message =
          typeof msg.payload.message === 'string' ? msg.payload.message : '操作未能完成。';
        const reqId = msg.requestId;
        const prevTr = this.state.snapshot?.translation;
        if (
          this.state.snapshot &&
          prevTr &&
          reqId &&
          reqId === prevTr.requestId &&
          prevTr.status === 'running'
        ) {
          const code = typeof msg.payload.code === 'string' ? msg.payload.code : 'operation_failed';
          const isCancelled = code === 'cancelled';
          this.awaitingHostTaskId = false;
          this.state = {
            ...this.state,
            snapshot: {
              ...this.state.snapshot,
              translation: {
                ...prevTr,
                status: isCancelled ? 'cancelled' : 'error',
                pendingChunk: '',
                finishReason: isCancelled ? 'cancelled' : 'error',
                errorCode: code,
                errorMessage: isCancelled ? null : message,
              },
            },
          };
        } else {
          this.state = {
            ...this.state,
            lastOperationError: message,
          };
        }
        this.emitChange();
        break;
      }
    }
  };

  send(type: OutgoingMessageType, payload: Record<string, unknown>, customRequestId?: string): string {
    const requestId = customRequestId ?? `ui-${++this.reqCounter}`;
    const msg: OutgoingMessage = {
      protocolVersion: PROTOCOL_VERSION,
      uiGeneration: this.uiGeneration,
      requestId,
      type,
      baseRevision: this.state.snapshot?.revision,
      ...(type === 'settings.patch' && this.state.snapshot?.settingsRevision !== undefined
        ? { baseSettingsRevision: this.state.snapshot.settingsRevision }
        : {}),
      payload,
    };

    const webview = typeof window !== 'undefined' ? window.chrome?.webview : undefined;
    if (webview) {
      webview.postMessage(msg);
    } else if (this.mockBridge) {
      this.mockBridge.send(msg);
    }
    return requestId;
  }

  navigate(route: UiRoute, section?: SettingsSectionId): void {
    const direction = route === 'translator' ? 'back' : 'forward';
    this.state = {
      ...this.state,
      route,
      routeDirection: direction,
      settingsSection: section ?? this.state.settingsSection,
    };
    this.emitChange();
    if (route === 'diagnostics' && this.state.connected) {
      this.send('diagnostics.refreshLogs', {});
    }
  }

  setSettingsSection(section: SettingsSectionId): void {
    this.state = {
      ...this.state,
      settingsSection: section,
    };
    this.emitChange();
    if (section === 'diagnostics' && this.state.connected) {
      this.send('diagnostics.refreshLogs', {});
    }
  }

  updateDraft(
    patch: Partial<AppStateSnapshot['draft']>,
    immediate = false,
  ): void {
    if (!this.state.snapshot) return;
    this.localDraftRevision += 1;
    const nextDraft: DraftSnapshot = {
      ...this.state.snapshot.draft,
      ...patch,
      sourceLang: normalizeSourceLanguage(patch.sourceLang ?? this.state.snapshot.draft.sourceLang),
      targetLang: normalizeTargetLanguage(patch.targetLang ?? this.state.snapshot.draft.targetLang),
      draftRevision: this.localDraftRevision,
      draftResetToken: this.ackedDraftResetToken,
    };
    const bytes = getUtf8ByteLength(nextDraft.sourceText);
    const draftError =
      bytes > MAX_TEXT_BYTES
        ? `原文已超过 256 KiB 上限（当前 ${Math.round(bytes / 1024)} KiB），超出部分在隐藏窗口时无法恢复`
        : null;

    this.state = {
      ...this.state,
      draftError,
      snapshot: {
        ...this.state.snapshot,
        draft: nextDraft,
      },
    };
    this.emitChange();

    if (this.draftSyncTimer !== null) {
      window.clearTimeout(this.draftSyncTimer);
      this.draftSyncTimer = null;
    }
    if (immediate) {
      this.flushSession();
    } else {
      this.draftSyncTimer = window.setTimeout(() => {
        this.draftSyncTimer = null;
        this.flushSession();
      }, 150);
    }
  }

  flushSession(): void {
    if (!this.state.snapshot) return;
    if (this.draftSyncTimer !== null) {
      window.clearTimeout(this.draftSyncTimer);
      this.draftSyncTimer = null;
    }
    const { draft } = this.state.snapshot;
    this.send('session.flush', {
      sourceLang: normalizeSourceLanguage(draft.sourceLang),
      targetLang: normalizeTargetLanguage(draft.targetLang),
      sourceText: draft.sourceText,
      cursorStart: draft.cursorStart,
      cursorEnd: draft.cursorEnd,
      draftRevision: this.localDraftRevision,
      draftResetToken: this.ackedDraftResetToken,
    });
  }

  clearSession(): void {
    if (!this.state.snapshot) return;
    if (this.draftSyncTimer !== null) {
      window.clearTimeout(this.draftSyncTimer);
      this.draftSyncTimer = null;
    }
    const { draft, translation } = this.state.snapshot;
    this.ackedDraftResetToken += 1;
    this.localDraftRevision = 0;
    this.awaitingHostTaskId = false;
    this.state = {
      ...this.state,
      draftError: null,
      lastOperationError: null,
      previousDraftBackup: null,
      snapshot: {
        ...this.state.snapshot,
        draft: {
          sourceLang: normalizeSourceLanguage(draft.sourceLang),
          targetLang: normalizeTargetLanguage(draft.targetLang),
          sourceText: '',
          cursorStart: 0,
          cursorEnd: 0,
          draftRevision: 0,
          draftResetToken: this.ackedDraftResetToken,
        },
        translation: {
          requestId: null,
          contentGeneration: (translation.contentGeneration ?? 1) + 1,
          status: 'idle',
          sourceText: '',
          sourceLang: normalizeSourceLanguage(draft.sourceLang),
          targetLang: normalizeTargetLanguage(draft.targetLang),
          confirmedText: '',
          pendingChunk: '',
          finishReason: null,
          elapsedMs: null,
          errorCode: null,
          errorMessage: null,
          retryable: false,
          fromCache: false,
          lowConfidenceOcr: false,
        },
      },
    };
    this.emitChange();
    this.send('session.clear', {});
  }

  restorePreviousDraft(): void {
    const backup = this.state.previousDraftBackup;
    if (!backup || !this.state.snapshot) return;
    this.state = {
      ...this.state,
      previousDraftBackup: null,
    };
    this.updateDraft(
      {
        sourceLang: backup.sourceLang,
        targetLang: backup.targetLang,
        sourceText: backup.sourceText,
        cursorStart: backup.cursorStart,
        cursorEnd: backup.cursorEnd,
      },
      true,
    );
  }

  dismissPreviousDraftBackup(): void {
    if (!this.state.previousDraftBackup) return;
    this.state = { ...this.state, previousDraftBackup: null };
    this.emitChange();
  }

  submitTranslation(splitRetranslate = false): void {
    if (!this.state.snapshot) return;
    const { draft, translation } = this.state.snapshot;
    // A03: reject empty/oversized or duplicate submit while already running.
    if (!draft.sourceText.trim() || this.state.draftError || translation.status === 'running') {
      return;
    }
    // A04: cancel pending debounced flush before atomic submit.
    if (this.draftSyncTimer !== null) {
      window.clearTimeout(this.draftSyncTimer);
      this.draftSyncTimer = null;
    }
    const sourceLang = normalizeSourceLanguage(draft.sourceLang);
    const targetLang = normalizeTargetLanguage(draft.targetLang);
    this.awaitingHostTaskId = true;
    this.state = {
      ...this.state,
      lastOperationError: null,
      snapshot: {
        ...this.state.snapshot,
        translation: {
          ...translation,
          status: 'running',
          sourceText: draft.sourceText,
          sourceLang,
          targetLang,
          confirmedText: '',
          pendingChunk: '',
          finishReason: null,
          elapsedMs: 0,
          errorCode: null,
          errorMessage: null,
          retryable: false,
          fromCache: false,
          lowConfidenceOcr: false,
        },
      },
    };
    this.emitChange();
    this.send('translation.submit', {
      sourceLang,
      targetLang,
      sourceText: draft.sourceText,
      cursorStart: draft.cursorStart,
      cursorEnd: draft.cursorEnd,
      draftRevision: this.localDraftRevision,
      draftResetToken: this.ackedDraftResetToken,
      ...(splitRetranslate ? { splitRetranslate: true } : {}),
    });
  }

  cancelTranslation(): void {
    const reqId = this.state.snapshot?.translation.requestId;
    this.send('translation.cancel', reqId ? { requestId: reqId } : {});
  }

  clipboardWriteWithAck(text: string, onResult: (ev: ClipboardResultEvent) => void): string {
    const requestId = `ui-${++this.reqCounter}`;
    this.pendingClipboardCallbacks.set(requestId, onResult);
    return this.send('clipboard.write', { text }, requestId);
  }

  apiCopyKeyWithAck(onResult: (ev: ClipboardResultEvent) => void): string {
    const requestId = `ui-${++this.reqCounter}`;
    this.pendingClipboardCallbacks.set(requestId, onResult);
    return this.send('api.copyKey', {}, requestId);
  }

  patchSettings(patch: Record<string, unknown>): void {
    this.send('settings.patch', patch);
  }

  clearOperationError(): void {
    if (!this.state.lastOperationError) return;
    this.state = { ...this.state, lastOperationError: null };
    this.emitChange();
  }

  private emitChange(): void {
    for (const listener of this.listeners) {
      listener();
    }
  }
}

export const bridgeStore = new BridgeStore();

export function useBridgeState(): UiStoreState {
  return useSyncExternalStore(bridgeStore.subscribe, bridgeStore.getSnapshot, bridgeStore.getSnapshot);
}
