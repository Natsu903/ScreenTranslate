import { Button } from 'react-aria-components';
import { Icon } from './Icon';
import styles from './ModelSetupCard.module.css';

interface ModelSetupCardProps {
  resolvedDirectory: string;
  errorMessage: string | null;
  onPickFolder: () => void;
  onRescan?: () => void;
  onOpenSettings: () => void;
}

export function ModelSetupCard({
  resolvedDirectory,
  errorMessage,
  onPickFolder,
  onRescan,
  onOpenSettings,
}: ModelSetupCardProps) {
  return (
    <div className={styles.card} role="region" aria-label="模型引导">
      <div className={styles.iconWrap}>
        <Icon name="folder" size={22} />
      </div>
      <h3 className={styles.title}>未检测到可用翻译模型</h3>
      <p className={styles.desc}>
        {errorMessage ?? '请选择包含 GGUF 模型文件的文件夹，或重新扫描当前模型目录。'}
      </p>
      <div className={styles.pathBox}>
        <span className={styles.pathLabel}>当前扫描路径：</span>
        <code className={styles.pathText}>{resolvedDirectory || '（未配置）'}</code>
      </div>
      <div className={styles.actions}>
        <Button className={styles.primaryBtn} onPress={onPickFolder}>
          选择模型文件夹
        </Button>
        {onRescan && (
          <Button className={styles.secondaryBtn} onPress={onRescan}>
            重新扫描
          </Button>
        )}
        <Button className={styles.secondaryBtn} onPress={onOpenSettings}>
          模型设置
        </Button>
      </div>
    </div>
  );
}
