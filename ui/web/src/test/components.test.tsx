import { fireEvent, render, screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { describe, expect, it, vi } from 'vitest';
import { bridgeStore } from '../bridge/bridgeStore';
import type { DiagnosticsSnapshot, ModelSnapshot, SettingsSnapshot, TranslationTaskSnapshot } from '../bridge/protocol';
import { DiagnosticsPage } from '../components/DiagnosticsPage';
import { LanguagePill } from '../components/LanguagePill';
import { ModelStatusChip } from '../components/ModelStatusChip';
import { SettingsPage } from '../components/SettingsPage';
import { TranslatorCard } from '../components/TranslatorCard';

const baseModel: ModelSnapshot = {
  state: 'ready',
  activeModelId: 'hy-mt3-1.8b',
  fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
  resolvedDirectory: 'E:\\ai项目\\截屏翻译\\models',
  resolvedPath: 'E:\\ai项目\\截屏翻译\\models\\Hy-MT3-1.8B-Q8_0.gguf',
  catalog: [
    {
      id: 'hy-mt3-1.8b',
      fileName: 'Hy-MT3-1.8B-Q8_0.gguf',
      displayName: '1.8B · Q8_0',
      sizeBytes: 1_920_000_000,
      valid: true,
    },
  ],
  idleRemainingSeconds: 112,
  loadElapsedMs: null,
  keepLoaded: false,
  unloadAfterCurrent: false,
  errorCode: null,
  errorMessage: null,
};

const baseTranslation: TranslationTaskSnapshot = {
  requestId: null,
  status: 'done',
  sourceText: 'Hello',
  confirmedText: '你好',
  pendingChunk: '',
  finishReason: 'stop',
  elapsedMs: 120,
  errorMessage: null,
};

const baseSettings: SettingsSnapshot = {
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
    enabled: false,
    bindAddress: '127.0.0.1',
    port: 17863,
    maxQueuedApiRequests: 12,
    requestsPerSecond: 5,
    burstRequests: 8,
    allowedOrigins: [],
  },
};

const baseDiagnostics: DiagnosticsSnapshot = {
  appVersion: '0.1.0-m0',
  engineVersion: 'llama.cpp',
  ocrAvailable: true,
  apiListening: false,
  apiPort: 17863,
  recentLogs: ['[info] initialized'],
};

describe('LanguagePill', () => {
  it('disables swap button when source language is 自动检测', () => {
    const onSwap = vi.fn();
    render(
      <LanguagePill
        sourceLang="自动检测"
        targetLang="简体中文"
        onChangeSource={vi.fn()}
        onChangeTarget={vi.fn()}
        onSwap={onSwap}
      />,
    );
    const swapBtn = screen.getByRole('button', { name: '交换源语言和目标语言' });
    expect(swapBtn).toBeDisabled();
  });

  it('enables swap button for concrete source language', async () => {
    const user = userEvent.setup();
    const onSwap = vi.fn();
    render(
      <LanguagePill
        sourceLang="英语"
        targetLang="简体中文"
        onChangeSource={vi.fn()}
        onChangeTarget={vi.fn()}
        onSwap={onSwap}
      />,
    );
    const swapBtn = screen.getByRole('button', { name: '交换源语言和目标语言' });
    expect(swapBtn).toBeEnabled();
    await user.click(swapBtn);
    expect(onSwap).toHaveBeenCalledTimes(1);
  });
});

