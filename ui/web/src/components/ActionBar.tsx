import { Button, Switch } from 'react-aria-components';
import type { LocalApiState } from '../bridge/protocol';
import { Icon } from './Icon';
import styles from './ActionBar.module.css';

interface ActionBarProps {
  dragToTranslate: boolean;
  hoverToTranslate: boolean;
  apiListening: boolean;
  apiState?: LocalApiState;
  apiPort: number;
  isTranslating: boolean;
  canSubmit: boolean;
  onToggleDrag: (enabled: boolean) => void;
  onToggleHover: (enabled: boolean) => void;
  onSubmit: () => void;
  onCancel: () => void;
  onOpenApiSettings: () => void;
}

export function ActionBar({
  dragToTranslate,
  hoverToTranslate,
  apiListening,
  apiState,
  apiPort,
  isTranslating,
  canSubmit,
  onToggleDrag,
  onToggleHover,
  onSubmit,
  onCancel,
  onOpenApiSettings,
}: ActionBarProps) {
  const effectiveApiState: LocalApiState =
    apiState ?? (apiListening ? 'listening' : 'disabled');
  const apiDotClass =
    effectiveApiState === 'listening'
      ? `${styles.apiDot} ${styles.apiOn}`
      : effectiveApiState === 'failed'
        ? `${styles.apiDot} ${styles.apiError}`
        : effectiveApiState === 'starting'
          ? `${styles.apiDot} ${styles.apiStarting}`
          : styles.apiDot;
  const apiLabel =
    effectiveApiState === 'listening'
      ? `本机 API :${apiPort}`
      : effectiveApiState === 'starting'
        ? '本机 API 启动中…'
        : effectiveApiState === 'failed'
          ? '本机 API 异常'
          : '本机 API 已关闭';
  return (
    <footer className={styles.bar}>
      <div className={styles.toggles}>
        <Switch
          className={styles.switch}
          isSelected={dragToTranslate}
          onChange={onToggleDrag}
        >
          <span className={styles.switchTrack} aria-hidden="true">
            <span className={styles.switchThumb} />
          </span>
          <span className={styles.switchLabel}>拖选翻译</span>
        </Switch>

        <Switch
          className={styles.switch}
          isSelected={hoverToTranslate}
          onChange={onToggleHover}
        >
          <span className={styles.switchTrack} aria-hidden="true">
            <span className={styles.switchThumb} />
          </span>
          <span className={styles.switchLabel}>悬停取词</span>
        </Switch>

        <Button className={styles.apiChip} onPress={onOpenApiSettings}>
          <span className={apiDotClass} aria-hidden="true" />
          <span className="st-tabular">{apiLabel}</span>
        </Button>
      </div>

      <Button
        className={isTranslating ? `${styles.primaryBtn} ${styles.stopBtn}` : styles.primaryBtn}
        isDisabled={!isTranslating && !canSubmit}
        onPress={isTranslating ? onCancel : onSubmit}
      >
        <Icon name={isTranslating ? 'stop' : 'translate'} size={14} />
        <span>{isTranslating ? '停止' : '翻译'}</span>
        {!isTranslating && <kbd className={styles.shortcut}>Ctrl+⏎</kbd>}
      </Button>
    </footer>
  );
}
