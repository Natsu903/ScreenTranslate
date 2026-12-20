import { useEffect, useLayoutEffect, useRef, useState, type KeyboardEvent } from 'react';
import { Button } from 'react-aria-components';
import { bridgeStore, type ClipboardResultEvent } from '../bridge/bridgeStore';
import {
  getUtf8ByteLength,
  MAX_TEXT_BYTES,
  type ModelSnapshot,
  type TranslationTaskSnapshot,
} from '../bridge/protocol';
import { Icon } from './Icon';
import { ModelSetupCard } from './ModelSetupCard';
import styles from './TranslatorCard.module.css';

interface TranslatorCardProps {
  sourceText: string;
  cursorStart: number;
  cursorEnd: number;
  draftError: string | null;
  previousDraftAvailable?: boolean;
  model: ModelSnapshot;
  translation: TranslationTaskSnapshot;
  onChangeText: (text: string, cursorStart: number, cursorEnd: number) => void;
  onClear: () => void;
  onUndoDraft?: () => void;
  onDismissUndoDraft?: () => void;
  onSubmit: () => void;
  onCopyResult: (text: string, onResult?: (ev: ClipboardResultEvent) => void) => void;
  onClipboardWriteWithAck?: (text: string, onResult: (ev: ClipboardResultEvent) => void) => void;
  onSplitRetranslate: () => void;
  onPickFolder: () => void;
  onRescanModels?: () => void;
  onOpenSettings: () => void;
}

