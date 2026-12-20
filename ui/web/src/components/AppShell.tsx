import { lazy, Suspense, useEffect } from 'react';
import { Button } from 'react-aria-components';
import { bridgeStore, useBridgeState } from '../bridge/bridgeStore';
import { normalizeSourceLanguage, normalizeTargetLanguage } from '../bridge/protocol';
import { ActionBar } from './ActionBar';
import { Toolbar } from './Toolbar';
import { TranslatorCard } from './TranslatorCard';
import styles from './AppShell.module.css';

const LazySettingsPage = lazy(() => import('./SettingsPage'));
const LazyDiagnosticsPage = lazy(() => import('./DiagnosticsPage'));

export function AppShell() {
  const ui = useBridgeState();
  const snapshot = ui.snapshot;

  useEffect(() => {
    bridgeStore.init();
    const raf = window.requestAnimationFrame(() => {
      bridgeStore.markUiReady();
    });
    return () => window.cancelAnimationFrame(raf);
  }, []);

  // Sync theme, material, reduceMotion, and optional system accent to :root
  useEffect(() => {
    if (!snapshot) return;
    const root = document.documentElement;
    const { theme, material, reduceMotion, accent } = snapshot.settings.window;
    root.setAttribute('data-theme', theme);
    root.setAttribute('data-material', material);
    root.setAttribute(
      'data-reduce-motion',
      reduceMotion || snapshot.systemReduceMotion ? 'true' : 'false',
    );
    root.setAttribute('data-high-contrast', snapshot.highContrast ? 'true' : 'false');
    if (accent === 'system' && snapshot.systemAccentHex) {
      root.style.setProperty('--st-color-accent', snapshot.systemAccentHex);
      root.style.setProperty(
        '--st-color-accent-hover',
        `color-mix(in srgb, ${snapshot.systemAccentHex} 88%, black)`,
      );
      root.style.setProperty(
        '--st-color-accent-pressed',
        `color-mix(in srgb, ${snapshot.systemAccentHex} 76%, black)`,
      );
    } else {
      root.style.removeProperty('--st-color-accent');
      root.style.removeProperty('--st-color-accent-hover');
      root.style.removeProperty('--st-color-accent-pressed');
    }
  }, [snapshot]);

  if (!snapshot) {
    return (
      <div className={styles.shell}>
        <div className={styles.connectionCard} role="status" aria-live="polite">
          {ui.hostMissing ? (
            <>
              <h2 className={styles.connectionTitle}>未连接到本地宿主服务</h2>
              <p className={styles.connectionDesc}>
                此界面需要通过 ScreenTranslate 桌面客户端启动，独立浏览器预览不会加载模拟译文。
              </p>
            </>
          ) : ui.handshakeTimedOut ? (
            <>
              <h2 className={styles.connectionTitle}>连接本地翻译服务超时</h2>
              <p className={styles.connectionDesc}>
                宿主服务尚未响应，您可以点击重试重新建立连接。
              </p>
              <Button
                className={styles.retryBtn}
                onPress={() => bridgeStore.retryConnect()}
              >
                重新连接
              </Button>
            </>
          ) : (
            <>
              <h2 className={styles.connectionTitle}>正在连接本地翻译服务…</h2>
              <p className={styles.connectionDesc}>正在同步当前模型与设置状态。</p>
            </>
          )}
        </div>
      </div>
    );
  }

  const { settings, model, translation, draft, diagnostics } = snapshot;

  const handleSwapLanguages = () => {
    const src = normalizeSourceLanguage(draft.sourceLang);
    const tgt = normalizeTargetLanguage(draft.targetLang);
    if (src === '自动检测') return;
    bridgeStore.updateDraft(
      {
        sourceLang: tgt,
        targetLang: src,
      },
      true,
    );
  };

  return (
    <div className={styles.shell}>
      {snapshot.settingsWarning && (
        <div className={styles.warningBanner} role="status">
          <span>{snapshot.settingsWarning.message}</span>
        </div>
      )}

      {ui.lastOperationError && (
        <div className={styles.errorBanner} role="alert">
          <span>{ui.lastOperationError}</span>
          <Button
            className={styles.dismissBtn}
            onPress={() => bridgeStore.clearOperationError()}
            aria-label="关闭提示"
          >
            关闭
          </Button>
        </div>
      )}

      {ui.route === 'translator' && (
        <div
          key="translator"
          className={
            ui.routeDirection === 'back' ? `${styles.view} ${styles.enterBack}` : styles.view
          }
        >
          <Toolbar
            sourceLang={draft.sourceLang}
            targetLang={draft.targetLang}
            model={model}
            onChangeSource={(sourceLang) => bridgeStore.updateDraft({ sourceLang }, true)}
            onChangeTarget={(targetLang) => bridgeStore.updateDraft({ targetLang }, true)}
            onSwapLanguages={handleSwapLanguages}
            onModelLoad={() => bridgeStore.send('model.load', {})}
            onModelUnload={(mode, value) =>
              bridgeStore.send('model.unload', { mode, ...(value !== undefined ? { value } : {}) })
            }
            onCopyPath={(text) => bridgeStore.send('clipboard.write', { text })}
            onOpenModelSettings={() => bridgeStore.navigate('settings', 'model')}
            onOpenSettings={() => bridgeStore.navigate('settings', 'general')}
            onTriggerScreenshot={() => bridgeStore.send('screenshot.capture', {})}
          />

          <TranslatorCard
            sourceText={draft.sourceText}
            cursorStart={draft.cursorStart}
            cursorEnd={draft.cursorEnd}
            draftError={ui.draftError}
            previousDraftAvailable={Boolean(ui.previousDraftBackup)}
            model={model}
            translation={translation}
            onChangeText={(sourceText, cursorStart, cursorEnd) =>
              bridgeStore.updateDraft({ sourceText, cursorStart, cursorEnd })
            }
            onClear={() => bridgeStore.clearSession()}
            onUndoDraft={() => bridgeStore.restorePreviousDraft()}
            onDismissUndoDraft={() => bridgeStore.dismissPreviousDraftBackup()}
            onSubmit={() => bridgeStore.submitTranslation()}
            onCopyResult={(text, onResult) => {
              if (onResult) {
                bridgeStore.clipboardWriteWithAck(text, onResult);
              } else {
                bridgeStore.send('clipboard.write', { text });
              }
            }}
            onClipboardWriteWithAck={(text, onResult) =>
              bridgeStore.clipboardWriteWithAck(text, onResult)
            }
            onSplitRetranslate={() => bridgeStore.submitTranslation(true)}
            onPickFolder={() => bridgeStore.send('dialog.pickFolder', {})}
            onRescanModels={() => bridgeStore.send('model.rescan', {})}
            onOpenSettings={() => bridgeStore.navigate('settings', 'model')}
          />

          <ActionBar
            dragToTranslate={settings.selection.dragToTranslate}
            hoverToTranslate={settings.selection.hoverToTranslate}
            apiListening={diagnostics.apiListening}
            apiState={diagnostics.apiState}
            apiPort={diagnostics.apiPort}
            isTranslating={translation.status === 'running'}
            canSubmit={draft.sourceText.trim().length > 0 && !ui.draftError}
            onToggleDrag={(dragToTranslate) =>
              bridgeStore.patchSettings({ selection: { dragToTranslate } })
            }
            onToggleHover={(hoverToTranslate) =>
              bridgeStore.patchSettings({ selection: { hoverToTranslate } })
            }
            onSubmit={() => bridgeStore.submitTranslation()}
            onCancel={() => bridgeStore.cancelTranslation()}
            onOpenApiSettings={() => bridgeStore.navigate('settings', 'localApi')}
          />
        </div>
      )}

      {ui.route === 'settings' && (
        <div key="settings" className={`${styles.view} ${styles.enterForward}`}>
          <Suspense fallback={<div className={styles.loadingFallback}>正在加载设置…</div>}>
            <LazySettingsPage
              section={ui.settingsSection}
              settings={settings}
              model={model}
              diagnostics={diagnostics}
              startupStatus={snapshot.startupStatus}
              hotkeyStatus={snapshot.hotkeyStatus}
              lastValidateResult={ui.lastValidateResult}
              lastRotateKeyResult={ui.lastRotateKeyResult}
              onSelectSection={(sec) => bridgeStore.setSettingsSection(sec)}
              onBack={() => bridgeStore.navigate('translator')}
              onPatchSettings={(patch) => bridgeStore.patchSettings(patch)}
              onPickFolder={() => bridgeStore.send('dialog.pickFolder', {})}
              onCopyDiagnostics={(text, onResult) => {
                if (onResult) {
                  bridgeStore.clipboardWriteWithAck(text, onResult);
                } else {
                  bridgeStore.send('clipboard.write', { text });
                }
              }}
              onCopyApiKey={(onResult) => {
                if (onResult) {
                  bridgeStore.apiCopyKeyWithAck(onResult);
                } else {
                  bridgeStore.send('api.copyKey', {});
                }
              }}
              onRotateApiKey={() => bridgeStore.send('api.rotateKey', {})}
              onCopyText={(text) => bridgeStore.send('clipboard.write', { text })}
              onSendAction={(type, payload) => bridgeStore.send(type, payload ?? {})}
            />
          </Suspense>
        </div>
      )}

      {ui.route === 'diagnostics' && (
        <div key="diagnostics" className={`${styles.view} ${styles.enterForward}`}>
          <Suspense fallback={<div className={styles.loadingFallback}>正在加载诊断…</div>}>
            <LazyDiagnosticsPage
              diagnostics={diagnostics}
              model={model}
              onCopyDiagnostics={(text, onResult) => {
                if (onResult) {
                  bridgeStore.clipboardWriteWithAck(text, onResult);
                } else {
                  bridgeStore.send('clipboard.write', { text });
                }
              }}
              onOpenLogDir={() => bridgeStore.send('diagnostics.openLogDir', {})}
              onCleanupLogs={() => bridgeStore.send('diagnostics.cleanupLogs', {})}
              onRefreshLogs={() => bridgeStore.send('diagnostics.refreshLogs', {})}
              onRunOcrSelfTest={() => bridgeStore.send('diagnostics.runOcrSelfTest', {})}
              onBack={() => bridgeStore.navigate('translator')}
            />
          </Suspense>
        </div>
      )}
    </div>
  );
}
