import { useEffect, useRef, useState } from 'react';
import { Button } from 'react-aria-components';
import type { ClipboardResultEvent } from '../bridge/bridgeStore';
import type {
  DiagnosticLogEntry,
  DiagnosticsSnapshot,
  LogLevel,
  ModelSnapshot,
  OcrHealthStatus,
} from '../bridge/protocol';
import { Icon } from './Icon';
import styles from './DiagnosticsPage.module.css';

type LogFilterKey = 'all' | 'error' | 'warn' | 'audit' | 'info' | 'debug';
type CopyScope = 'filtered' | 'full';

interface DiagnosticsPageProps {
  diagnostics: DiagnosticsSnapshot;
  model: ModelSnapshot;
  onCopyDiagnostics: (text: string, onResult?: (ev: ClipboardResultEvent) => void) => void;
  onOpenLogDir?: () => void;
  onCleanupLogs?: () => void;
  onRefreshLogs?: () => void;
  onRunOcrSelfTest?: () => void;
  onBack?: () => void;
}

function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KiB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MiB`;
}

function formatStructuredLine(e: DiagnosticLogEntry): string {
  const code = e.errorCode ? ` [code=${e.errorCode}]` : '';
  return `${e.isoTimestamp} [${e.level.toUpperCase()}] [${e.category}] [${e.event}]${code} ${e.message}`;
}

function resolveOcrStatus(diagnostics: DiagnosticsSnapshot): OcrHealthStatus {
  if (diagnostics.ocrStatus) return diagnostics.ocrStatus;
  return diagnostics.ocrAvailable ? 'assets_ready' : 'assets_missing';
}

function formatOcrStatusLabel(status: OcrHealthStatus): string {
  switch (status) {
    case 'assets_missing':
      return '缺少组件';
    case 'last_ok':
      return '上次识别正常';
    case 'start_failed':
      return '启动或识别失败';
    case 'assets_ready':
    case 'unverified':
    default:
      return '资源齐全（未验证）';
  }
}

export function DiagnosticsPage({
  diagnostics,
  model,
  onCopyDiagnostics,
  onOpenLogDir,
  onCleanupLogs,
  onRefreshLogs,
  onRunOcrSelfTest,
  onBack,
}: DiagnosticsPageProps) {
  const [copiedScope, setCopiedScope] = useState<CopyScope | null>(null);
  const [copyError, setCopyError] = useState<string | null>(null);
  const [showPreview, setShowPreview] = useState(false);
  const [previewScope, setPreviewScope] = useState<CopyScope>('filtered');
  const [levelFilter, setLevelFilter] = useState<LogFilterKey>('all');
  const copyTimerRef = useRef<number | null>(null);
  const refreshOnMountRef = useRef(onRefreshLogs);

  useEffect(() => {
    refreshOnMountRef.current?.();
  }, []);

  useEffect(() => {
    return () => {
      if (copyTimerRef.current !== null) {
        window.clearTimeout(copyTimerRef.current);
      }
    };
  }, []);

  const structuredEntries = diagnostics.logEntries ?? [];
  const filteredEntries = structuredEntries.filter((entry) => {
    if (levelFilter === 'all') return true;
    if (levelFilter === 'error') return entry.level === 'error' || entry.level === 'fatal';
    return entry.level === (levelFilter as LogLevel);
  });

  const displayedLines =
    structuredEntries.length > 0
      ? filteredEntries.map(formatStructuredLine)
      : levelFilter === 'all'
        ? diagnostics.recentLogs
        : [];

  const allLogLines =
    structuredEntries.length > 0
      ? structuredEntries.map(formatStructuredLine)
      : diagnostics.recentLogs;

  const stats = diagnostics.logStats;
  const errorCount = (stats?.errorCount ?? 0) + (stats?.fatalCount ?? 0);
  const ocrStatus = resolveOcrStatus(diagnostics);
  const ocrStatusLabel = formatOcrStatusLabel(ocrStatus);
  const apiState = diagnostics.apiState ?? (diagnostics.apiListening ? 'listening' : 'disabled');
  const buildCommitText = diagnostics.buildCommit
    ? `${diagnostics.buildCommit}${diagnostics.buildDirty ? ' (未提交改动)' : ''}`
    : 'unknown';

  const filterOptions: ReadonlyArray<{ id: LogFilterKey; label: string; count?: number }> = [
    { id: 'all', label: '全部' },
    { id: 'error', label: '错误', count: stats ? errorCount : undefined },
    { id: 'warn', label: '警告', count: stats?.warnCount },
    { id: 'audit', label: '风险操作', count: stats?.auditCount },
    { id: 'info', label: '信息', count: stats?.infoCount },
    { id: 'debug', label: '调试', count: stats?.debugCount },
  ];

  const buildReport = (scope: CopyScope) => {
    const logLines = scope === 'filtered' ? displayedLines : allLogLines;
    const filterLabel =
      scope === 'filtered'
        ? `filtered:${levelFilter}`
        : 'full';
    const lines = [
      `AppVersion: ${diagnostics.appVersion}`,
      `BuildCommit: ${diagnostics.buildCommit ?? 'unknown'}${diagnostics.buildDirty ? ' (dirty)' : ''}`,
      ...(diagnostics.buildTimestampUtc ? [`BuildTimestampUtc: ${diagnostics.buildTimestampUtc}`] : []),
      `WebBuildId: ${diagnostics.webBuildId ?? 'unknown'}`,
      `EngineVersion: ${diagnostics.engineVersion}`,
      `ModelState: ${model.state}`,
      `ModelFile: ${model.fileName}`,
      `OcrStatus: ${ocrStatus}`,
      ...(diagnostics.ocrLastSuccessAtIso ? [`OcrLastSuccessAt: ${diagnostics.ocrLastSuccessAtIso}`] : []),
      ...(diagnostics.ocrLastErrorAtIso ? [`OcrLastErrorAt: ${diagnostics.ocrLastErrorAtIso}`] : []),
      ...(diagnostics.ocrLastError ? [`OcrLastError: ${diagnostics.ocrLastError}`] : []),
      `ApiState: ${apiState}`,
      `ApiPort: ${diagnostics.apiPort}`,
      ...(model.errorCode ? [`ErrorCode: ${model.errorCode}`] : []),
      ...(stats ? [`LogFiles: ${stats.totalFiles} (${formatBytes(stats.totalBytes)})`] : []),
      `--- Logs (${filterLabel}) ---`,
      ...logLines,
    ];
    return lines.join('\n');
  };

  const handleCopy = (scope: CopyScope) => {
    setCopyError(null);
    setPreviewScope(scope);
    const report = buildReport(scope);
    onCopyDiagnostics(report, (ev) => {
      if (copyTimerRef.current !== null) {
        window.clearTimeout(copyTimerRef.current);
      }
      if (ev.ok) {
        setCopyError(null);
        setCopiedScope(scope);
        copyTimerRef.current = window.setTimeout(() => setCopiedScope(null), 1500);
      } else {
        setCopiedScope(null);
        setCopyError(ev.errorMessage ?? '剪贴板写入失败，请重试。');
      }
    });
  };

  const ocrToneClass =
    ocrStatus === 'last_ok'
      ? styles.statusOk
      : ocrStatus === 'start_failed' || ocrStatus === 'assets_missing'
        ? styles.statusErr
        : styles.statusWarn;

  return (
    <div className={styles.container} role="region" aria-label="诊断与关于">
      <div className={styles.header}>
        <div className={styles.titleRow}>
          {onBack && (
            <Button className={styles.backBtn} onPress={onBack} aria-label="返回">
              <Icon name="back" size={14} />
            </Button>
          )}
          <h2 className={styles.title}>诊断与关于</h2>
        </div>
        <div className={styles.headerActions}>
          {onOpenLogDir && (
            <Button className={styles.copyBtn} onPress={onOpenLogDir}>
              打开日志目录
            </Button>
          )}
          {onCleanupLogs && (
            <Button className={styles.copyBtn} onPress={onCleanupLogs}>
              清理过时日志
            </Button>
          )}
          <Button className={styles.copyBtn} onPress={() => handleCopy('filtered')}>
            <Icon name={copiedScope === 'filtered' ? 'check' : 'copy'} size={13} />
            <span>{copiedScope === 'filtered' ? '已复制当前筛选' : '复制当前筛选'}</span>
          </Button>
          <Button className={styles.copyBtn} onPress={() => handleCopy('full')}>
            <Icon name={copiedScope === 'full' ? 'check' : 'copy'} size={13} />
            <span>{copiedScope === 'full' ? '已复制完整诊断' : '复制完整诊断'}</span>
          </Button>
          <Button
            className={showPreview ? `${styles.copyBtn} ${styles.filterBtnActive}` : styles.copyBtn}
            aria-pressed={showPreview}
            onPress={() => setShowPreview((v) => !v)}
          >
            预览报告
          </Button>
        </div>
      </div>

      {copyError && (
        <div className={styles.inlineError} role="alert">
          {copyError}
        </div>
      )}

      <div className={styles.grid}>
        <div className={styles.statCard}>
          <span className={styles.statLabel}>应用版本</span>
          <span className={`${styles.statValue} st-tabular`}>{diagnostics.appVersion}</span>
          <span className={`${styles.statMeta} st-tabular`}>
            提交 {buildCommitText} · Web {diagnostics.webBuildId ?? 'unknown'}
          </span>
        </div>
        <div className={styles.statCard}>
          <span className={styles.statLabel}>推理引擎</span>
          <span className={styles.statValue}>{diagnostics.engineVersion}</span>
          {diagnostics.buildTimestampUtc && (
            <span className={`${styles.statMeta} st-tabular`}>
              构建 {diagnostics.buildTimestampUtc}
            </span>
          )}
        </div>
        <div className={styles.statCard}>
          <div className={styles.statCardHead}>
            <span className={styles.statLabel}>离线 OCR</span>
            {onRunOcrSelfTest && (
              <Button
                className={styles.miniBtn}
                isDisabled={Boolean(diagnostics.ocrSelfTestRunning)}
                onPress={onRunOcrSelfTest}
              >
                {diagnostics.ocrSelfTestRunning ? '自检中…' : '自检 OCR'}
              </Button>
            )}
          </div>
          <span className={`${styles.statValue} ${ocrToneClass}`}>{ocrStatusLabel}</span>
          {ocrStatus === 'last_ok' && diagnostics.ocrLastSuccessAtIso && (
            <span className={`${styles.statMeta} st-tabular`}>
              最近成功：{diagnostics.ocrLastSuccessAtIso}
            </span>
          )}
          {(ocrStatus === 'start_failed' || ocrStatus === 'assets_missing') &&
            (diagnostics.ocrLastError || diagnostics.ocrLastErrorAtIso) && (
              <span className={`${styles.statMetaErr} st-tabular`}>
                {diagnostics.ocrLastErrorAtIso ? `${diagnostics.ocrLastErrorAtIso} · ` : ''}
                {diagnostics.ocrLastError ?? ''}
              </span>
            )}
        </div>
        <div className={styles.statCard}>
          <span className={styles.statLabel}>本机 API</span>
          <span className={`${styles.statValue} st-tabular`}>
            {diagnostics.apiListening ? `监听 :${diagnostics.apiPort}` : '已关闭'}
          </span>
        </div>
      </div>

      {showPreview && (
        <div className={styles.logCard} role="region" aria-label="诊断报告预览">
          <div className={styles.logHeader}>
            <div className={styles.logTitle}>脱敏报告预览</div>
            <div className={styles.filterBar} role="group" aria-label="预览范围">
              <Button
                className={
                  previewScope === 'filtered'
                    ? `${styles.filterBtn} ${styles.filterBtnActive}`
                    : styles.filterBtn
                }
                aria-pressed={previewScope === 'filtered'}
                onPress={() => setPreviewScope('filtered')}
              >
                当前筛选
              </Button>
              <Button
                className={
                  previewScope === 'full'
                    ? `${styles.filterBtn} ${styles.filterBtnActive}`
                    : styles.filterBtn
                }
                aria-pressed={previewScope === 'full'}
                onPress={() => setPreviewScope('full')}
              >
                完整诊断
              </Button>
            </div>
          </div>
          <pre className={styles.logPre}>{buildReport(previewScope)}</pre>
        </div>
      )}

      <div className={styles.logCard}>
        <div className={styles.logHeader}>
          <div className={styles.logTitle}>脱敏运行日志</div>
          <div className={styles.retentionMeta}>
            {stats
              ? `${stats.totalFiles} 个日志文件 · ${formatBytes(stats.totalBytes)} · `
              : ''}
            常规 7 天 / 错误与风险 30 天 / 上限 32 MiB
          </div>
        </div>

        <div className={styles.filterBar} role="group" aria-label="日志等级筛选">
          {filterOptions.map((opt) => (
            <Button
              key={opt.id}
              className={
                levelFilter === opt.id
                  ? `${styles.filterBtn} ${styles.filterBtnActive}`
                  : styles.filterBtn
              }
              aria-pressed={levelFilter === opt.id}
              onPress={() => setLevelFilter(opt.id)}
            >
              {opt.label}
              {opt.count !== undefined ? ` (${opt.count})` : ''}
            </Button>
          ))}
        </div>

        <pre className={styles.logPre}>
          {displayedLines.length > 0 ? displayedLines.join('\n') : '当前筛选下暂无日志记录'}
        </pre>
      </div>
    </div>
  );
}

export default DiagnosticsPage;