describe('ModelStatusChip', () => {
  it.each([
    ['unloaded', '未加载'],
    ['loading', '加载中'],
    ['ready', '就绪'],
    ['translating', '翻译中'],
    ['stopping', '正在释放'],
    ['paused', '已暂停'],
    ['error', '故障'],
  ] as const)('renders state %s with label %s', (state, label) => {
    render(
      <ModelStatusChip
        model={{ ...baseModel, state }}
        onLoad={vi.fn()}
        onUnload={vi.fn()}
        onCopyPath={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );
    expect(screen.getByText(new RegExp(label))).toBeInTheDocument();
  });

  it('renders 取消加载并释放 action in popover when state is loading', async () => {
    const user = userEvent.setup();
    const onUnload = vi.fn();
    render(
      <ModelStatusChip
        model={{ ...baseModel, state: 'loading' }}
        onLoad={vi.fn()}
        onUnload={onUnload}
        onCopyPath={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );

    await user.click(screen.getByRole('button', { name: /模型状态/ }));
    const cancelBtn = screen.getByRole('button', { name: '取消加载并释放' });
    await user.click(cancelBtn);
    expect(onUnload).toHaveBeenCalledWith('forceCancel');
  });
});

describe('TranslatorCard', () => {
  it('ignores Ctrl+Enter while IME is composing and submits when not composing', () => {
    const onSubmit = vi.fn();
    render(
      <TranslatorCard
        sourceText="测试"
        cursorStart={0}
        cursorEnd={2}
        draftError={null}
        model={baseModel}
        translation={baseTranslation}
        onChangeText={vi.fn()}
        onClear={vi.fn()}
        onSubmit={onSubmit}
        onCopyResult={vi.fn()}
        onSplitRetranslate={vi.fn()}
        onPickFolder={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );

    const textarea = screen.getByLabelText('待翻译原文');
    fireEvent.keyDown(textarea, { key: 'Enter', ctrlKey: true, isComposing: true });
    expect(onSubmit).not.toHaveBeenCalled();

    fireEvent.keyDown(textarea, { key: 'Enter', ctrlKey: true, isComposing: false });
    expect(onSubmit).toHaveBeenCalledTimes(1);
  });

  it('shows ModelSetupCard when model catalog is empty', () => {
    render(
      <TranslatorCard
        sourceText=""
        cursorStart={0}
        cursorEnd={0}
        draftError={null}
        model={{ ...baseModel, catalog: [], errorCode: 'model_not_found' }}
        translation={baseTranslation}
        onChangeText={vi.fn()}
        onClear={vi.fn()}
        onSubmit={vi.fn()}
        onCopyResult={vi.fn()}
        onSplitRetranslate={vi.fn()}
        onPickFolder={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );

    expect(screen.getByText('未检测到可用翻译模型')).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '选择模型文件夹' })).toBeInTheDocument();
  });

  it('shows inline truncation action when finishReason is length', () => {
    render(
      <TranslatorCard
        sourceText="Long text"
        cursorStart={0}
        cursorEnd={0}
        draftError={null}
        model={baseModel}
        translation={{ ...baseTranslation, sourceText: 'Long text', finishReason: 'length' }}
        onChangeText={vi.fn()}
        onClear={vi.fn()}
        onSubmit={vi.fn()}
        onCopyResult={vi.fn()}
        onSplitRetranslate={vi.fn()}
        onPickFolder={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );
    expect(screen.getByRole('button', { name: '已截断 · 拆分重译' })).toBeInTheDocument();
  });

  it('distinguishes retry original vs translate new text when source was edited after truncation', () => {
    render(
      <TranslatorCard
        sourceText="Edited long text"
        cursorStart={0}
        cursorEnd={0}
        draftError={null}
        model={baseModel}
        translation={{ ...baseTranslation, sourceText: 'Original long text', finishReason: 'length' }}
        onChangeText={vi.fn()}
        onClear={vi.fn()}
        onSubmit={vi.fn()}
        onCopyResult={vi.fn()}
        onSplitRetranslate={vi.fn()}
        onPickFolder={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );
    expect(screen.getByRole('button', { name: '仅重试原截断段落' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '翻译当前新内容' })).toBeInTheDocument();
  });

  it('shows interrupted banner and retry button when finishReason is interrupted', () => {
    render(
      <TranslatorCard
        sourceText="Long text"
        cursorStart={0}
        cursorEnd={0}
        draftError={null}
        model={baseModel}
        translation={{ ...baseTranslation, sourceText: 'Long text', finishReason: 'interrupted' }}
        onChangeText={vi.fn()}
        onClear={vi.fn()}
        onSubmit={vi.fn()}
        onCopyResult={vi.fn()}
        onSplitRetranslate={vi.fn()}
        onPickFolder={vi.fn()}
        onOpenSettings={vi.fn()}
      />,
    );
    expect(screen.getByText('生成中断，内容可能不完整')).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '重试' })).toBeInTheDocument();
  });
});

