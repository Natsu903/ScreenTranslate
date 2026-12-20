import type { CSSProperties } from 'react';

export const ICON_GLYPHS = {
  swap: '\uE8AB',
  screenshot: '\uE722',
  settings: '\uE713',
  copy: '\uE8C8',
  check: '\uE73E',
  clear: '\uE894',
  translate: '\uE8C1',
  stop: '\uE71A',
  warning: '\uE7BA',
  chevronDown: '\uE70D',
  folder: '\uE8B7',
  close: '\uE8BB',
  back: '\uE72B',
  arrowDown: '\uE74B',
  info: '\uE946',
  play: '\uE768',
  pause: '\uE769',
  pin: '\uE718',
} as const;

export type IconName = keyof typeof ICON_GLYPHS;

interface IconProps {
  name: IconName;
  size?: number;
  className?: string;
  style?: CSSProperties;
}

export function Icon({ name, size = 14, className, style }: IconProps) {
  return (
    <span
      aria-hidden="true"
      className={className ? `st-icon ${className}` : 'st-icon'}
      style={{ fontSize: `${size}px`, ...style }}
    >
      {ICON_GLYPHS[name]}
    </span>
  );
}
