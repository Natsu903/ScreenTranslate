import { useEffect, useState } from 'react';
import { Button, Dialog, DialogTrigger, Popover } from 'react-aria-components';
import type { ModelLifecycleState, ModelSnapshot } from '../bridge/protocol';
import { Icon } from './Icon';
import styles from './ModelStatusChip.module.css';

interface ModelStatusChipProps {
  model: ModelSnapshot;
  onLoad: () => void;
  onUnload: (
    mode: 'now' | 'afterCurrent' | 'forceCancel' | 'keepLoaded' | 'pause',
    value?: boolean,
  ) => void;
  onCopyPath: (path: string) => void;
  onOpenSettings: () => void;
}

const STATE_LABELS: Record<ModelLifecycleState, string> = {
  unloaded: '未加载',
  loading: '加载中',
  ready: '就绪',
  translating: '翻译中',
  stopping: '正在释放',
  paused: '已暂停',
  error: '故障',
};

function shortModelName(fileName: string): string {
  if (!fileName) return '未选择模型';
  if (fileName.includes('1.8B')) return '1.8B';
  if (fileName.includes('7B')) return '7B';
  return fileName.replace(/\.gguf$/i, '').slice(0, 14);
}

export function ModelStatusChip({
  model,
  onLoad,
  onUnload,
  onCopyPath,
  onOpenSettings,
}: ModelStatusChipProps) {
  const [elapsedMs, setElapsedMs] = useState(model.loadElapsedMs ?? 0);
  const [idleRemaining, setIdleRemaining] = useState<number | null>(model.idleRemainingSeconds);
  const [copiedPath, setCopiedPath] = useState(false);
  const [confirmForceCancel, setConfirmForceCancel] = useState(false);

  const isPauseAutoLoad = Boolean(model.pauseAutoLoad ?? model.state === 'paused');

  // Monotonic loading timer stopped when document is hidden (C11)
  useEffect(() => {
    if (model.state !== 'loading') {
      setElapsedMs(model.loadElapsedMs ?? 0);
      return;
    }
    const start = performance.now() - (model.loadElapsedMs ?? 0);
    let id: number | null = null;
    const startTick = () => {
      if (id !== null || document.visibilityState === 'hidden') return;
      id = window.setInterval(() => {
        setElapsedMs(Math.max(0, Math.round(performance.now() - start)));
      }, 100);
    };
    const stopTick = () => {
      if (id !== null) {
        window.clearInterval(id);
        id = null;
      }
    };
    const onVis = () => {
      if (document.visibilityState === 'hidden') stopTick();
      else {
        setElapsedMs(Math.max(0, Math.round(performance.now() - start)));
        startTick();
      }
    };
    startTick();
    document.addEventListener('visibilitychange', onVis);
    return () => {
      stopTick();
      document.removeEventListener('visibilitychange', onVis);
    };
  }, [model.state, model.loadElapsedMs]);

  // Monotonic idle countdown anchored to snapshotTimeMs so route switches do not reset it (C11)
  useEffect(() => {
    if (model.state !== 'ready' || model.keepLoaded || model.idleRemainingSeconds === null) {
      setIdleRemaining(model.idleRemainingSeconds);
      return;
    }
    const initial = model.idleRemainingSeconds;
    const anchor =
      typeof model.snapshotTimeMs === 'number' && model.snapshotTimeMs > 0
        ? model.snapshotTimeMs
        : Date.now();
    const computeRemaining = () => {
      const elapsedSec = Math.floor(Math.max(0, Date.now() - anchor) / 1000);
      return Math.max(0, initial - elapsedSec);
    };
    setIdleRemaining(computeRemaining());

    let id: number | null = null;
    const update = () => {
      setIdleRemaining(computeRemaining());
    };
    const startTick = () => {
      if (id !== null || document.visibilityState === 'hidden') return;
      id = window.setInterval(update, 1000);
    };
    const stopTick = () => {
      if (id !== null) {
        window.clearInterval(id);
        id = null;
      }
    };
    const onVis = () => {
      if (document.visibilityState === 'hidden') stopTick();
      else {
        update();
        startTick();
      }
    };
    startTick();
    document.addEventListener('visibilitychange', onVis);
    return () => {
      stopTick();
      document.removeEventListener('visibilitychange', onVis);
    };
  }, [model.state, model.keepLoaded, model.idleRemainingSeconds, model.snapshotTimeMs]);

  const activeCount = model.activeCount ?? (model.state === 'translating' ? 1 : 0);
  const queuedCount = model.queuedCount ?? 0;

  const titleTooltip =
    model.state === 'ready' && idleRemaining !== null && !model.keepLoaded
      ? `空闲 ${idleRemaining} s 后释放`
      : model.cpuFallbackActive
        ? '当前以 CPU 回退模式运行'
        : model.errorMessage ?? undefined;

  const stateText =
    model.state === 'loading'
      ? `${model.loadStage || STATE_LABELS.loading} ${(elapsedMs / 1000).toFixed(1)}s`
      : model.state === 'ready' && idleRemaining !== null && !model.keepLoaded
        ? `${STATE_LABELS.ready} · ${idleRemaining}s`
        : model.state === 'translating' && queuedCount > 0
          ? `${STATE_LABELS.translating} (+${queuedCount})`
          : STATE_LABELS[model.state];

  const handleCopyPath = () => {
    if (!model.resolvedPath) return;
    onCopyPath(model.resolvedPath);
    setCopiedPath(true);
    window.setTimeout(() => setCopiedPath(false), 1200);
  };

  return (
    <DialogTrigger onOpenChange={(open) => { if (!open) setConfirmForceCancel(false); }}>
      <Button
        className={styles.chip}
        aria-label={`模型状态：${shortModelName(model.fileName)} · ${stateText}`}
        data-state={model.state}
      >
        {model.state === 'error' ? (
          <Icon name="warning" size={12} className={styles.errorIcon} />
        ) : (
          <span className={styles.dot} data-state={model.state} aria-hidden="true" />
        )}
        <span className={styles.label} title={titleTooltip}>
          {shortModelName(model.fileName)} · <span className="st-tabular">{stateText}</span>
          {model.cpuFallbackActive ? ' · CPU' : ''}
        </span>
      </Button>
      <Popover className={styles.popover} placement="bottom end">
        <Dialog className={styles.dialog} aria-label="模型控制菜单">
          {({ close }) => (
            <div className={styles.menuBody}>
              <div className={styles.pathSection}>
                <div className={styles.pathHeader}>
                  <span className={styles.pathTitle}>当前模型路径</span>
                  <Button
                    className={styles.copyPathBtn}
                    onPress={handleCopyPath}
                    isDisabled={!model.resolvedPath}
                  >
                    <Icon name={copiedPath ? 'check' : 'copy'} size={12} />
                    <span>{copiedPath ? '已复制' : '复制路径'}</span>
                  </Button>
                </div>
                <div className={styles.pathValue} title={model.resolvedPath || '未解析'}>
                  {model.resolvedPath || '暂无可用模型路径'}
                </div>
              </div>

              <div className={styles.divider} />

              <div className={styles.actions}>
                {(model.state === 'unloaded' || model.state === 'paused' || model.state === 'error') && (
                  <Button
                    className={styles.menuItem}
                    onPress={() => {
                      onLoad();
                      close();
                    }}
                  >
                    <Icon name="play" size={13} />
                    <span>立即加载模型</span>
                  </Button>
                )}

                {model.state === 'loading' && (
                  <Button
                    className={styles.menuItem}
                    onPress={() => {
                      onUnload('forceCancel');
                      close();
                    }}
                  >
                    <Icon name="stop" size={13} />
                    <span>取消加载并释放</span>
                  </Button>
                )}

                {model.state === 'ready' && (
                  <Button
                    className={styles.menuItem}
                    onPress={() => {
                      onUnload('now');
                      close();
                    }}
                  >
                    <Icon name="stop" size={13} />
                    <span>立即释放模型</span>
                  </Button>
                )}

                {model.state === 'stopping' && (
                  <Button className={styles.menuItem} isDisabled>
                    <Icon name="stop" size={13} />
                    <span>正在释放显存…</span>
                  </Button>
                )}

                {model.state === 'translating' && (
                  <>
                    <Button
                      className={styles.menuItem}
                      onPress={() => {
                        onUnload('afterCurrent');
                        close();
                      }}
                    >
                      <Icon name="check" size={13} />
                      <span>完成现有任务后释放</span>
                    </Button>
                    {!confirmForceCancel ? (
                      <Button
                        className={styles.menuItem}
                        onPress={() => setConfirmForceCancel(true)}
                      >
                        <Icon name="stop" size={13} />
                        <span>取消任务并释放</span>
                      </Button>
                    ) : (
                      <Button
                        className={styles.menuItem}
                        onPress={() => {
                          setConfirmForceCancel(false);
                          onUnload('forceCancel');
                          close();
                        }}
                      >
                        <Icon name="warning" size={13} />
                        <span>
                          确认取消（运行 {activeCount} / 排队 {queuedCount}）并释放
                        </span>
                      </Button>
                    )}
                  </>
                )}

                <Button
                  className={styles.menuItem}
                  onPress={() => {
                    onUnload('keepLoaded', !model.keepLoaded);
                    close();
                  }}
                >
                  <Icon name="pin" size={13} />
                  <span>{model.keepLoaded ? '取消本次保持加载' : '本次保持加载'}</span>
                </Button>

                <Button
                  className={styles.menuItem}
                  onPress={() => {
                    onUnload('pause', !isPauseAutoLoad);
                    close();
                  }}
                >
                  <Icon name={isPauseAutoLoad ? 'play' : 'pause'} size={13} />
                  <span>{isPauseAutoLoad ? '恢复自动加载' : '暂停自动加载'}</span>
                </Button>

                <div className={styles.divider} />

                <Button
                  className={styles.menuItem}
                  onPress={() => {
                    close();
                    onOpenSettings();
                  }}
                >
                  <Icon name="settings" size={13} />
                  <span>进入模型与性能设置</span>
                </Button>
              </div>
            </div>
          )}
        </Dialog>
      </Popover>
    </DialogTrigger>
  );
}
