import {
  type AppStateSnapshot,
  type IncomingEnvelope,
  type ModelLifecycleState,
  type OutgoingMessage,
  PROTOCOL_VERSION,
  normalizeSourceLanguage,
  normalizeTargetLanguage,
} from './protocol';

function createInitialMockState(): AppStateSnapshot {
  const params =
    typeof window !== 'undefined' ? new URLSearchParams(window.location.search) : null;
  const scenario = params?.get('mockScenario') ?? 'ready';
  const themeParam = params?.get('theme');
  const accentParam = params?.get('accent');
  const materialParam = params?.get('material');
  const reduceMotionParam = params?.get('reduceMotion') === 'true';
  const highContrastParam = params?.get('highContrast') === 'true';
  const routeParam = params?.get('route');

  let modelState: ModelLifecycleState = 'ready';
  let catalog = [
    {
      id: 'Hy-MT3-1.8B-Q8_0',
      fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
      displayName: '1.8B · Q8_0',
      sizeBytes: 1_920_000_000,
      valid: true,
      verificationLevel: 'manifest_verified' as const,
    },
    {
      id: 'Hy-MT3-7B-Q4_K_M',
      fileName: 'Hy-MT3-7B-Q4_K_M.gguf',
      displayName: '7B · Q4_K_M',
      sizeBytes: 4_520_000_000,
      valid: true,
      verificationLevel: 'manifest_verified' as const,
    },
  ];
  let errorCode: string | null = null;
  let errorMessage: string | null = null;
  let translation: AppStateSnapshot['translation'] = {
    requestId: null,
    contentGeneration: 1,
    status: 'done',
    sourceText: 'Please save your changes before closing the window.',
    sourceLang: '自动检测',
    targetLang: '简体中文',
    confirmedText: '请在关闭窗口前保存您的更改。',
    pendingChunk: '',
    finishReason: 'stop',
    elapsedMs: 420,
    errorCode: null,
    errorMessage: null,
    retryable: false,
    fromCache: false,
    lowConfidenceOcr: false,
  };
  let draftSourceText = 'Please save your changes before closing the window.';

  if (scenario === 'missingModel') {
    modelState = 'error';
    catalog = [];
    errorCode = 'model_not_found';
    errorMessage = '模型文件夹里没有可用 GGUF 模型。';
  } else if (scenario === 'loading') {
    modelState = 'loading';
    translation = {
      requestId: null,
      status: 'idle',
      sourceText: '',
      confirmedText: '',
      pendingChunk: '',
      finishReason: null,
      elapsedMs: null,
      errorMessage: null,
    };
  } else if (scenario === 'streaming') {
    modelState = 'translating';
    translation = {
      requestId: 'mock-stream-1',
      status: 'running',
      sourceText: draftSourceText,
      confirmedText: '请在关闭窗口前',
      pendingChunk: '保存您的更改。',
      finishReason: null,
      elapsedMs: 180,
      errorMessage: null,
    };
  } else if (scenario === 'truncated') {
    modelState = 'ready';
    translation = {
      requestId: 'mock-trunc-1',
      status: 'done',
      sourceText: draftSourceText,
      confirmedText: '请在关闭窗口前保存您的更改（输出已达到最大长度限制）',
      pendingChunk: '',
      finishReason: 'length',
      elapsedMs: 980,
      errorMessage: null,
    };
  } else if (scenario === 'empty') {
    modelState = 'unloaded';
    draftSourceText = '';
    translation = {
      requestId: null,
      status: 'idle',
      sourceText: '',
      confirmedText: '',
      pendingChunk: '',
      finishReason: null,
      elapsedMs: null,
      errorMessage: null,
    };
  } else if (scenario === 'paused') {
    modelState = 'paused';
  } else if (scenario === 'error') {
    modelState = 'error';
    errorCode = 'model_load_failed';
    errorMessage = '模型加载失败，可以重试或切换 CPU 模式。';
  } else if (scenario === 'unloaded') {
    modelState = 'unloaded';
  }

  return {
    revision: 1,
    settingsRevision: 1,
    uiGeneration: 1,
    route:
      routeParam === 'settings' || routeParam === 'diagnostics' ? routeParam : 'translator',
    systemAccentHex: '#0078D4',
    systemReduceMotion: reduceMotionParam,
    highContrast: highContrastParam,
    hotkeyStatus: {
      effectiveHotkey: 'Ctrl+Alt+T',
      registered: true,
      requestedHotkey: 'Ctrl+Alt+T',
      lastError: null,
    },
    settingsWarning: null,
    settings: {
      schemaVersion: 3,
      window: {
        closeAction: 'tray',
        reduceMotion: reduceMotionParam,
        theme:
          themeParam === 'light' || themeParam === 'dark' ? themeParam : 'system',
        accent: accentParam === 'system' ? 'system' : 'brand',
        material: materialParam === 'solid' ? 'solid' : 'auto',
      },
      startup: {
        enabled: false,
      },
      model: {
        locationMode: 'applicationDirectory',
        customDirectory: 'E:\\ai项目\\translate\\models',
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
      state: modelState,
      activeModelId: 'Hy-MT3-1.8B-Q8_0',
      fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
      resolvedDirectory: 'E:\\ai项目\\截屏翻译\\models',
      resolvedPath: 'E:\\ai项目\\截屏翻译\\models\\Hy-MT3-1.8B-Q8_0.gguf',
      catalog,
      idleRemainingSeconds: modelState === 'ready' ? 112 : null,
      loadElapsedMs: modelState === 'loading' ? 1240 : null,
      keepLoaded: false,
      pauseAutoLoad: modelState === 'paused',
      unloadAfterCurrent: false,
      queuedCount: 0,
      activeCount: modelState === 'translating' ? 1 : 0,
      hasPendingSwitch: false,
      pendingSwitchFileName: null,
      cpuFallbackActive: false,
      loadStage: null,
      snapshotTimeMs: Date.now(),
      pendingFolderPreview: null,
      errorCode,
      errorMessage,
    },
    translation,
    draft: {
      sourceLang: '自动检测',
      targetLang: '简体中文',
      sourceText: draftSourceText,
      cursorStart: 0,
      cursorEnd: 0,
      draftRevision: 0,
      draftResetToken: 0,
    },
    diagnostics: {
      appVersion: '0.1.0-m0',
      buildCommit: 'mock-dev0000',
      buildDirty: false,
      buildTimestampUtc: '2026-12-20T00:00:00Z',
      webBuildId: 'mockweb00000',
      engineVersion: 'llama.cpp (mock)',
      ocrAvailable: true,
      ocrStatus: 'assets_ready',
      ocrLastError: null,
      ocrLastErrorAtIso: null,
      ocrLastSuccessAtIso: null,
      ocrSelfTestRunning: false,
      apiListening: true,
      apiState: 'listening',
      apiPort: 17863,
      maskedApiKey: 'st-••••••••mock',
      apiError: null,
      recentLogs: [
        '[info] WebView2 mock bridge initialized',
        '[info] Model catalog scanned: 2 GGUF file(s)',
      ],
      logDirectory: '%LOCALAPPDATA%\\ScreenTranslate\\logs',
      logEntries: [
        {
          timestampEpochMs: Date.now() - 2000,
          isoTimestamp: new Date(Date.now() - 2000).toISOString(),
          level: 'info',
          category: 'ui_bridge',
          event: 'mock_init',
          message: 'WebView2 mock bridge initialized',
        },
        {
          timestampEpochMs: Date.now() - 1000,
          isoTimestamp: new Date(Date.now() - 1000).toISOString(),
          level: 'audit',
          category: 'model',
          event: 'catalog_scan',
          message: 'Model catalog scanned: 2 GGUF file(s)',
        },
      ],
      logStats: {
        totalFiles: 2,
        totalBytes: 4096,
        debugCount: 0,
        infoCount: 1,
        warnCount: 0,
        errorCount: 0,
        fatalCount: 0,
        auditCount: 1,
        lastCleanedFiles: 0,
        lastCleanedBytes: 0,
      },
    },
  };
}

export class MockBridge {
  private state: AppStateSnapshot = createInitialMockState();
  private timerIds: number[] = [];
  private activeTranslationId: string | null = null;
  private contentGeneration = 1;
  private nextTaskSeq = 0;
  private onMessage: (msg: IncomingEnvelope) => void;

  constructor(onMessage: (msg: IncomingEnvelope) => void) {
    this.onMessage = onMessage;
  }

  send(msg: OutgoingMessage): void {
    switch (msg.type) {
      case 'ui.hello': {
        this.emit('state.snapshot', this.state as unknown as Record<string, unknown>, msg.requestId);
        break;
      }
      case 'ui.ready':
        break;
      case 'session.flush': {
        const p = msg.payload as Partial<AppStateSnapshot['draft']>;
        const resetToken = typeof p.draftResetToken === 'number' ? p.draftResetToken : this.state.draft.draftResetToken ?? 0;
        if (resetToken < (this.state.draft.draftResetToken ?? 0)) {
          break;
        }
        const incomingRev = typeof p.draftRevision === 'number' ? p.draftRevision : this.state.draft.draftRevision ?? 0;
        if (incomingRev < (this.state.draft.draftRevision ?? 0)) {
          break;
        }
        this.state = {
          ...this.state,
          draft: {
            ...this.state.draft,
            sourceText: typeof p.sourceText === 'string' ? p.sourceText : this.state.draft.sourceText,
            sourceLang: typeof p.sourceLang === 'string' ? normalizeSourceLanguage(p.sourceLang) : this.state.draft.sourceLang,
            targetLang: typeof p.targetLang === 'string' ? normalizeTargetLanguage(p.targetLang) : this.state.draft.targetLang,
            cursorStart: typeof p.cursorStart === 'number' ? p.cursorStart : this.state.draft.cursorStart,
            cursorEnd: typeof p.cursorEnd === 'number' ? p.cursorEnd : this.state.draft.cursorEnd,
            draftRevision: incomingRev,
            draftResetToken: resetToken,
          },
        };
        break;
      }
      case 'session.clear': {
        this.activeTranslationId = null;
        this.contentGeneration += 1;
        const nextResetToken = (this.state.draft.draftResetToken ?? 0) + 1;
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          draft: {
            ...this.state.draft,
            sourceText: '',
            cursorStart: 0,
            cursorEnd: 0,
            draftRevision: 0,
            draftResetToken: nextResetToken,
          },
          translation: {
            requestId: null,
            contentGeneration: this.contentGeneration,
            status: 'idle',
            sourceText: '',
            sourceLang: this.state.draft.sourceLang,
            targetLang: this.state.draft.targetLang,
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
        };
        this.emit('state.snapshot', this.state as unknown as Record<string, unknown>, msg.requestId);
        break;
      }
      case 'settings.patch': {
        const patch = msg.payload as Record<string, Record<string, unknown>>;
        const nextSettings = structuredClone(this.state.settings);
        for (const [section, values] of Object.entries(patch)) {
          if (section in nextSettings && typeof values === 'object' && values !== null) {
            const targetSection = (nextSettings as unknown as Record<string, Record<string, unknown>>)[
              section
            ];
            if (targetSection) {
              Object.assign(targetSection, values);
            }
          }
        }
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          settings: nextSettings,
          diagnostics: {
            ...this.state.diagnostics,
            apiListening: nextSettings.localApi.enabled,
            apiPort: nextSettings.localApi.port,
          },
        };
        this.emit('state.delta', {
          settings: this.state.settings,
          diagnostics: this.state.diagnostics,
        });
        break;
      }
      case 'model.load': {
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          model: {
            ...this.state.model,
            state: 'loading',
            loadElapsedMs: 0,
            errorCode: null,
            errorMessage: null,
          },
        };
        this.emit('state.delta', { model: this.state.model });
        const t = window.setTimeout(() => {
          this.state = {
            ...this.state,
            revision: this.state.revision + 1,
            model: {
              ...this.state.model,
              state: 'ready',
              idleRemainingSeconds: this.state.settings.model.idleUnloadSeconds,
              loadElapsedMs: 320,
            },
          };
          this.emit('state.delta', { model: this.state.model });
        }, 320);
        this.timerIds.push(t);
        break;
      }
      case 'model.unload': {
        const action = typeof msg.payload.mode === 'string' ? msg.payload.mode : 'now';
        if (action === 'pause') {
          const val = typeof msg.payload.value === 'boolean' ? msg.payload.value : true;
          this.state.model.pauseAutoLoad = val;
          if (val && this.state.model.state === 'unloaded') {
            this.state.model.state = 'paused';
          } else if (!val && this.state.model.state === 'paused') {
            this.state.model.state = 'unloaded';
          }
        } else if (action === 'keepLoaded') {
          this.state.model.keepLoaded = Boolean(msg.payload.value);
        } else if (action === 'afterCurrent') {
          this.state.model.unloadAfterCurrent = true;
        } else {
          this.state.model.state = 'unloaded';
          this.state.model.idleRemainingSeconds = null;
          this.state.model.activeCount = 0;
          this.state.model.queuedCount = 0;
        }
        this.state.revision += 1;
        this.emit('state.delta', { model: this.state.model });
        break;
      }
      case 'model.validate': {
        const fn =
          typeof msg.payload.fileName === 'string'
            ? msg.payload.fileName
            : this.state.settings.model.fileName;
        const found = this.state.model.catalog.find((c) => c.fileName === fn);
        this.emit(
          'model.validateResult',
          {
            fileName: fn,
            ok: Boolean(found?.valid),
            verificationLevel: found?.verificationLevel ?? 'invalid',
            errorCode: found?.valid ? null : 'model_invalid',
            errorMessage: found?.valid ? null : `模型文件校验未通过（${fn}）`,
          },
          msg.requestId,
        );
        break;
      }
      case 'model.confirmFolder': {
        this.state.model.pendingFolderPreview = null;
        this.state.revision += 1;
        this.emit('state.snapshot', this.state as unknown as Record<string, unknown>, msg.requestId);
        break;
      }
      case 'model.cancelFolderPreview': {
        this.state.model.pendingFolderPreview = null;
        this.state.revision += 1;
        this.emit('state.snapshot', this.state as unknown as Record<string, unknown>, msg.requestId);
        break;
      }
      case 'translation.submit': {
        if (this.state.translation.status === 'running') {
          break;
        }
        const text = typeof msg.payload.sourceText === 'string' ? msg.payload.sourceText : '';
        const sourceLang = normalizeSourceLanguage(
          typeof msg.payload.sourceLang === 'string' ? msg.payload.sourceLang : this.state.draft.sourceLang,
        );
        const targetLang = normalizeTargetLanguage(
          typeof msg.payload.targetLang === 'string' ? msg.payload.targetLang : '简体中文',
        );
        const reqId = `main-${++this.nextTaskSeq}`;
        const gen = this.contentGeneration;
        this.activeTranslationId = reqId;
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          draft: {
            ...this.state.draft,
            sourceText: text,
            sourceLang,
            targetLang,
            draftRevision:
              typeof msg.payload.draftRevision === 'number'
                ? msg.payload.draftRevision
                : this.state.draft.draftRevision,
          },
          model: { ...this.state.model, state: 'translating' },
          translation: {
            requestId: reqId,
            contentGeneration: gen,
            status: 'running',
            sourceText: text,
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
        };
        this.emit('state.snapshot', this.state as unknown as Record<string, unknown>, reqId);

        const chunks = [
          `[${sourceLang === '自动检测' ? '' : `${sourceLang}→`}${targetLang}] `,
          text.trim().length > 0 ? `模拟译文：${text.trim().slice(0, 60)}` : '（空文本）',
        ];
        const truncated = text.includes('[truncate]');

        chunks.forEach((chunk, idx) => {
          const timer = window.setTimeout(() => {
            if (this.activeTranslationId !== reqId || this.contentGeneration !== gen) return;
            this.emit('translation.delta', {
              requestId: reqId,
              contentGeneration: gen,
              chunk,
              elapsedMs: (idx + 1) * 90,
            });
          }, (idx + 1) * 90);
          this.timerIds.push(timer);
        });

        const doneTimer = window.setTimeout(() => {
          if (this.activeTranslationId !== reqId || this.contentGeneration !== gen) return;
          this.activeTranslationId = null;
          const finishReason = truncated ? 'length' : 'stop';
          const fullText = chunks.join('');
          this.state = {
            ...this.state,
            revision: this.state.revision + 1,
            model: {
              ...this.state.model,
              state: this.state.model.unloadAfterCurrent ? 'unloaded' : 'ready',
              unloadAfterCurrent: false,
            },
            translation: {
              ...this.state.translation,
              status: 'done',
              confirmedText: fullText,
              pendingChunk: '',
              finishReason,
              elapsedMs: 260,
            },
          };
          this.emit('translation.done', {
            requestId: reqId,
            contentGeneration: gen,
            text: fullText,
            finishReason,
            fromCache: false,
            elapsedMs: 260,
          });
          this.emit('state.delta', { model: this.state.model });
        }, 260);
        this.timerIds.push(doneTimer);
        break;
      }
      case 'translation.cancel': {
        const reqId = this.activeTranslationId;
        const gen = this.contentGeneration;
        this.activeTranslationId = null;
        if (reqId) {
          this.emit('translation.failed', {
            requestId: reqId,
            contentGeneration: gen,
            code: 'cancelled',
            message: 'Cancelled by user.',
            retryable: false,
          });
        }
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          model: { ...this.state.model, state: 'ready' },
          translation: {
            ...this.state.translation,
            status: 'cancelled',
            finishReason: 'cancelled',
          },
        };
        this.emit('state.delta', { model: this.state.model });
        break;
      }
      case 'dialog.pickFolder': {
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          settings: {
            ...this.state.settings,
            model: {
              ...this.state.settings.model,
              locationMode: 'customDirectory',
              customDirectory: 'E:\\ai项目\\translate\\models',
            },
          },
          model: {
            ...this.state.model,
            state: 'ready',
            resolvedDirectory: 'E:\\ai项目\\translate\\models',
            resolvedPath: 'E:\\ai项目\\translate\\models\\Hy-MT3-1.8B-Q8_0.gguf',
            errorCode: null,
            errorMessage: null,
            catalog: [
              {
                id: 'Hy-MT3-1.8B-Q8_0',
                fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
                displayName: '1.8B · Q8_0',
                sizeBytes: 1_920_000_000,
                valid: true,
              },
              {
                id: 'Hy-MT3-7B-Q4_K_M',
                fileName: 'Hy-MT3-7B-Q4_K_M.gguf',
                displayName: '7B · Q4_K_M',
                sizeBytes: 4_520_000_000,
                valid: true,
              },
            ],
          },
        };
        this.emit('state.delta', {
          settings: this.state.settings,
          model: this.state.model,
        });
        break;
      }
      case 'clipboard.write': {
        const text = typeof msg.payload.text === 'string' ? msg.payload.text : '';
        if (navigator.clipboard?.writeText) {
          void navigator.clipboard.writeText(text).catch(() => {});
        }
        this.emit(
          'clipboard.result',
          {
            requestId: msg.requestId,
            ok: true,
            errorCode: null,
            errorMessage: null,
          },
          msg.requestId,
        );
        break;
      }
      case 'api.copyKey': {
        if (navigator.clipboard?.writeText) {
          void navigator.clipboard.writeText('st-mock-secret-key-0000').catch(() => {});
        }
        this.emit(
          'clipboard.result',
          {
            requestId: msg.requestId,
            ok: true,
            errorCode: null,
            errorMessage: null,
          },
          msg.requestId,
        );
        break;
      }
      case 'api.rotateKey': {
        const suffix = Math.random().toString(16).slice(2, 6);
        const masked = `st-••••••••${suffix}`;
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          diagnostics: {
            ...this.state.diagnostics,
            maskedApiKey: masked,
          },
        };
        this.emit(
          'api.rotateKeyResult',
          {
            ok: true,
            maskedApiKey: masked,
            errorMessage: null,
          },
          msg.requestId,
        );
        this.emit('state.delta', { diagnostics: this.state.diagnostics });
        break;
      }
      case 'shell.openExternal':
      case 'diagnostics.openLogDir':
        break;
      case 'diagnostics.refreshLogs': {
        this.emit('state.delta', { diagnostics: this.state.diagnostics }, msg.requestId);
        break;
      }
      case 'diagnostics.runOcrSelfTest': {
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          diagnostics: {
            ...this.state.diagnostics,
            ocrSelfTestRunning: true,
          },
        };
        this.emit('state.delta', { diagnostics: this.state.diagnostics }, msg.requestId);
        const t = window.setTimeout(() => {
          this.state = {
            ...this.state,
            revision: this.state.revision + 1,
            diagnostics: {
              ...this.state.diagnostics,
              ocrSelfTestRunning: false,
              ocrStatus: 'last_ok',
              ocrLastError: null,
              ocrLastSuccessAtIso: new Date().toISOString(),
            },
          };
          this.emit('state.delta', { diagnostics: this.state.diagnostics }, msg.requestId);
        }, 250);
        this.timerIds.push(t);
        break;
      }
      case 'diagnostics.cleanupLogs': {
        this.state = {
          ...this.state,
          revision: this.state.revision + 1,
          diagnostics: {
            ...this.state.diagnostics,
            logStats: {
              ...(this.state.diagnostics.logStats ?? {
                totalFiles: 1,
                totalBytes: 2048,
                debugCount: 0,
                infoCount: 1,
                warnCount: 0,
                errorCount: 0,
                fatalCount: 0,
                auditCount: 1,
                lastCleanedFiles: 0,
                lastCleanedBytes: 0,
              }),
              lastCleanedFiles: 1,
              lastCleanedBytes: 2048,
            },
          },
        };
        this.emit('state.delta', { diagnostics: this.state.diagnostics });
        break;
      }
    }
  }

  dispose(): void {
    for (const id of this.timerIds) {
      window.clearTimeout(id);
    }
    this.timerIds = [];
  }

  private emit(
    type: IncomingEnvelope['type'],
    payload: Record<string, unknown>,
    requestId?: string,
  ): void {
    this.onMessage({
      protocolVersion: PROTOCOL_VERSION,
      uiGeneration: this.state.uiGeneration,
      requestId,
      type,
      revision: this.state.revision,
      payload,
    });
  }
}