describe('SettingsPage', () => {
  it('renders all 6 sections and returns on Escape', async () => {
    const user = userEvent.setup();
    const onBack = vi.fn();
    render(
      <SettingsPage
        section="general"
        settings={baseSettings}
        model={baseModel}
        diagnostics={baseDiagnostics}
        onSelectSection={vi.fn()}
        onBack={onBack}
        onPatchSettings={vi.fn()}
        onPickFolder={vi.fn()}
        onCopyDiagnostics={vi.fn()}
      />,
    );

    expect(screen.getByRole('button', { name: '常规' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '取词与截图' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '模型与性能' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '本机 API' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '外观' })).toBeInTheDocument();
    expect(screen.getByRole('button', { name: '诊断与关于' })).toBeInTheDocument();

    await user.keyboard('{Escape}');
    expect(onBack).toHaveBeenCalledTimes(1);
  });

  it('shows unload and cancel-loading controls in model section', async () => {
    const user = userEvent.setup();
    const onSendAction = vi.fn();
    const { rerender } = render(
      <SettingsPage
        section="model"
        settings={baseSettings}
        model={{ ...baseModel, state: 'ready' }}
        diagnostics={baseDiagnostics}
        onSelectSection={vi.fn()}
        onBack={vi.fn()}
        onPatchSettings={vi.fn()}
        onPickFolder={vi.fn()}
        onCopyDiagnostics={vi.fn()}
        onSendAction={onSendAction}
      />,
    );

    await user.click(screen.getByRole('button', { name: '立即释放模型' }));
    expect(onSendAction).toHaveBeenCalledWith('model.unload', { mode: 'now' });

    rerender(
      <SettingsPage
        section="model"
        settings={baseSettings}
        model={{ ...baseModel, state: 'loading' }}
        diagnostics={baseDiagnostics}
        onSelectSection={vi.fn()}
        onBack={vi.fn()}
        onPatchSettings={vi.fn()}
        onPickFolder={vi.fn()}
        onCopyDiagnostics={vi.fn()}
        onSendAction={onSendAction}
      />,
    );

    await user.click(screen.getByRole('button', { name: '取消加载并释放' }));
    expect(onSendAction).toHaveBeenCalledWith('model.unload', { mode: 'forceCancel' });
  });
});

describe('SettingsPage Local API (M2)', () => {
  it('renders port_busy alert, masked key actions, connection info copy, and allowedOrigins editor', async () => {
    const user = userEvent.setup();
    const onCopyApiKey = vi.fn();
    const onRotateApiKey = vi.fn();
    const onCopyText = vi.fn();
    const onPatchSettings = vi.fn();

    render(
      <SettingsPage
        section="localApi"
        settings={{
          ...baseSettings,
          localApi: { ...baseSettings.localApi, allowedOrigins: ['http://localhost:3000'] },
        }}
        model={baseModel}
        diagnostics={{
          ...baseDiagnostics,
          maskedApiKey: 'st-••••••••1234',
          apiError: 'port_busy',
        }}
        onSelectSection={vi.fn()}
        onBack={vi.fn()}
        onPatchSettings={onPatchSettings}
        onPickFolder={vi.fn()}
        onCopyDiagnostics={vi.fn()}
        onCopyApiKey={onCopyApiKey}
        onRotateApiKey={onRotateApiKey}
        onCopyText={onCopyText}
      />,
    );

    expect(screen.getByRole('alert')).toHaveTextContent('17863 已被占用');
    expect(screen.getByText('st-••••••••1234')).toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: '复制密钥' }));
    expect(onCopyApiKey).toHaveBeenCalledTimes(1);

    await user.click(screen.getByRole('button', { name: '重新生成' }));
    await user.click(screen.getByRole('button', { name: '确认重新生成' }));
    expect(onRotateApiKey).toHaveBeenCalledTimes(1);

    await user.click(screen.getByRole('button', { name: '复制接入信息' }));
    expect(onCopyText).toHaveBeenCalledWith(
      expect.stringContaining('http://127.0.0.1:17863/v1/chat/completions'),
    );

    const originInput = screen.getByLabelText('新增允许的来源');
    await user.type(originInput, '*');
    await user.click(screen.getByRole('button', { name: '添加' }));
    expect(onPatchSettings).not.toHaveBeenCalled();

    await user.clear(originInput);
    await user.type(originInput, 'chrome-extension://abcdef');
    await user.click(screen.getByRole('button', { name: '添加' }));
    expect(onPatchSettings).toHaveBeenCalledWith({
      localApi: {
        allowedOrigins: ['http://localhost:3000', 'chrome-extension://abcdef'],
      },
    });
  });
});

