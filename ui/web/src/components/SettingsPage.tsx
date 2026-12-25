import { useEffect, useRef, useState } from 'react';
import {
  Button,
  Group,
  Input,
  Label,
  NumberField,
  Radio,
  RadioGroup,
  Switch,
} from 'react-aria-components';
import type {
  ApiRotateKeyResultEvent,
  ClipboardResultEvent,
  ModelValidateResultEvent,
} from '../bridge/bridgeStore';
import {
  type AccentMode,
  type CloseAction,
  type DeviceMode,
  type DiagnosticsSnapshot,
  type HotkeyStatusSnapshot,
  type MaterialMode,
  type ModelLifecycleState,
  type ModelLocationMode,
  type ModelSnapshot,
  type OutgoingMessageType,
  type SettingsSectionId,
  type SettingsSnapshot,
  TARGET_LANGUAGES,
  type ThemeMode,
} from '../bridge/protocol';
import { DiagnosticsPage } from './DiagnosticsPage';
import { Icon } from './Icon';
import styles from './SettingsPage.module.css';

interface SettingsPageProps {
  section: SettingsSectionId;
  settings: SettingsSnapshot;
  model: ModelSnapshot;
  diagnostics: DiagnosticsSnapshot;
  startupStatus?: {
    registered: boolean;
    stalePath: boolean;
    targetPath: string;
  };
  hotkeyStatus?: HotkeyStatusSnapshot;
  lastValidateResult?: ModelValidateResultEvent | null;
  lastRotateKeyResult?: ApiRotateKeyResultEvent | null;
  onSelectSection: (section: SettingsSectionId) => void;
  onBack: () => void;
  onPatchSettings: (patch: Record<string, unknown>) => void;
  onPickFolder: () => void;
  onCopyDiagnostics: (text: string, onResult?: (ev: ClipboardResultEvent) => void) => void;
  onCopyApiKey?: (onResult?: (ev: ClipboardResultEvent) => void) => void;
  onRotateApiKey?: () => void;
  onCopyText?: (text: string) => void;
  onSendAction?: (type: OutgoingMessageType, payload?: Record<string, unknown>) => void;
}

const SECTIONS: ReadonlyArray<{ id: SettingsSectionId; label: string }> = [
  { id: 'general', label: '常规' },
  { id: 'capture', label: '取词与截图' },
  { id: 'model', label: '模型与性能' },
  { id: 'localApi', label: '本机 API' },
  { id: 'appearance', label: '外观' },
  { id: 'diagnostics', label: '诊断与关于' },
];

const MODIFIER_LABELS: Record<string, string> = {
  control: 'Ctrl',
  ctrl: 'Ctrl',
  shift: 'Shift',
  alt: 'Alt',
  win: 'Win',
  windows: 'Win',
  super: 'Win',
};

const MODEL_STATE_LABELS: Record<ModelLifecycleState, string> = {
  unloaded: '未加载',
  loading: '加载中',
  ready: '已就绪',
  translating: '翻译中',
  stopping: '正在释放',
  paused: '已暂停',
  error: '故障',
};

function formatHotkeyDisplay(modifiers: string[], virtualKey: string): string {
  if (!virtualKey) return '未设置';
  const parts = modifiers.map((m) => MODIFIER_LABELS[m.toLowerCase()] ?? m);
  parts.push(virtualKey.toUpperCase());
  return parts.join(' + ');
}

interface NumericSettingProps {
  label: string;
  value: number;
  min: number;
  max: number;
  step?: number;
  unit?: string;
  onChange: (val: number) => void;
}

function NumericSetting({
  label,
  value,
  min,
  max,
  step = 1,
  unit,
  onChange,
}: NumericSettingProps) {
  return (
    <NumberField
      className={styles.numberField}
      value={value}
      minValue={min}
      maxValue={max}
      step={step}
      onChange={(next) => {
        if (Number.isFinite(next)) {
          onChange(next);
        }
      }}
    >
      <div className={styles.settingRow}>
        <Label className={styles.settingLabel}>
          {label}
          {unit ? <span className={styles.unitHint}>（{unit}）</span> : null}
        </Label>
        <Group className={styles.stepperGroup}>
          <Button slot="decrement" className={styles.stepperBtn} aria-label={`减少${label}`}>
            −
          </Button>
          <Input className={`${styles.numberInput} st-tabular`} />
          <Button slot="increment" className={styles.stepperBtn} aria-label={`增加${label}`}>
            +
          </Button>
        </Group>
      </div>
    </NumberField>
  );
}

function isSupportedHotkeyKey(rawKey: string): string | null {
  const upper = rawKey.toUpperCase();
  if (/^[A-Z0-9]$/.test(upper)) return upper;
  if (/^F([1-9]|1[0-2])$/.test(upper)) return upper;
  return null;
}

