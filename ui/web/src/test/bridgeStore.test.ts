import { beforeEach, describe, expect, it, vi } from 'vitest';
import { BridgeStore } from '../bridge/bridgeStore';
import { PROTOCOL_VERSION, type AppStateSnapshot, type OutgoingMessage } from '../bridge/protocol';

function createSnapshot(overrides?: Partial<AppStateSnapshot>): AppStateSnapshot {
  return {
    revision: 1,
    uiGeneration: 1,
    route: 'translator',
    systemAccentHex: null,
    systemReduceMotion: false,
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
        allowedOrigins: [],
      },
    },
    model: {
      state: 'ready',
      activeModelId: 'm1',
      fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
      resolvedDirectory: 'C:\\models',
      resolvedPath: 'C:\\models\\Hy-MT3-1.8B-Q8_0.gguf',
      catalog: [{ id: 'm1', fileName: 'Hy-MT3-1.8B-Q8_0.gguf', displayName: 'm1', sizeBytes: 1, valid: true }],
      idleRemainingSeconds: 120,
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
      engineVersion: 'llama-server',
      ocrAvailable: true,
      apiListening: true,
      apiPort: 17863,
      recentLogs: [],
    },
    ...overrides,
  };
}

describe('BridgeStore stage 2 regression tests', () => {
  let posted: OutgoingMessage[];
  let listener: ((event: MessageEvent<unknown>) => void) | null;
  let store: BridgeStore;

  beforeEach(() => {
    posted = [];
    listener = null;
    Object.defineProperty(window, 'chrome', {
      configurable: true,
      value: {
        webview: {
          postMessage: (msg: OutgoingMessage) => posted.push(msg),
          addEventListener: (_: string, cb: (event: MessageEvent<unknown>) => void) => {
            listener = cb;
          },
          removeEventListener: vi.fn(),
        },
      },
    });
    store = new BridgeStore();
    store.init();
  });

  const emitHost = (type: string, payload: Record<string, unknown>, requestId = 'host-1', uiGeneration = 1) => {
    listener?.({
      data: {
        protocolVersion: PROTOCOL_VERSION,
        uiGeneration,
        requestId,
        type,
        revision: 1,
        payload,
      },
    } as MessageEvent<unknown>);
  };

  it('T05: keeps newer local draft against stale snapshot and sends atomic submit', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    store.updateDraft({ sourceText: 'old' }, true);
    store.updateDraft({ sourceText: 'new' });

    // Stale snapshot with old draftRevision=1 arrives before debounce fires
    emitHost(
      'state.snapshot',
      createSnapshot({
        draft: {
          sourceLang: 'auto',
          targetLang: '简体中文',
          sourceText: 'old',
          cursorStart: 0,
          cursorEnd: 0,
          draftRevision: 1,
          draftResetToken: 0,
        },
      }) as unknown as Record<string, unknown>,
    );

    expect(store.getSnapshot().snapshot?.draft.sourceText).toBe('new');
    expect(store.getSnapshot().snapshot?.draft.sourceLang).toBe('自动检测');

    store.submitTranslation();
    const submitMsg = posted.find((m) => m.type === 'translation.submit');
    expect(submitMsg).toBeDefined();
    expect(submitMsg?.payload.sourceText).toBe('new');
    expect(submitMsg?.payload.draftRevision).toBe(2);
  });

  it('T06: blocks duplicate submit while running and ignores stale task events', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    store.updateDraft({ sourceText: 'Hello' }, true);
    store.submitTranslation();
    store.submitTranslation();
    expect(posted.filter((m) => m.type === 'translation.submit')).toHaveLength(1);

    emitHost(
      'state.snapshot',
      createSnapshot({
        translation: {
          ...createSnapshot().translation,
          requestId: 'main-2',
          contentGeneration: 1,
          status: 'running',
          sourceText: 'Hello',
        },
      }) as unknown as Record<string, unknown>,
      'main-2',
    );

    // Stale event from main-1 must be ignored
    emitHost('translation.delta', { requestId: 'main-1', contentGeneration: 1, delta: 'STALE' }, 'main-1');
    emitHost(
      'translation.done',
      { requestId: 'main-1', contentGeneration: 1, text: 'STALE', finishReason: 'stop' },
      'main-1',
    );
    expect(store.getSnapshot().snapshot?.translation.status).toBe('running');
    expect(store.getSnapshot().snapshot?.translation.confirmedText).toBe('');
  });

  it('T07: surfaces cache hit badge flag on translation.done', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    store.updateDraft({ sourceText: 'Cached' }, true);
    store.submitTranslation();
    emitHost(
      'translation.done',
      {
        requestId: 'main-1',
        contentGeneration: 1,
        text: '已缓存译文',
        finishReason: 'cache_hit',
        fromCache: true,
        elapsedMs: 1,
      },
      'main-1',
    );
    const tr = store.getSnapshot().snapshot?.translation;
    expect(tr?.status).toBe('done');
    expect(tr?.fromCache).toBe(true);
    expect(tr?.confirmedText).toBe('已缓存译文');
  });

  it('T08: clearSession sends session.clear and ignores pre-clear late completion', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    store.updateDraft({ sourceText: 'Secret' }, true);
    store.submitTranslation();
    store.clearSession();

    expect(posted.some((m) => m.type === 'session.clear')).toBe(true);
    expect(store.getSnapshot().snapshot?.draft.sourceText).toBe('');
    expect(store.getSnapshot().snapshot?.translation.status).toBe('idle');

    // Late completion from contentGeneration 1 must be ignored after clear bumped it to 2
    emitHost(
      'translation.done',
      { requestId: 'main-1', contentGeneration: 1, text: 'Secret leak', finishReason: 'stop' },
      'main-1',
    );
    expect(store.getSnapshot().snapshot?.translation.confirmedText).toBe('');
  });

  it('B15: translation.failed unlocks submit and survives background snapshot', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    store.updateDraft({ sourceText: 'Retry me' }, true);
    store.submitTranslation();
    emitHost(
      'translation.failed',
      {
        requestId: 'main-1',
        contentGeneration: 1,
        code: 'timeout',
        message: '请求超时',
        retryable: true,
      },
      'main-1',
    );

    expect(store.getSnapshot().snapshot?.translation.status).toBe('error');
    expect(store.getSnapshot().snapshot?.translation.errorMessage).toBe('请求超时');

    // Unrelated background snapshot with idle state for same requestId/gen preserves error banner
    emitHost(
      'state.snapshot',
      createSnapshot({
        translation: {
          ...createSnapshot().translation,
          requestId: 'main-1',
          contentGeneration: 1,
          status: 'idle',
        },
      }) as unknown as Record<string, unknown>,
    );
    expect(store.getSnapshot().snapshot?.translation.status).toBe('error');
    expect(store.getSnapshot().snapshot?.translation.errorMessage).toBe('请求超时');

    // Retry immediately works
    store.submitTranslation();
    expect(posted.filter((m) => m.type === 'translation.submit')).toHaveLength(2);
  });

  it('T09: clipboardWriteWithAck invokes callback with ok/failure status', () => {
    emitHost('state.snapshot', createSnapshot() as unknown as Record<string, unknown>);
    let lastOk: boolean | null = null;
    let lastErr: string | null = null;
    const reqId = store.clipboardWriteWithAck('hello', (ev) => {
      lastOk = ev.ok;
      lastErr = ev.errorMessage;
    });
    emitHost('clipboard.result', {
      requestId: reqId,
      ok: false,
      errorCode: 'internal',
      errorMessage: '剪贴板暂时不可用，原文已保留。',
    }, reqId);
    expect(lastOk).toBe(false);
    expect(lastErr).toBe('剪贴板暂时不可用，原文已保留。');
  });

  it('T16: production guard sets hostMissing when webview absent and times out after 3s', () => {
    vi.useFakeTimers();
    try {
      // Case 1: no webview and allowMock=false -> hostMissing, zero fake snapshot
      Object.defineProperty(window, 'chrome', { configurable: true, value: undefined });
      const s1 = new BridgeStore();
      s1.init({ allowMock: false });
      expect(s1.getSnapshot().hostMissing).toBe(true);
      expect(s1.getSnapshot().snapshot).toBeNull();
      expect(s1.getSnapshot().connected).toBe(false);

      // Case 2: webview present, no snapshot -> handshakeTimedOut after 3000ms
      const post = vi.fn();
      Object.defineProperty(window, 'chrome', {
        configurable: true,
        value: {
          webview: {
            postMessage: post,
            addEventListener: vi.fn(),
            removeEventListener: vi.fn(),
          },
        },
      });
      const s2 = new BridgeStore();
      s2.init({ allowMock: false });
      expect(s2.getSnapshot().handshakeTimedOut).toBe(false);
      expect(s2.getSnapshot().snapshot).toBeNull();
      vi.advanceTimersByTime(3000);
      expect(s2.getSnapshot().handshakeTimedOut).toBe(true);
      s2.retryConnect();
      expect(s2.getSnapshot().handshakeTimedOut).toBe(false);
      expect(post).toHaveBeenCalledTimes(2);
    } finally {
      vi.useRealTimers();
    }
  });

  it('preserves loaded diagnostics logs across partial state.delta and anchors model.snapshotTimeMs', () => {
    const snap = createSnapshot({
      diagnostics: {
        appVersion: '0.1.0',
        engineVersion: 'llama-server',
        ocrAvailable: true,
        apiListening: true,
        apiPort: 17863,
        recentLogs: ['2026-12-20 [INFO] [app] startup'],
        logEntries: [
          {
            timestampEpochMs: 1000,
            isoTimestamp: '2026-12-20T00:00:01Z',
            level: 'info',
            category: 'app',
            event: 'startup',
            message: 'startup',
          },
        ],
      },
    });
    emitHost('state.snapshot', snap as unknown as Record<string, unknown>, 'snap-1');

    const initialTime = store.getSnapshot().snapshot?.model.snapshotTimeMs;
    expect(typeof initialTime).toBe('number');
    expect((initialTime ?? 0) > 0).toBe(true);

    // Partial diagnostics delta without logEntries/recentLogs must not wipe existing logs
    emitHost(
      'state.delta',
      {
        diagnostics: {
          appVersion: '0.1.0',
          engineVersion: 'llama-server',
          ocrAvailable: true,
          ocrStatus: 'last_ok',
          apiListening: true,
          apiPort: 17863,
        },
      },
      'ocr-status',
    );

    const diag = store.getSnapshot().snapshot?.diagnostics;
    expect(diag?.ocrStatus).toBe('last_ok');
    expect(diag?.recentLogs).toEqual(['2026-12-20 [INFO] [app] startup']);
    expect(diag?.logEntries).toHaveLength(1);
  });
});