describe('BridgeStore route persistence', () => {
  it('stays on settings route when state.snapshot arrives after settings.patch', () => {
    const mockListeners = new Set<(event: MessageEvent<unknown>) => void>();
    const prevChrome = window.chrome;
    window.chrome = {
      webview: {
        postMessage: vi.fn(),
        addEventListener: (_type, listener) => mockListeners.add(listener),
        removeEventListener: (_type, listener) => mockListeners.delete(listener),
      },
    };

    try {
      bridgeStore.init();
      const emitFromHost = (payload: Record<string, unknown>, type = 'state.snapshot') => {
        for (const l of mockListeners) {
          l(
            new MessageEvent('message', {
              data: {
                protocolVersion: 1,
                uiGeneration: 1,
                requestId: 'req-1',
                type,
                revision: 2,
                payload,
              },
            }),
          );
        }
      };

      const initialSnap = bridgeStore.getSnapshot().snapshot!;
      emitFromHost({ ...initialSnap, uiGeneration: 1, route: 'translator' });
      expect(bridgeStore.getSnapshot().route).toBe('translator');

      bridgeStore.navigate('settings', 'localApi');
      expect(bridgeStore.getSnapshot().route).toBe('settings');
      expect(bridgeStore.getSnapshot().settingsSection).toBe('localApi');

      // Simulate host pushing full state.snapshot with route='translator' after settings.patch
      emitFromHost({ ...initialSnap, uiGeneration: 1, revision: 3, route: 'translator' });
      expect(bridgeStore.getSnapshot().route).toBe('settings');
      expect(bridgeStore.getSnapshot().settingsSection).toBe('localApi');

      // Explicit host ui.navigate still navigates as requested
      emitFromHost({ route: 'translator' }, 'ui.navigate');
      expect(bridgeStore.getSnapshot().route).toBe('translator');
    } finally {
      window.chrome = prevChrome;
    }
  });
});