export function TranslatorCard({
  sourceText,
  cursorStart,
  cursorEnd,
  draftError,
  previousDraftAvailable = false,
  model,
  translation,
  onChangeText,
  onClear,
  onUndoDraft,
  onDismissUndoDraft,
  onSubmit,
  onCopyResult,
  onClipboardWriteWithAck,
  onSplitRetranslate,
  onPickFolder,
  onRescanModels,
  onOpenSettings,
}: TranslatorCardProps) {
  const [editorFocused, setEditorFocused] = useState(false);
  const [copied, setCopied] = useState(false);
  const [clipboardHint, setClipboardHint] = useState<string | null>(null);
  const [autoScroll, setAutoScroll] = useState(true);
  const [cursorFadingOut, setCursorFadingOut] = useState(false);
  const [ctxMenu, setCtxMenu] = useState<{ x: number; y: number; kind: 'source' | 'result' } | null>(
    null,
  );
  const [ctxMenuPos, setCtxMenuPos] = useState<{ left: number; top: number }>({ left: 0, top: 0 });

  const textareaRef = useRef<HTMLTextAreaElement>(null);
  const resultScrollRef = useRef<HTMLDivElement>(null);
  const ctxMenuRef = useRef<HTMLDivElement>(null);
  const savedSelRef = useRef<{ start: number; end: number }>({ start: 0, end: 0 });
  const prevStatusRef = useRef(translation.status);
  const sourceTextRef = useRef(sourceText);
  sourceTextRef.current = sourceText;

  const fullResult = translation.confirmedText + translation.pendingChunk;
  const sourceBytes = getUtf8ByteLength(sourceText);
  const showByteHint = sourceBytes >= 200 * 1024;
  const isModelMissing =
    model.catalog.length === 0 || model.errorCode === 'model_not_found';

  // Restore cursor position when returning from Settings
  useEffect(() => {
    const el = textareaRef.current;
    if (!el) return;
    if (document.activeElement !== el && el.value === sourceText) {
      el.setSelectionRange(cursorStart, cursorEnd);
    }
  }, [cursorStart, cursorEnd, sourceText]);

  // Smooth cursor fade-out on completion
  useEffect(() => {
    const prev = prevStatusRef.current;
    prevStatusRef.current = translation.status;
    if (prev === 'running' && translation.status === 'done') {
      setCursorFadingOut(true);
      const timer = window.setTimeout(() => setCursorFadingOut(false), 200);
      return () => window.clearTimeout(timer);
    }
    return undefined;
  }, [translation.status]);

  // Auto-scroll when streaming
  useEffect(() => {
    if (!autoScroll) return;
    const container = resultScrollRef.current;
    if (container) {
      container.scrollTop = container.scrollHeight;
    }
  }, [fullResult, autoScroll]);

  // Viewport clamp for context menu (B18)
  useLayoutEffect(() => {
    if (!ctxMenu) return;
    const menuEl = ctxMenuRef.current;
    const margin = 8;
    const menuW = menuEl?.offsetWidth ?? 136;
    const menuH = menuEl?.offsetHeight ?? 140;
    const vw = window.innerWidth;
    const vh = window.innerHeight;
    let left = ctxMenu.x;
    let top = ctxMenu.y;
    if (left + menuW + margin > vw) {
      left = Math.max(margin, ctxMenu.x - menuW);
    }
    if (top + menuH + margin > vh) {
      top = Math.max(margin, ctxMenu.y - menuH);
    }
    left = Math.min(Math.max(margin, left), Math.max(margin, vw - menuW - margin));
    top = Math.min(Math.max(margin, top), Math.max(margin, vh - menuH - margin));
    setCtxMenuPos({ left, top });

    const firstBtn = menuEl?.querySelector<HTMLButtonElement>('button');
    firstBtn?.focus();
  }, [ctxMenu]);

  // Outside click & Escape handler for context menu (B18)
  useEffect(() => {
    if (!ctxMenu) return;
    const closeAndRestoreFocus = (restore: boolean) => {
      const kind = ctxMenu.kind;
      setCtxMenu(null);
      if (restore && kind === 'source' && textareaRef.current) {
        textareaRef.current.focus();
        textareaRef.current.setSelectionRange(savedSelRef.current.start, savedSelRef.current.end);
      }
    };
    const onMouseDown = (e: MouseEvent) => {
      if (ctxMenuRef.current && !ctxMenuRef.current.contains(e.target as Node)) {
        closeAndRestoreFocus(false);
      }
    };
    const onWindowKeyDown = (e: globalThis.KeyboardEvent) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        closeAndRestoreFocus(true);
      } else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        const items = Array.from(ctxMenuRef.current?.querySelectorAll<HTMLButtonElement>('button') ?? []);
        if (items.length === 0) return;
        e.preventDefault();
        const curIdx = items.indexOf(document.activeElement as HTMLButtonElement);
        const nextIdx =
          e.key === 'ArrowDown'
            ? (curIdx + 1) % items.length
            : (curIdx - 1 + items.length) % items.length;
        items[nextIdx]?.focus();
      }
    };
    document.addEventListener('mousedown', onMouseDown);
    document.addEventListener('keydown', onWindowKeyDown);
    return () => {
      document.removeEventListener('mousedown', onMouseDown);
      document.removeEventListener('keydown', onWindowKeyDown);
    };
  }, [ctxMenu]);

  const showHint = (msg: string) => {
    setClipboardHint(msg);
    window.setTimeout(() => {
      setClipboardHint((cur) => (cur === msg ? null : cur));
    }, 3000);
  };

  const handleKeyDown = (e: KeyboardEvent<HTMLTextAreaElement>) => {
    if (e.nativeEvent.isComposing || e.keyCode === 229) {
      return;
    }
    if (e.ctrlKey && e.key === 'Enter') {
      e.preventDefault();
      onSubmit();
    }
  };

  const handleResultScroll = () => {
    const el = resultScrollRef.current;
    if (!el) return;
    const distanceToBottom = el.scrollHeight - el.scrollTop - el.clientHeight;
    setAutoScroll(distanceToBottom < 20);
  };

  const handleCopy = () => {
    if (!fullResult) return;
    const ackFn = onClipboardWriteWithAck;
    if (ackFn) {
      ackFn(fullResult, (ev) => {
        if (ev.ok) {
          setCopied(true);
          window.setTimeout(() => setCopied(false), 1200);
        } else {
          showHint(ev.errorMessage || '剪贴板暂时不可用，原文已保留。');
        }
      });
    } else {
      onCopyResult(fullResult, (ev) => {
        if (ev.ok) {
          setCopied(true);
          window.setTimeout(() => setCopied(false), 1200);
        } else {
          showHint(ev.errorMessage || '剪贴板暂时不可用，原文已保留。');
        }
      });
    }
  };

  const scrollToLatest = () => {
    setAutoScroll(true);
    const el = resultScrollRef.current;
    if (el) {
      el.scrollTop = el.scrollHeight;
    }
  };

  return (
    <section
      className={editorFocused ? `${styles.card} ${styles.cardFocused}` : styles.card}
      aria-label="翻译工作区"
    >
      <div className={styles.pane}>
        <div className={styles.paneHeader}>
          <span className={styles.paneTitle}>原文</span>
          <div className={styles.paneMeta}>
            {sourceText.length > 0 && (
              <Button className={styles.ghostBtn} onPress={onClear} aria-label="清空原文">
                <Icon name="clear" size={12} />
                <span>清空</span>
              </Button>
            )}
            <span className={`${styles.counter} st-tabular`}>
              {sourceText.length} 字
              {showByteHint
                ? ` · ${Math.round(sourceBytes / 1024)} / ${Math.round(MAX_TEXT_BYTES / 1024)} KiB`
                : ''}
            </span>
          </div>
        </div>
        {previousDraftAvailable && onUndoDraft && (
          <div className={styles.undoDraftBanner} role="status">
            <span>已从浮窗载入，覆盖了之前的草稿</span>
            <div className={styles.bannerActions}>
              <Button className={styles.splitBtn} onPress={onUndoDraft}>
                撤销
              </Button>
              {onDismissUndoDraft && (
                <Button
                  className={styles.ghostBtn}
                  onPress={onDismissUndoDraft}
                  aria-label="关闭撤销提示"
                >
                  关闭
                </Button>
              )}
            </div>
          </div>
        )}
        <textarea
          ref={textareaRef}
          className={styles.textarea}
          aria-label="待翻译原文"
          placeholder="输入或粘贴需要翻译的文本，按 Ctrl+Enter 翻译…"
          value={sourceText}
          onFocus={() => setEditorFocused(true)}
          onBlur={() => setEditorFocused(false)}
          onKeyDown={handleKeyDown}
          onSelect={(e) => {
            const el = e.currentTarget;
            const s = el.selectionStart ?? 0;
            const end = el.selectionEnd ?? 0;
            if (s !== cursorStart || end !== cursorEnd) {
              onChangeText(el.value, s, end);
            }
          }}
          onContextMenu={(e) => {
            e.preventDefault();
            const el = e.currentTarget;
            savedSelRef.current = {
              start: el.selectionStart ?? 0,
              end: el.selectionEnd ?? 0,
            };
            setCtxMenuPos({ left: e.clientX, top: e.clientY });
            setCtxMenu({ x: e.clientX, y: e.clientY, kind: 'source' });
          }}
          onChange={(e) => {
            onChangeText(
              e.target.value,
              e.target.selectionStart ?? 0,
              e.target.selectionEnd ?? 0,
            );
          }}
        />
        {clipboardHint && (
          <div className={styles.draftError} role="alert">
            {clipboardHint}
          </div>
        )}
        {draftError ? (
          <div className={styles.draftError} role="alert">
            {draftError}
          </div>
        ) : showByteHint ? (
          <div className={styles.byteHint}>
            接近 256 KiB 草稿上限（超出部分在隐藏窗口时无法恢复）
          </div>
        ) : null}
      </div>

      <div className={styles.divider} aria-hidden="true" />

      <div className={styles.pane}>
        <div className={styles.paneHeader}>
          <span className={styles.paneTitle}>译文</span>
          <div className={styles.paneMeta}>
            <Button
              className={styles.ghostBtn}
              onPress={handleCopy}
              isDisabled={!fullResult}
              aria-label="复制译文"
            >
              <Icon name={copied ? 'check' : 'copy'} size={12} />
              <span>{copied ? '已复制' : '复制'}</span>
            </Button>
            {translation.elapsedMs !== null && (
              <span className={`${styles.counter} st-tabular`}>
                {(translation.elapsedMs / 1000).toFixed(2)}s
              </span>
            )}
          </div>
        </div>

        {isModelMissing ? (
          <ModelSetupCard
            resolvedDirectory={model.resolvedDirectory}
            errorMessage={model.errorMessage}
            onPickFolder={onPickFolder}
            onRescan={onRescanModels}
            onOpenSettings={onOpenSettings}
          />
        ) : (
          <div className={styles.resultWrap}>
            <div
              ref={resultScrollRef}
              className={styles.resultScroll}
              onScroll={handleResultScroll}
              aria-live="polite"
            >
              {fullResult ? (
                <p
                  className={styles.resultText}
                  onContextMenu={(e) => {
                    e.preventDefault();
                    setCtxMenu({ x: e.clientX, y: e.clientY, kind: 'result' });
                  }}
                >
                  {translation.confirmedText}
                  {translation.pendingChunk && (
                    <span className={styles.pendingChunk}>{translation.pendingChunk}</span>
                  )}
                  {(translation.status === 'running' || cursorFadingOut) && (
                    <span
                      className={
                        cursorFadingOut
                          ? `${styles.streamCursor} ${styles.streamCursorFade}`
                          : styles.streamCursor
                      }
                      aria-hidden="true"
                    />
                  )}
                </p>
              ) : (
                <p className={styles.placeholder}>译文将在此处显示…</p>
              )}

              {translation.fromCache && translation.status === 'done' && (
                <div className={styles.cacheBadge} role="status">
                  结果来自本次会话缓存
                </div>
              )}

              {translation.lowConfidenceOcr && (
                <div className={styles.truncatedBar} role="note">
                  <span>OCR 置信度偏低，请核对左侧原文后重新翻译</span>
                </div>
              )}

              {translation.status === 'cancelled' && (
                <div className={styles.cancelledBanner} role="status">
                  <span>已停止，保留已生成的部分</span>
                  <Button
                    className={styles.splitBtn}
                    onPress={onSubmit}
                    isDisabled={!sourceText.trim() || Boolean(draftError)}
                  >
                    重新翻译
                  </Button>
                </div>
              )}

              {translation.status === 'error' && (
                <div className={styles.taskErrorBanner} role="alert">
                  <span>{translation.errorMessage || '翻译失败，请重试。'}</span>
                  <Button
                    className={styles.splitBtn}
                    onPress={onSubmit}
                    isDisabled={!sourceText.trim() || Boolean(draftError)}
                  >
                    重试
                  </Button>
                </div>
              )}

              {translation.finishReason === 'interrupted' && (
                <div className={styles.taskErrorBanner} role="alert">
                  <span>生成中断，内容可能不完整</span>
                  <Button
                    className={styles.splitBtn}
                    onPress={onSubmit}
                    isDisabled={!sourceText.trim() || Boolean(draftError)}
                  >
                    重试
                  </Button>
                </div>
              )}

              {translation.finishReason === 'length' && (() => {
                const sourceModified =
                  Boolean(translation.sourceText) && sourceText !== translation.sourceText;
                return (
                  <div className={styles.truncatedBar}>
                    <span>
                      {sourceModified
                        ? '原文已修改；点击拆分重译将仅重试原截断段落，或点击翻译以翻译当前新内容'
                        : translation.totalChunks &&
                            translation.totalChunks > 1 &&
                            translation.truncatedChunkIndices &&
                            translation.truncatedChunkIndices.length > 0
                          ? `共 ${translation.totalChunks} 段，其中 ${translation.truncatedChunkIndices.length} 段输出达到长度上限`
                          : '输出达到长度上限'}
                    </span>
                    <div className={styles.bannerActions}>
                      <Button className={styles.splitBtn} onPress={onSplitRetranslate}>
                        {sourceModified ? '仅重试原截断段落' : '已截断 · 拆分重译'}
                      </Button>
                      {sourceModified && (
                        <Button
                          className={styles.ghostBtn}
                          onPress={onSubmit}
                          isDisabled={!sourceText.trim() || Boolean(draftError)}
                        >
                          翻译当前新内容
                        </Button>
                      )}
                    </div>
                  </div>
                );
              })()}
            </div>

            {!autoScroll && translation.status === 'running' && (
              <Button className={styles.scrollLatestBtn} onPress={scrollToLatest}>
                <Icon name="arrowDown" size={12} />
                <span>回到最新</span>
              </Button>
            )}
          </div>
        )}
      </div>
      {ctxMenu && (
        <div
          ref={ctxMenuRef}
          role="menu"
          aria-label="编辑上下文菜单"
          style={{
            position: 'fixed',
            left: ctxMenuPos.left,
            top: ctxMenuPos.top,
            zIndex: 1000,
            background: 'var(--st-color-surface-raised)',
            border: '1px solid var(--st-color-stroke-subtle)',
            borderRadius: '8px',
            boxShadow: 'var(--st-shadow-elev2)',
            padding: '4px',
            display: 'flex',
            flexDirection: 'column',
            minWidth: '124px',
            maxWidth: 'calc(100vw - 16px)',
          }}
        >
          {ctxMenu.kind === 'source' ? (
            <>
              <button
                type="button"
                role="menuitem"
                className={styles.ghostBtn}
                onClick={() => {
                  const s = savedSelRef.current.start;
                  const end = savedSelRef.current.end;
                  const sel = sourceText.slice(s, end);
                  if (sel) {
                    const capturedRev = bridgeStore.getLocalDraftRevision();
                    const writeFn = onClipboardWriteWithAck ?? onCopyResult;
                    writeFn(sel, (ev) => {
                      if (!ev.ok) {
                        showHint(ev.errorMessage || '剪贴板暂时不可用，原文已保留。');
                        return;
                      }
                      if (bridgeStore.getLocalDraftRevision() !== capturedRev) {
                        return;
                      }
                      const cur = sourceTextRef.current;
                      const next = cur.slice(0, s) + cur.slice(end);
                      onChangeText(next, s, s);
                    });
                  }
                  setCtxMenu(null);
                }}
              >
                剪切
              </button>
              <button
                type="button"
                role="menuitem"
                className={styles.ghostBtn}
                onClick={() => {
                  const s = savedSelRef.current.start;
                  const end = savedSelRef.current.end;
                  const sel = sourceText.slice(s, end) || sourceText;
                  if (sel) {
                    const writeFn = onClipboardWriteWithAck ?? onCopyResult;
                    writeFn(sel, (ev) => {
                      if (!ev.ok) {
                        showHint(ev.errorMessage || '剪贴板暂时不可用，原文已保留。');
                      }
                    });
                  }
                  setCtxMenu(null);
                }}
              >
                复制
              </button>
              <button
                type="button"
                role="menuitem"
                className={styles.ghostBtn}
                onClick={async () => {
                  try {
                    const clip = await navigator.clipboard.readText();
                    if (clip) {
                      const s = savedSelRef.current.start;
                      const end = savedSelRef.current.end;
                      const cur = sourceTextRef.current;
                      const next = cur.slice(0, s) + clip + cur.slice(end);
                      onChangeText(next, s + clip.length, s + clip.length);
                    }
                  } catch {
                    showHint('无法读取剪贴板，请在原文框按 Ctrl+V');
                  }
                  setCtxMenu(null);
                }}
              >
                粘贴
              </button>
              <button
                type="button"
                role="menuitem"
                className={styles.ghostBtn}
                onClick={() => {
                  const el = textareaRef.current;
                  if (el) {
                    el.focus();
                    el.setSelectionRange(0, sourceText.length);
                  }
                  setCtxMenu(null);
                }}
              >
                全选
              </button>
            </>
          ) : (
            <button
              type="button"
              role="menuitem"
              className={styles.ghostBtn}
              onClick={() => {
                const sel = window.getSelection()?.toString() || fullResult;
                if (sel) {
                  const writeFn = onClipboardWriteWithAck ?? onCopyResult;
                  writeFn(sel, (ev) => {
                    if (!ev.ok) {
                      showHint(ev.errorMessage || '剪贴板暂时不可用，原文已保留。');
                    }
                  });
                }
                setCtxMenu(null);
              }}
            >
              复制
            </button>
          )}
        </div>
      )}
    </section>
  );
}
