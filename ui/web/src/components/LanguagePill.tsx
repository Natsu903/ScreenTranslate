import { useState } from 'react';
import {
  Button,
  ComboBox,
  Input,
  ListBox,
  ListBoxItem,
  Popover,
} from 'react-aria-components';
import {
  normalizeSourceLanguage,
  normalizeTargetLanguage,
  SUPPORTED_LANGUAGES,
  TARGET_LANGUAGES,
} from '../bridge/protocol';
import { Icon } from './Icon';
import styles from './LanguagePill.module.css';

interface LanguagePillProps {
  sourceLang: string;
  targetLang: string;
  onChangeSource: (lang: string) => void;
  onChangeTarget: (lang: string) => void;
  onSwap: () => void;
}

interface LangComboProps {
  ariaLabel: string;
  items: readonly string[];
  selected: string;
  onChange: (lang: string) => void;
}

function LangCombo({ ariaLabel, items, selected, onChange }: LangComboProps) {
  return (
    <ComboBox
      aria-label={ariaLabel}
      selectedKey={selected}
      onSelectionChange={(key) => {
        if (typeof key === 'string') {
          onChange(key);
        }
      }}
      defaultItems={items.map((name) => ({ id: name, name }))}
      className={styles.combo}
      menuTrigger="focus"
    >
      <div className={styles.comboField}>
        <Input className={styles.comboInput} />
        <Button className={styles.comboChevron} aria-label={`${ariaLabel}下拉`}>
          <Icon name="chevronDown" size={11} />
        </Button>
      </div>
      <Popover className={styles.popover} placement="bottom start">
        <ListBox className={styles.listBox}>
          {(item: { id: string; name: string }) => (
            <ListBoxItem id={item.id} className={styles.listItem}>
              {item.name}
            </ListBoxItem>
          )}
        </ListBox>
      </Popover>
    </ComboBox>
  );
}

export function LanguagePill({
  sourceLang,
  targetLang,
  onChangeSource,
  onChangeTarget,
  onSwap,
}: LanguagePillProps) {
  const [rotated, setRotated] = useState(false);
  const normalizedSource = normalizeSourceLanguage(sourceLang);
  const normalizedTarget = normalizeTargetLanguage(targetLang);
  const swapDisabled = normalizedSource === '自动检测';

  const handleSwap = () => {
    if (swapDisabled) return;
    setRotated((prev) => !prev);
    onSwap();
  };

  return (
    <div className={styles.pill} role="group" aria-label="语言选择">
      <LangCombo
        ariaLabel="源语言"
        items={SUPPORTED_LANGUAGES}
        selected={normalizedSource}
        onChange={onChangeSource}
      />
      <Button
        className={styles.swapButton}
        isDisabled={swapDisabled}
        onPress={handleSwap}
        aria-label="交换源语言和目标语言"
      >
        <Icon
          name="swap"
          size={13}
          className={rotated ? `${styles.swapIcon} ${styles.swapRotated}` : styles.swapIcon}
        />
      </Button>
      <LangCombo
        ariaLabel="目标语言"
        items={TARGET_LANGUAGES}
        selected={normalizedTarget}
        onChange={onChangeTarget}
      />
    </div>
  );
}