describe('DiagnosticsPage logging controls', () => {
  it('filters leveled logs and triggers openLogDir and cleanupLogs actions', async () => {
    const user = userEvent.setup();
    const onOpenLogDir = vi.fn();
    const onCleanupLogs = vi.fn();

    render(
      <DiagnosticsPage
        diagnostics={{
          ...baseDiagnostics,
          logEntries: [
            {
              timestampEpochMs: 1,
              isoTimestamp: '2026-12-17T00:00:01.000Z',
              level: 'error',
              category: 'capture',
              event: 'wgc_failed',
              errorCode: 'capture_failed',
              message: 'WGC failed once',
            },
            {
              timestampEpochMs: 2,
              isoTimestamp: '2026-12-17T00:00:02.000Z',
              level: 'audit',
              category: 'security',
              event: 'api_key_rotated',
              message: 'Rotated local API key',
            },
          ],
          logStats: {
            totalFiles: 3,
            totalBytes: 2048,
            debugCount: 0,
            infoCount: 0,
            warnCount: 0,
            errorCount: 1,
            fatalCount: 0,
            auditCount: 1,
            lastCleanedFiles: 0,
            lastCleanedBytes: 0,
          },
        }}
        model={baseModel}
        onCopyDiagnostics={vi.fn()}
        onOpenLogDir={onOpenLogDir}
        onCleanupLogs={onCleanupLogs}
      />,
    );

    expect(screen.getByText(/WGC failed once/)).toBeInTheDocument();
    expect(screen.getByText(/Rotated local API key/)).toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: /错误/ }));
    expect(screen.getByText(/WGC failed once/)).toBeInTheDocument();
    expect(screen.queryByText(/Rotated local API key/)).not.toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: /风险操作/ }));
    expect(screen.getByText(/Rotated local API key/)).toBeInTheDocument();
    expect(screen.queryByText(/WGC failed once/)).not.toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: '打开日志目录' }));
    expect(onOpenLogDir).toHaveBeenCalledTimes(1);

    await user.click(screen.getByRole('button', { name: '清理过时日志' }));
    expect(onCleanupLogs).toHaveBeenCalledTimes(1);
  });

  it('shows accurate OCR status states, triggers self-test, and copies filtered vs full reports without secrets', async () => {
    const user = userEvent.setup();
    const onRunOcrSelfTest = vi.fn();
    const onRefreshLogs = vi.fn();
    const copiedReports: string[] = [];
    const onCopyDiagnostics = vi.fn((text: string, onResult?: (ev: { requestId: string; ok: boolean; errorCode: string | null; errorMessage: string | null }) => void) => {
      copiedReports.push(text);
      onResult?.({ requestId: 'c1', ok: true, errorCode: null, errorMessage: null });
    });

    const { rerender } = render(
      <DiagnosticsPage
        diagnostics={{
          ...baseDiagnostics,
          buildCommit: 'abc123def456',
          buildDirty: true,
          webBuildId: 'feedface1234',
          ocrAvailable: true,
          ocrStatus: 'start_failed',
          ocrLastError: 'OcrWorker 启动失败',
          ocrLastErrorAtIso: '2026-12-20T08:00:00Z',
          maskedApiKey: 'st-****9999',
          logEntries: [
            {
              timestampEpochMs: 1,
              isoTimestamp: '2026-12-20T08:00:01.000Z',
              level: 'error',
              category: 'ocr',
              event: 'worker_failed',
              errorCode: 'ocr_failed',
              message: 'OCR failed detail',
            },
            {
              timestampEpochMs: 2,
              isoTimestamp: '2026-12-20T08:00:02.000Z',
              level: 'info',
              category: 'model',
              event: 'loaded',
              message: 'Model ready info',
            },
          ],
        }}
        model={baseModel}
        onCopyDiagnostics={onCopyDiagnostics}
        onRefreshLogs={onRefreshLogs}
        onRunOcrSelfTest={onRunOcrSelfTest}
      />,
    );

    expect(onRefreshLogs).toHaveBeenCalledTimes(1);
    expect(screen.getByText('启动或识别失败')).toBeInTheDocument();
    expect(screen.queryByText('可用')).not.toBeInTheDocument();
    expect(screen.getByText(/abc123def456/)).toBeInTheDocument();
    expect(screen.getByText(/feedface1234/)).toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: '自检 OCR' }));
    expect(onRunOcrSelfTest).toHaveBeenCalledTimes(1);

    // Filter to errors only and copy filtered
    await user.click(screen.getByRole('button', { name: '错误' }));
    await user.click(screen.getByRole('button', { name: '复制当前筛选' }));
    expect(copiedReports).toHaveLength(1);
    expect(copiedReports[0]).toContain('OCR failed detail');
    expect(copiedReports[0]).not.toContain('Model ready info');
    expect(copiedReports[0]).not.toContain('st-****9999');

    // Copy full report
    await user.click(screen.getByRole('button', { name: '复制完整诊断' }));
    expect(copiedReports).toHaveLength(2);
    expect(copiedReports[1]).toContain('OCR failed detail');
    expect(copiedReports[1]).toContain('Model ready info');
    expect(copiedReports[1]).toContain('BuildCommit: abc123def456 (dirty)');
    expect(copiedReports[1]).toContain('WebBuildId: feedface1234');
    expect(copiedReports[1]).not.toContain('st-****9999');

    // Preview toggle
    await user.click(screen.getByRole('button', { name: '预览报告' }));
    expect(screen.getByRole('region', { name: '诊断报告预览' })).toBeInTheDocument();

    // Verify assets_ready never says "可用" or "上次识别正常"
    rerender(
      <DiagnosticsPage
        diagnostics={{
          ...baseDiagnostics,
          ocrAvailable: true,
          ocrStatus: 'assets_ready',
        }}
        model={baseModel}
        onCopyDiagnostics={onCopyDiagnostics}
      />,
    );
    expect(screen.getByText('资源齐全（未验证）')).toBeInTheDocument();

    // Verify last_ok displays success time
    rerender(
      <DiagnosticsPage
        diagnostics={{
          ...baseDiagnostics,
          ocrAvailable: true,
          ocrStatus: 'last_ok',
          ocrLastSuccessAtIso: '2026-12-20T08:05:00Z',
        }}
        model={baseModel}
        onCopyDiagnostics={onCopyDiagnostics}
      />,
    );
    expect(screen.getByText('上次识别正常')).toBeInTheDocument();
    expect(screen.getByText(/最近成功：2026-12-20T08:05:00Z/)).toBeInTheDocument();
  });
});
