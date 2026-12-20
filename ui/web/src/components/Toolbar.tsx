import { Button } from 'react-aria-components';
import type { ModelSnapshot } from '../bridge/protocol';
import { Icon } from './Icon';
import { LanguagePill } from './LanguagePill';
import { ModelStatusChip } from './ModelStatusChip';
import styles from './Toolbar.module.css';

interface ToolbarProps {
  sourceLang: string;
  targetLang: string;
  model: ModelSnapshot;
  onChangeSource: (lang: string) => void;
  onChangeTarget: (lang: string) => void;
  onSwapLanguages: () => void;
  onModelLoad: () => void;
  onModelUnload: (
    mode: 'now' | 'afterCurrent' | 'forceCancel' | 'keepLoaded' | 'pause',
    value?: boolean,
  ) => void;
  onCopyPath: (path: string) => void;
  onOpenModelSettings: () => void;
  onOpenSettings: () => void;
  onTriggerScreenshot?: () => void;
}

export function Toolbar({
  sourceLang,
  targetLang,
  model,
  onChangeSource,
  onChangeTarget,
  onSwapLanguages,
  onModelLoad,
  onModelUnload,
  onCopyPath,
  onOpenModelSettings,
  onOpenSettings,
  onTriggerScreenshot,
}: ToolbarProps) {
  return (
    <header className={styles.toolbar}>
      <LanguagePill
        sourceLang={sourceLang}
        targetLang={targetLang}
        onChangeSource={onChangeSource}
        onChangeTarget={onChangeTarget}
        onSwap={onSwapLanguages}
      />
      <div className={styles.rightGroup}>
        <ModelStatusChip
          model={model}
          onLoad={onModelLoad}
          onUnload={onModelUnload}
          onCopyPath={onCopyPath}
          onOpenSettings={onOpenModelSettings}
        />
        <Button
          className={styles.iconButton}
          aria-label="截屏翻译"
          onPress={onTriggerScreenshot}
        >
          <Icon name="screenshot" size={15} />
          <span className={styles.btnLabel}>截图</span>
        </Button>
        <Button
          className={styles.iconButton}
          aria-label="打开设置"
          onPress={onOpenSettings}
        >
          <Icon name="settings" size={15} />
        </Button>
      </div>
    </header>
  );
}