export function SettingsPage({
  section,
  settings,
  model,
  diagnostics,
  startupStatus,
  hotkeyStatus,
  lastValidateResult,
  lastRotateKeyResult,
  onSelectSection,
  onBack,
  onPatchSettings,
  onPickFolder,
  onCopyDiagnostics,
  onCopyApiKey,
  onRotateApiKey,
  onCopyText,
  onSendAction,
}: SettingsPageProps) {
  const [copiedKey, setCopiedKey] = useState(false);
  const [copiedConnInfo, setCopiedConnInfo] = useState(false);
  const [newOrigin, setNewOrigin] = useState('');
  const [originError, setOriginError] = useState<string | null>(null);
  const [recordingHotkey, setRecordingHotkey] = useState(false);
  const [checkingHotkey, setCheckingHotkey] = useState(false);
  const [hotkeyFeedback, setHotkeyFeedback] = useState<string | null>(null);
  const [newExcludedApp, setNewExcludedApp] = useState('');
  const [pendingModelFile, setPendingModelFile] = useState(settings.model.fileName);
  const [portInput, setPortInput] = useState(String(settings.localApi.port));
  const [portError, setPortError] = useState<string | null>(null);
  const [confirmRotateKey, setConfirmRotateKey] = useState(false);
  const [previewSelectedFile, setPreviewSelectedFile] = useState('');
  const copyTimerRef = useRef<number | null>(null);

  useEffect(() => {
    setPortInput(String(settings.localApi.port));
  }, [settings.localApi.port]);

  useEffect(() => {
    const firstCandidate = model.pendingFolderPreview?.candidates?.[0];
    if (firstCandidate) {
      setPreviewSelectedFile(firstCandidate.fileName);
    } else {
      setPreviewSelectedFile('');
    }
  }, [model.pendingFolderPreview]);

  useEffect(() => {
    return () => {
      if (copyTimerRef.current !== null) {
        window.clearTimeout(copyTimerRef.current);
      }
    };
  }, []);

  useEffect(() => {
    setPendingModelFile(settings.model.fileName);
  }, [settings.model.fileName]);

  useEffect(() => {
    if (!recordingHotkey && !checkingHotkey) return;
    const onKey = (e: KeyboardEvent) => {
      e.preventDefault();
      e.stopPropagation();
      if (e.key === 'Escape') {
        setRecordingHotkey(false);
        setCheckingHotkey(false);
        return;
      }
      if (['Control', 'Alt', 'Shift', 'Meta'].includes(e.key)) {
        return;
      }
      const mods: string[] = [];
      if (e.ctrlKey) mods.push('control');
      if (e.altKey) mods.push('alt');
      if (e.shiftKey) mods.push('shift');
      if (e.metaKey) mods.push('win');
      const validKey = isSupportedHotkeyKey(e.key);
      if (checkingHotkey) {
        const display = formatHotkeyDisplay(mods, e.key);
        const eff = hotkeyStatus?.effectiveHotkey || '';
        const normEff = eff.replace(/\s+/g, '').toUpperCase();
        const normGot = display.replace(/\s+/g, '').toUpperCase();
        setHotkeyFeedback(
          normEff && normEff === normGot
            ? `已检测到：${display}（与当前生效热键一致）`
            : `已检测到：${display}（当前生效热键：${eff || '未注册'}）`,
        );
        setCheckingHotkey(false);
        return;
      }
      if (mods.length === 0 || !validKey) {
        setHotkeyFeedback('不支持该按键，请使用修饰键 + 字母、数字或 F1–F12');
        return;
      }
      setHotkeyFeedback(null);
      onPatchSettings({
        screenshot: { hotkeyModifiers: mods, hotkeyVirtualKey: validKey },
      });
      setRecordingHotkey(false);
    };
    window.addEventListener('keydown', onKey, true);
    return () => window.removeEventListener('keydown', onKey, true);
  }, [recordingHotkey, checkingHotkey, hotkeyStatus, onPatchSettings]);

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (recordingHotkey || checkingHotkey) return;
      if (e.key === 'Escape') {
        e.preventDefault();
        onBack();
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [onBack, recordingHotkey, checkingHotkey]);

  return (
    <div className={styles.layout} role="region" aria-label="设置">
      <aside className={styles.sidebar} aria-label="设置分类">
        <Button className={styles.backButton} onPress={onBack}>
          <Icon name="back" size={14} />
          <span>返回翻译</span>
        </Button>

        <nav className={styles.navList}>
          {SECTIONS.map((item) => (
            <Button
              key={item.id}
              className={
                section === item.id ? `${styles.navItem} ${styles.navItemActive}` : styles.navItem
              }
              aria-current={section === item.id ? 'page' : undefined}
              onPress={() => onSelectSection(item.id)}
            >
              {item.label}
            </Button>
          ))}
        </nav>
      </aside>

      <main className={styles.content}>
        <div className={styles.contentInner}>
          {section === 'general' && (
            <section className={styles.section} aria-label="常规设置">
              <h2 className={styles.sectionTitle}>常规</h2>

              <div className={styles.card}>
                <RadioGroup
                  value={settings.window.closeAction}
                  onChange={(val) =>
                    onPatchSettings({ window: { closeAction: val as CloseAction } })
                  }
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>关闭主窗口时</Label>
                  <div className={styles.radioRow}>
                    <Radio value="tray" className={styles.radioItem}>
                      最小化到系统托盘
                    </Radio>
                    <Radio value="exit" className={styles.radioItem}>
                      直接退出软件
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.divider} />

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>开机自启动</div>
                    <div className={styles.settingHint}>
                      登录 Windows 后在后台静默运行 ·{' '}
                      {startupStatus?.stalePath
                        ? '启动项路径已失效'
                        : startupStatus?.registered
                          ? '系统启动项已登记'
                          : '未登记系统启动项'}
                    </div>
                  </div>
                  <div className={styles.btnGroup}>
                    {startupStatus?.stalePath && (
                      <Button
                        className={styles.actionBtn}
                        onPress={() => onSendAction?.('startup.repair')}
                      >
                        修复
                      </Button>
                    )}
                    <Switch
                      className={styles.switch}
                      isSelected={settings.startup.enabled}
                      onChange={(enabled) => onPatchSettings({ startup: { enabled } })}
                      aria-label="开机自启动"
                    >
                      <span className={styles.switchTrack}>
                        <span className={styles.switchThumb} />
                      </span>
                    </Switch>
                  </div>
                </div>

                <div className={styles.divider} />

                <div className={styles.noteBox}>
                  托盘节能：收起主窗口后自动释放 Web 界面资源。热键、取词与本机 API 按设置继续工作。
                </div>
              </div>
            </section>
          )}

          {section === 'capture' && (
            <section className={styles.section} aria-label="取词与截图设置">
              <h2 className={styles.sectionTitle}>取词与截图</h2>
              <div className={styles.card}>
                <div className={styles.settingRowWrap}>
                  <div>
                    <div className={styles.settingLabel}>截图翻译快捷键</div>
                    <div className={styles.settingHint}>
                      支持 Ctrl/Alt/Shift/Win + A–Z / 0–9 / F1–F12 · 当前生效：
                      {hotkeyStatus?.effectiveHotkey || '未注册'}
                    </div>
                  </div>
                  <div className={styles.btnGroup}>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        setCheckingHotkey(false);
                        setHotkeyFeedback(null);
                        setRecordingHotkey((v) => !v);
                      }}
                    >
                      {recordingHotkey
                        ? '请按下组合键 (Esc 取消)…'
                        : formatHotkeyDisplay(
                            settings.screenshot.hotkeyModifiers,
                            settings.screenshot.hotkeyVirtualKey,
                          )}
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        setRecordingHotkey(false);
                        setHotkeyFeedback(null);
                        setCheckingHotkey((v) => !v);
                      }}
                    >
                      {checkingHotkey ? '按键检测中…' : '验证热键'}
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() =>
                        onPatchSettings({
                          screenshot: { hotkeyModifiers: [], hotkeyVirtualKey: '' },
                        })
                      }
                    >
                      清除
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        setHotkeyFeedback(null);
                        onPatchSettings({
                          screenshot: { hotkeyModifiers: ['control', 'alt'], hotkeyVirtualKey: 'T' },
                        });
                      }}
                    >
                      恢复默认
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => onSendAction?.('screenshot.capture')}
                    >
                      立即截图
                    </Button>
                  </div>
                </div>
                {(hotkeyFeedback || hotkeyStatus?.lastError) && (
                  <div className={styles.errorText} role="alert">
                    {hotkeyFeedback || hotkeyStatus?.lastError}
                  </div>
                )}

                <div className={styles.divider} />

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>拖选后自动翻译</div>
                    <div className={styles.settingHint}>
                      只在拖选结束或停留取词时尝试读取文字，处理在本机完成
                    </div>
                  </div>
                  <Switch
                    className={styles.switch}
                    isSelected={settings.selection.dragToTranslate}
                    onChange={(dragToTranslate) =>
                      onPatchSettings({ selection: { dragToTranslate } })
                    }
                    aria-label="拖选后自动翻译"
                  >
                    <span className={styles.switchTrack}>
                      <span className={styles.switchThumb} />
                    </span>
                  </Switch>
                </div>

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>悬停取词</div>
                    <div className={styles.settingHint}>光标停留于单词上方时读取并翻译</div>
                  </div>
                  <Switch
                    className={styles.switch}
                    isSelected={settings.selection.hoverToTranslate}
                    onChange={(hoverToTranslate) =>
                      onPatchSettings({ selection: { hoverToTranslate } })
                    }
                    aria-label="悬停取词"
                  >
                    <span className={styles.switchTrack}>
                      <span className={styles.switchThumb} />
                    </span>
                  </Switch>
                </div>

                <div className={styles.settingRow}>
                  <label className={styles.settingLabel} htmlFor="sel-target-lang">
                    取词与截图默认目标语言
                  </label>
                  <select
                    id="sel-target-lang"
                    className={styles.originInput}
                    style={{ maxWidth: '180px' }}
                    value={settings.selection.targetLanguage}
                    onChange={(e) =>
                      onPatchSettings({ selection: { targetLanguage: e.target.value } })
                    }
                  >
                    {TARGET_LANGUAGES.map((lang) => (
                      <option key={lang} value={lang}>
                        {lang}
                      </option>
                    ))}
                  </select>
                </div>

                <div className={styles.divider} />

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>识别期间预加载翻译模型</div>
                    <div className={styles.settingHint}>减少首次截图翻译等待时间</div>
                  </div>
                  <Switch
                    className={styles.switch}
                    isSelected={settings.screenshot.preloadDuringRecognition}
                    onChange={(preloadDuringRecognition) =>
                      onPatchSettings({ screenshot: { preloadDuringRecognition } })
                    }
                    aria-label="识别期间预加载翻译模型"
                  >
                    <span className={styles.switchTrack}>
                      <span className={styles.switchThumb} />
                    </span>
                  </Switch>
                </div>

                <div className={styles.divider} />

                <NumericSetting
                  label="OCR 进程空闲释放"
                  value={settings.screenshot.ocrIdleSeconds}
                  min={5}
                  max={600}
                  step={5}
                  unit="秒"
                  onChange={(ocrIdleSeconds) =>
                    onPatchSettings({ screenshot: { ocrIdleSeconds } })
                  }
                />

                <NumericSetting
                  label="拖选防抖"
                  value={settings.selection.selectionDebounceMilliseconds}
                  min={40}
                  max={1000}
                  step={20}
                  unit="ms"
                  onChange={(selectionDebounceMilliseconds) =>
                    onPatchSettings({ selection: { selectionDebounceMilliseconds } })
                  }
                />

                <NumericSetting
                  label="悬停取词延迟"
                  value={settings.selection.hoverDelayMilliseconds}
                  min={150}
                  max={2000}
                  step={50}
                  unit="ms"
                  onChange={(hoverDelayMilliseconds) =>
                    onPatchSettings({ selection: { hoverDelayMilliseconds } })
                  }
                />

                <div className={styles.divider} />

                <div className={styles.originSection}>
                  <div className={styles.groupLabel}>排除应用列表（不触发取词）</div>
                  <div className={styles.originAddRow}>
                    <input
                      type="text"
                      className={styles.originInput}
                      aria-label="新增排除进程名"
                      placeholder="例如 1password.exe 或 keepass.exe"
                      value={newExcludedApp}
                      onChange={(e) => setNewExcludedApp(e.target.value)}
                    />
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        const trimmed = newExcludedApp.trim();
                        if (!trimmed || settings.selection.excludedApplications.includes(trimmed)) {
                          return;
                        }
                        onPatchSettings({
                          selection: {
                            excludedApplications: [
                              ...settings.selection.excludedApplications,
                              trimmed,
                            ],
                          },
                        });
                        setNewExcludedApp('');
                      }}
                    >
                      添加
                    </Button>
                  </div>
                  {settings.selection.excludedApplications.length > 0 && (
                    <ul className={styles.originList}>
                      {settings.selection.excludedApplications.map((app) => (
                        <li key={app} className={styles.originItem}>
                          <code className={styles.pathCode}>{app}</code>
                          <Button
                            className={styles.removeBtn}
                            onPress={() =>
                              onPatchSettings({
                                selection: {
                                  excludedApplications:
                                    settings.selection.excludedApplications.filter(
                                      (a) => a !== app,
                                    ),
                                },
                              })
                            }
                          >
                            移除
                          </Button>
                        </li>
                      ))}
                    </ul>
                  )}
                </div>
              </div>
            </section>
          )}

          {section === 'model' && (
            <section className={styles.section} aria-label="模型与性能设置">
              <h2 className={styles.sectionTitle}>模型与性能</h2>
              <div className={styles.card}>
                <RadioGroup
                  value={settings.model.locationMode}
                  onChange={(val) =>
                    onPatchSettings({ model: { locationMode: val as ModelLocationMode } })
                  }
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>模型目录来源</Label>
                  <div className={styles.radioRow}>
                    <Radio value="applicationDirectory" className={styles.radioItem}>
                      程序同级 models 目录
                    </Radio>
                    <Radio value="customDirectory" className={styles.radioItem}>
                      自定义目录
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.settingRow}>
                  <code className={styles.pathCode}>{model.resolvedDirectory || '未解析'}</code>
                  <div className={styles.btnGroup}>
                    <Button className={styles.actionBtn} onPress={onPickFolder}>
                      选择文件夹
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => onSendAction?.('model.openDirectory')}
                    >
                      打开目录
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => onSendAction?.('model.restoreDefault')}
                    >
                      恢复默认目录
                    </Button>
                  </div>
                </div>

                {model.pendingFolderPreview && (
                  <div className={styles.previewBox} role="region" aria-label="确认新模型目录">
                    <div className={styles.settingHint}>
                      新目录未包含当前模型（{settings.model.fileName}），请选择要使用的模型或取消：
                    </div>
                    <code className={styles.pathCode}>{model.pendingFolderPreview.directory}</code>
                    {model.pendingFolderPreview.candidates.length > 0 ? (
                      <select
                        className={styles.modelSelect}
                        value={previewSelectedFile}
                        onChange={(e) => setPreviewSelectedFile(e.target.value)}
                      >
                        {model.pendingFolderPreview.candidates.map((c) => (
                          <option key={c.fileName} value={c.fileName}>
                            {c.displayName}
                          </option>
                        ))}
                      </select>
                    ) : (
                      <div className={styles.errorText}>该目录中未发现可用 .gguf 文件</div>
                    )}
                    <div className={styles.btnGroup}>
                      {model.pendingFolderPreview.candidates.length > 0 && (
                        <Button
                          className={styles.actionBtn}
                          onPress={() =>
                            onSendAction?.('model.confirmFolder', {
                              fileName: previewSelectedFile,
                            })
                          }
                        >
                          确认切换目录
                        </Button>
                      )}
                      <Button
                        className={styles.actionBtn}
                        onPress={() => onSendAction?.('model.cancelFolderPreview')}
                      >
                        取消
                      </Button>
                    </div>
                  </div>
                )}

                <div className={styles.divider} />

                <div className={styles.settingRowWrap}>
                  <div>
                    <div className={styles.settingLabel}>当前生效模型</div>
                    <div className={styles.settingHint}>
                      状态：{MODEL_STATE_LABELS[model.state] ?? model.state} · {model.fileName || '未选择'}
                    </div>
                  </div>
                </div>

                <div className={styles.originSection}>
                  <div className={styles.groupLabel}>候选模型</div>
                  <select
                    aria-label="选择 GGUF 模型"
                    className={styles.modelSelect}
                    value={pendingModelFile}
                    onChange={(e) => setPendingModelFile(e.target.value)}
                  >
                    {model.catalog.length === 0 && (
                      <option value={pendingModelFile}>{pendingModelFile || '无可用 GGUF'}</option>
                    )}
                    {model.catalog.map((item) => {
                      const sizeMb = item.sizeBytes / (1024 * 1024);
                      const sizeLabel =
                        sizeMb >= 1024
                          ? `${(sizeMb / 1024).toFixed(2)} GiB`
                          : `${sizeMb.toFixed(0)} MiB`;
                      const verifyTag =
                        item.verificationLevel === 'runtime_loaded'
                          ? ' · 已运行验证'
                          : item.verificationLevel === 'manifest_verified'
                            ? ' · 已校验清单'
                            : item.verificationLevel === 'header_valid'
                              ? ' · 仅文件头有效'
                              : ' · 无效';
                      return (
                        <option key={item.fileName} value={item.fileName}>
                          {item.displayName} ({sizeLabel}{verifyTag})
                        </option>
                      );
                    })}
                  </select>
                  <div className={styles.btnGroup}>
                    <Button
                      className={styles.actionBtn}
                      onPress={() => onSendAction?.('model.rescan')}
                    >
                      重新扫描
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      onPress={() =>
                        onSendAction?.('model.validate', { fileName: pendingModelFile })
                      }
                    >
                      校验所选模型
                    </Button>
                    <Button
                      className={styles.actionBtn}
                      isDisabled={
                        model.state === 'stopping' ||
                        (pendingModelFile === settings.model.fileName &&
                          (model.state === 'ready' || model.state === 'loading'))
                      }
                      onPress={() =>
                        onSendAction?.('model.load', { fileName: pendingModelFile })
                      }
                    >
                      {pendingModelFile !== settings.model.fileName
                        ? '应用并加载所选模型'
                        : '立即加载'}
                    </Button>
                    {model.state === 'ready' && (
                      <Button
                        className={styles.actionBtn}
                        onPress={() => onSendAction?.('model.unload', { mode: 'now' })}
                      >
                        立即释放模型
                      </Button>
                    )}
                    {model.state === 'loading' && (
                      <Button
                        className={styles.actionBtn}
                        onPress={() => onSendAction?.('model.unload', { mode: 'forceCancel' })}
                      >
                        取消加载并释放
                      </Button>
                    )}
                    {model.state === 'translating' && (
                      <>
                        <Button
                          className={styles.actionBtn}
                          onPress={() => onSendAction?.('model.unload', { mode: 'afterCurrent' })}
                        >
                          完成后释放
                        </Button>
                        <Button
                          className={styles.actionBtn}
                          onPress={() => onSendAction?.('model.unload', { mode: 'forceCancel' })}
                        >
                          取消并释放
                        </Button>
                      </>
                    )}
                    {model.state === 'stopping' && (
                      <Button className={styles.actionBtn} isDisabled>
                        正在释放显存…
                      </Button>
                    )}
                  </div>
                  {lastValidateResult && lastValidateResult.fileName === pendingModelFile && (
                    <div
                      className={lastValidateResult.ok ? styles.settingHint : styles.errorText}
                      role="status"
                    >
                      {lastValidateResult.ok
                        ? `校验通过（${lastValidateResult.fileName} · ${lastValidateResult.verificationLevel}）`
                        : lastValidateResult.errorMessage || `校验未通过（${lastValidateResult.fileName}）`}
                    </div>
                  )}
                </div>

                {(pendingModelFile !== settings.model.fileName ||
                  model.unloadAfterCurrent ||
                  (model.state === 'error' && model.hasPreviousValidModel)) && (
                  <div className={styles.settingRow}>
                    <div className={styles.btnGroup}>
                      {pendingModelFile !== settings.model.fileName && (
                        <>
                          <Button
                            className={styles.actionBtn}
                            onPress={() => setPendingModelFile(settings.model.fileName)}
                          >
                            取消
                          </Button>
                          <Button
                            className={styles.actionBtn}
                            onPress={() =>
                              onPatchSettings({ model: { fileName: pendingModelFile } })
                            }
                          >
                            {model.state === 'translating' ? '完成当前队列后切换' : '应用'}
                          </Button>
                        </>
                      )}
                      {model.unloadAfterCurrent && (
                        <Button
                          className={styles.actionBtn}
                          onPress={() => onSendAction?.('model.cancelSwitch')}
                        >
                          取消切换
                        </Button>
                      )}
                      {model.state === 'error' && model.hasPreviousValidModel && (
                        <Button
                          className={styles.actionBtn}
                          onPress={() => onSendAction?.('model.restorePrevious')}
                        >
                          恢复上一个可用模型
                        </Button>
                      )}
                    </div>
                  </div>
                )}

                <div className={styles.divider} />

                <RadioGroup
                  value={settings.model.deviceMode}
                  onChange={(val) =>
                    onPatchSettings({ model: { deviceMode: val as DeviceMode } })
                  }
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>推理设备</Label>
                  <div className={styles.radioRow}>
                    <Radio value="automatic" className={styles.radioItem}>
                      自动（优先 GPU）
                    </Radio>
                    <Radio value="gpu" className={styles.radioItem}>
                      强制 GPU
                    </Radio>
                    <Radio value="cpu" className={styles.radioItem}>
                      仅 CPU
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.divider} />

                <NumericSetting
                  label="空闲自动释放"
                  value={settings.model.idleUnloadSeconds}
                  min={10}
                  max={3600}
                  step={10}
                  unit="秒"
                  onChange={(idleUnloadSeconds) =>
                    onPatchSettings({ model: { idleUnloadSeconds } })
                  }
                />

                <NumericSetting
                  label="启动超时"
                  value={settings.model.startupTimeoutSeconds}
                  min={5}
                  max={180}
                  step={5}
                  unit="秒"
                  onChange={(startupTimeoutSeconds) =>
                    onPatchSettings({ model: { startupTimeoutSeconds } })
                  }
                />

                <NumericSetting
                  label="延迟加载"
                  value={settings.model.loadDelayMilliseconds}
                  min={0}
                  max={5000}
                  step={100}
                  unit="ms"
                  onChange={(loadDelayMilliseconds) =>
                    onPatchSettings({ model: { loadDelayMilliseconds } })
                  }
                />
              </div>
            </section>
          )}

          {section === 'localApi' && (
            <section className={styles.section} aria-label="本机 API 设置">
              <h2 className={styles.sectionTitle}>本机 API</h2>
              <div className={styles.card}>
                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>启用 OpenAI 兼容接口</div>
                    <div className={styles.settingHint}>
                      默认开启，仅监听 127.0.0.1；启动时不加载模型，收到翻译请求时按需加载 ·{' '}
                      {diagnostics.apiListening
                        ? `运行中 :${diagnostics.apiPort}`
                        : '当前未监听'}
                    </div>
                  </div>
                  <Switch
                    className={styles.switch}
                    isSelected={settings.localApi.enabled}
                    onChange={(enabled) => onPatchSettings({ localApi: { enabled } })}
                    aria-label="启用 OpenAI 兼容接口"
                  >
                    <span className={styles.switchTrack}>
                      <span className={styles.switchThumb} />
                    </span>
                  </Switch>
                </div>

                {diagnostics.apiError === 'port_busy' && (
                  <div className={styles.errorBox} role="alert">
                    本机 API 端口 {settings.localApi.port} 已被占用，请更换端口后重试。
                  </div>
                )}
                {diagnostics.apiError && diagnostics.apiError !== 'port_busy' && (
                  <div className={styles.errorBox} role="alert">
                    本机 API 启动失败：{diagnostics.apiError}
                  </div>
                )}

                <div className={styles.divider} />

                <div className={styles.settingRowWrap}>
                  <label className={styles.settingLabel} htmlFor="local-api-port-input">
                    监听端口
                  </label>
                  <div className={styles.btnGroup}>
                    <input
                      id="local-api-port-input"
                      type="text"
                      inputMode="numeric"
                      className={`${styles.numberInput} st-tabular`}
                      style={{
                        width: '88px',
                        border: '1px solid var(--st-color-stroke-subtle)',
                        borderRadius: 'var(--st-radius-control)',
                      }}
                      value={portInput}
                      onChange={(e) => {
                        const digits = e.target.value.replace(/[^\d]/g, '').slice(0, 5);
                        setPortInput(digits);
                        setPortError(null);
                      }}
                    />
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        const parsed = Number.parseInt(portInput, 10);
                        if (!Number.isInteger(parsed) || parsed < 1024 || parsed > 65535) {
                          setPortError('端口必须在 1024–65535 之间');
                          return;
                        }
                        setPortError(null);
                        onPatchSettings({ localApi: { port: parsed } });
                      }}
                    >
                      应用端口
                    </Button>
                  </div>
                </div>
                {portError && (
                  <div className={styles.errorText} role="alert">
                    {portError}
                  </div>
                )}

                <div>
                  <NumericSetting
                    label="最大排队请求数"
                    value={settings.localApi.maxQueuedApiRequests}
                    min={1}
                    max={12}
                    step={1}
                    onChange={(maxQueuedApiRequests) =>
                      onPatchSettings({ localApi: { maxQueuedApiRequests } })
                    }
                  />
                  <div className={styles.settingHint}>最大 12（总队列上限 16）</div>
                </div>

                <NumericSetting
                  label="每秒请求速率"
                  value={settings.localApi.requestsPerSecond}
                  min={1}
                  max={60}
                  step={1}
                  unit="req/s"
                  onChange={(requestsPerSecond) =>
                    onPatchSettings({ localApi: { requestsPerSecond } })
                  }
                />

                <div className={styles.divider} />

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>API Key</div>
                    <code className={styles.pathCode}>
                      {diagnostics.maskedApiKey || '首次开启后自动生成'}
                    </code>
                  </div>
                  <div className={styles.btnGroup}>
                    <Button
                      className={styles.actionBtn}
                      isDisabled={!diagnostics.maskedApiKey}
                      onPress={() => {
                        if (onCopyApiKey) {
                          onCopyApiKey((ev) => {
                            if (ev.ok) {
                              setCopiedKey(true);
                              if (copyTimerRef.current !== null)
                                window.clearTimeout(copyTimerRef.current);
                              copyTimerRef.current = window.setTimeout(
                                () => setCopiedKey(false),
                                1200,
                              );
                            }
                          });
                        }
                      }}
                    >
                      <Icon name={copiedKey ? 'check' : 'copy'} size={12} />
                      <span>{copiedKey ? '已复制' : '复制密钥'}</span>
                    </Button>
                    {!confirmRotateKey ? (
                      <Button
                        className={styles.actionBtn}
                        onPress={() => setConfirmRotateKey(true)}
                      >
                        重新生成
                      </Button>
                    ) : (
                      <>
                        <Button
                          className={styles.actionBtn}
                          onPress={() => {
                            setConfirmRotateKey(false);
                            onRotateApiKey?.();
                          }}
                        >
                          确认重新生成
                        </Button>
                        <Button
                          className={styles.actionBtn}
                          onPress={() => setConfirmRotateKey(false)}
                        >
                          取消
                        </Button>
                      </>
                    )}
                  </div>
                </div>
                {confirmRotateKey && (
                  <div className={styles.settingHint} role="status">
                    重新生成后现有客户端需更新密钥。
                  </div>
                )}
                {lastRotateKeyResult && (
                  <div
                    className={lastRotateKeyResult.ok ? styles.settingHint : styles.errorText}
                    role="status"
                  >
                    {lastRotateKeyResult.ok
                      ? '密钥已轮换，请更新外部客户端配置。'
                      : lastRotateKeyResult.errorMessage || '密钥轮换失败。'}
                  </div>
                )}

                <div className={styles.divider} />

                {(() => {
                  const baseUrl = `http://127.0.0.1:${settings.localApi.port}/v1`;
                  const immersiveUrl = `${baseUrl}/chat/completions`;
                  const modelId =
                    model.activeModelId || model.fileName.replace(/\.gguf$/i, '');
                  const connSummary = [
                    `Base URL: ${baseUrl}`,
                    `沉浸式翻译自定义 URL: ${immersiveUrl}`,
                    `自定义模型: ${modelId}`,
                  ].join('\n');

                  return (
                    <div className={styles.connBox}>
                      <div className={styles.settingRow}>
                        <div className={styles.groupLabel}>客户端接入信息</div>
                        <Button
                          className={styles.actionBtn}
                          onPress={() => {
                            onCopyText?.(connSummary);
                            setCopiedConnInfo(true);
                            if (copyTimerRef.current !== null) window.clearTimeout(copyTimerRef.current);
                            copyTimerRef.current = window.setTimeout(() => setCopiedConnInfo(false), 1200);
                          }}
                        >
                          <Icon name={copiedConnInfo ? 'check' : 'copy'} size={12} />
                          <span>{copiedConnInfo ? '已复制' : '复制接入信息'}</span>
                        </Button>
                      </div>
                      <div className={styles.connMeta}>
                        <div>
                          <span className={styles.unitHint}>Base URL：</span>
                          <code className={styles.pathCode}>{baseUrl}</code>
                        </div>
                        <div>
                          <span className={styles.unitHint}>沉浸式翻译 URL：</span>
                          <code className={styles.pathCode}>{immersiveUrl}</code>
                        </div>
                        <div>
                          <span className={styles.unitHint}>当前模型 ID：</span>
                          <code className={styles.pathCode}>{modelId || '未选择'}</code>
                        </div>
                      </div>
                    </div>
                  );
                })()}

                <div className={styles.divider} />

                <div className={styles.originSection}>
                  <div className={styles.groupLabel}>允许的浏览器来源（Allowed Origins）</div>
                  <div className={styles.settingHint}>
                    支持浏览器扩展或本地页面来源，禁止通配符 *
                  </div>
                  <div className={styles.originAddRow}>
                    <input
                      type="text"
                      className={styles.originInput}
                      aria-label="新增允许的来源"
                      placeholder="例如 chrome-extension://... 或 http://localhost:3000"
                      value={newOrigin}
                      onChange={(e) => {
                        setNewOrigin(e.target.value);
                        setOriginError(null);
                      }}
                    />
                    <Button
                      className={styles.actionBtn}
                      onPress={() => {
                        const trimmed = newOrigin.trim();
                        if (!trimmed) return;
                        if (trimmed.includes('*') || !/^[a-zA-Z][a-zA-Z0-9+.-]*:\/\/[^/\s]+$/.test(trimmed)) {
                          setOriginError('请输入有效的 Origin（如 http://localhost:3000），不可包含 *');
                          return;
                        }
                        if (settings.localApi.allowedOrigins.includes(trimmed)) {
                          setOriginError('该来源已在列表中');
                          return;
                        }
                        onPatchSettings({
                          localApi: {
                            allowedOrigins: [...settings.localApi.allowedOrigins, trimmed],
                          },
                        });
                        setNewOrigin('');
                      }}
                    >
                      添加
                    </Button>
                  </div>
                  {originError && (
                    <div className={styles.errorText} role="alert">
                      {originError}
                    </div>
                  )}
                  {settings.localApi.allowedOrigins.length > 0 && (
                    <ul className={styles.originList}>
                      {settings.localApi.allowedOrigins.map((origin) => (
                        <li key={origin} className={styles.originItem}>
                          <code className={styles.pathCode}>{origin}</code>
                          <Button
                            className={styles.removeBtn}
                            aria-label={`移除来源 ${origin}`}
                            onPress={() =>
                              onPatchSettings({
                                localApi: {
                                  allowedOrigins: settings.localApi.allowedOrigins.filter(
                                    (o) => o !== origin,
                                  ),
                                },
                              })
                            }
                          >
                            移除
                          </Button>
                        </li>
                      ))}
                    </ul>
                  )}
                </div>
              </div>
            </section>
          )}

          {section === 'appearance' && (
            <section className={styles.section} aria-label="外观设置">
              <h2 className={styles.sectionTitle}>外观</h2>
              <div className={styles.card}>
                <RadioGroup
                  value={settings.window.theme}
                  onChange={(val) => onPatchSettings({ window: { theme: val as ThemeMode } })}
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>主题模式</Label>
                  <div className={styles.radioRow}>
                    <Radio value="system" className={styles.radioItem}>
                      跟随系统
                    </Radio>
                    <Radio value="light" className={styles.radioItem}>
                      浅色
                    </Radio>
                    <Radio value="dark" className={styles.radioItem}>
                      深色
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.divider} />

                <RadioGroup
                  value={settings.window.accent}
                  onChange={(val) => onPatchSettings({ window: { accent: val as AccentMode } })}
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>强调色</Label>
                  <div className={styles.radioRow}>
                    <Radio value="brand" className={styles.radioItem}>
                      品牌靛蓝
                    </Radio>
                    <Radio value="system" className={styles.radioItem}>
                      跟随 Windows 强调色
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.divider} />

                <RadioGroup
                  value={settings.window.material}
                  onChange={(val) =>
                    onPatchSettings({ window: { material: val as MaterialMode } })
                  }
                  className={styles.radioGroup}
                >
                  <Label className={styles.groupLabel}>窗口材质</Label>
                  <div className={styles.radioRow}>
                    <Radio value="auto" className={styles.radioItem}>
                      自动（Mica）
                    </Radio>
                    <Radio value="solid" className={styles.radioItem}>
                      纯色底面
                    </Radio>
                  </div>
                </RadioGroup>

                <div className={styles.divider} />

                <div className={styles.settingRow}>
                  <div>
                    <div className={styles.settingLabel}>减少动画</div>
                    <div className={styles.settingHint}>取消位移与缩放，仅保留短时淡入淡出</div>
                  </div>
                  <Switch
                    className={styles.switch}
                    isSelected={settings.window.reduceMotion}
                    onChange={(reduceMotion) => onPatchSettings({ window: { reduceMotion } })}
                    aria-label="减少动画"
                  >
                    <span className={styles.switchTrack}>
                      <span className={styles.switchThumb} />
                    </span>
                  </Switch>
                </div>
              </div>
            </section>
          )}

          {section === 'diagnostics' && (
            <DiagnosticsPage
              diagnostics={diagnostics}
              model={model}
              onCopyDiagnostics={onCopyDiagnostics}
              onOpenLogDir={() => onSendAction?.('diagnostics.openLogDir')}
              onCleanupLogs={() => onSendAction?.('diagnostics.cleanupLogs')}
              onRefreshLogs={() => onSendAction?.('diagnostics.refreshLogs')}
              onRunOcrSelfTest={() => onSendAction?.('diagnostics.runOcrSelfTest')}
            />
          )}
        </div>
      </main>
    </div>
  );
}

export default SettingsPage;
