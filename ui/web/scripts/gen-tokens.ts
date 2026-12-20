import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

interface TokenPalette {
  bgFallback: string;
  surfaceCard: string;
  surfaceRaised: string;
  surfaceSubtle: string;
  strokeSubtle: string;
  textPrimary: string;
  textSecondary: string;
  textTertiary: string;
  accent: string;
  accentHover: string;
  accentPressed: string;
  onAccent: string;
  success: string;
  warning: string;
  danger: string;
  ocrLowConfidence: string;
}

interface TypeStyleToken {
  size: number;
  lineHeight: number;
  weight: number;
}

interface CurveToken {
  durationMs: number;
  formula: string;
  cubicBezier: [number, number, number, number];
  normalizedPolynomial: { a0: number; a1: number; a2: number; a3: number };
}

interface DesignTokens {
  version: string;
  colors: {
    light: TokenPalette;
    dark: TokenPalette;
  };
  fonts: {
    sans: string[];
    mono: string[];
    iconPrimary: string;
    iconFallback: string;
  };
  typeRamp: Record<string, TypeStyleToken>;
  spacing: Record<string, number>;
  radii: Record<string, number>;
  focusRing: { width: number; offset: number };
  shadows: {
    light: { elev1: string; elev2: string };
    dark: { elev1: string; elev2: string };
  };
  icons: Record<string, string>;
  motion: {
    minInterruptDurationMs: number;
    reducedMotionMaxDurationMs: number;
    curves: Record<string, CurveToken>;
  };
}

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const repoRoot = path.resolve(__dirname, '..', '..', '..');
const tokensPath = path.join(repoRoot, 'design', 'tokens.json');
const cssOutPath = path.join(repoRoot, 'ui', 'web', 'src', 'styles', 'tokens.generated.css');
const cppOutPath = path.join(repoRoot, 'src', 'platform', 'windows', 'ui', 'DesignTokens.generated.h');

function toKebab(name: string): string {
  return name.replace(/([a-z0-9])([A-Z])/g, '$1-$2').toLowerCase();
}

function parseColorToRgba(input: string): { r: number; g: number; b: number; a: number; argb: string } {
  const hexMatch = /^#([0-9a-fA-F]{6})$/.exec(input.trim());
  if (hexMatch) {
    const hex = hexMatch[1]!;
    const r = parseInt(hex.slice(0, 2), 16);
    const g = parseInt(hex.slice(2, 4), 16);
    const b = parseInt(hex.slice(4, 6), 16);
    const argb = `0xFF${hex.toUpperCase()}u`;
    return { r: r / 255, g: g / 255, b: b / 255, a: 1, argb };
  }

  const rgbaMatch = /^rgba\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*([0-9.]+)\s*\)$/.exec(input.trim());
  if (rgbaMatch) {
    const r = Number(rgbaMatch[1]);
    const g = Number(rgbaMatch[2]);
    const b = Number(rgbaMatch[3]);
    const a = Number(rgbaMatch[4]);
    const aByte = Math.round(a * 255)
      .toString(16)
      .padStart(2, '0')
      .toUpperCase();
    const rByte = r.toString(16).padStart(2, '0').toUpperCase();
    const gByte = g.toString(16).padStart(2, '0').toUpperCase();
    const bByte = b.toString(16).padStart(2, '0').toUpperCase();
    return {
      r: r / 255,
      g: g / 255,
      b: b / 255,
      a,
      argb: `0x${aByte}${rByte}${gByte}${bByte}u`,
    };
  }

  throw new Error(`Unsupported color format in design/tokens.json: ${input}`);
}

function fmtFloat(n: number): string {
  const rounded = Math.round(n * 1_000_000) / 1_000_000;
  const s = Number.isInteger(rounded) ? `${rounded}.0` : `${rounded}`;
  return `${s}f`;
}

function generateCss(tokens: DesignTokens): string {
  const lines: string[] = [];
  lines.push('/* AUTO-GENERATED FROM design/tokens.json — DO NOT EDIT MANUALLY. */');
  lines.push('/* Run: npm.cmd --prefix ui/web run gen:tokens */');
  lines.push('');

  const emitPaletteVars = (palette: TokenPalette, indent: string) => {
    for (const [key, val] of Object.entries(palette)) {
      lines.push(`${indent}--st-color-${toKebab(key)}: ${val};`);
    }
  };

  lines.push(':root {');
  lines.push(
    `  --st-font-sans: ${tokens.fonts.sans.map((f) => (f.includes(' ') ? `'${f}'` : f)).join(', ')};`,
  );
  lines.push(
    `  --st-font-mono: ${tokens.fonts.mono.map((f) => (f.includes(' ') ? `'${f}'` : f)).join(', ')};`,
  );
  lines.push(`  --st-font-icon: '${tokens.fonts.iconPrimary}', '${tokens.fonts.iconFallback}';`);
  lines.push('');

  for (const [name, style] of Object.entries(tokens.typeRamp)) {
    const k = toKebab(name);
    lines.push(`  --st-text-${k}-size: ${style.size}px;`);
    lines.push(`  --st-text-${k}-lh: ${style.lineHeight}px;`);
    lines.push(`  --st-text-${k}-weight: ${style.weight};`);
  }
  lines.push('');

  for (const [name, px] of Object.entries(tokens.spacing)) {
    lines.push(`  --st-space-${name}: ${px}px;`);
  }
  lines.push('');

  for (const [name, px] of Object.entries(tokens.radii)) {
    lines.push(`  --st-radius-${toKebab(name)}: ${px}px;`);
  }
  lines.push(`  --st-focus-width: ${tokens.focusRing.width}px;`);
  lines.push(`  --st-focus-offset: ${tokens.focusRing.offset}px;`);
  lines.push('');

  lines.push(`  --st-shadow-elev1: ${tokens.shadows.light.elev1};`);
  lines.push(`  --st-shadow-elev2: ${tokens.shadows.light.elev2};`);
  lines.push('');

  for (const [name, curve] of Object.entries(tokens.motion.curves)) {
    const k = toKebab(name);
    lines.push(`  --st-duration-${k}: ${curve.durationMs}ms;`);
    lines.push(`  --st-ease-${k}: cubic-bezier(${curve.cubicBezier.join(', ')});`);
  }
  lines.push(`  --st-duration-reduced: ${tokens.motion.reducedMotionMaxDurationMs}ms;`);
  lines.push('');

  emitPaletteVars(tokens.colors.light, '  ');
  lines.push('}');
  lines.push('');

  lines.push(':root[data-theme="dark"] {');
  emitPaletteVars(tokens.colors.dark, '  ');
  lines.push(`  --st-shadow-elev1: ${tokens.shadows.dark.elev1};`);
  lines.push(`  --st-shadow-elev2: ${tokens.shadows.dark.elev2};`);
  lines.push('}');
  lines.push('');

  lines.push('@media (prefers-color-scheme: dark) {');
  lines.push('  :root:not([data-theme="light"]) {');
  emitPaletteVars(tokens.colors.dark, '    ');
  lines.push(`    --st-shadow-elev1: ${tokens.shadows.dark.elev1};`);
  lines.push(`    --st-shadow-elev2: ${tokens.shadows.dark.elev2};`);
  lines.push('  }');
  lines.push('}');
  lines.push('');

  lines.push('@media (prefers-reduced-motion: reduce) {');
  lines.push('  :root {');
  for (const name of Object.keys(tokens.motion.curves)) {
    lines.push(`    --st-duration-${toKebab(name)}: ${tokens.motion.reducedMotionMaxDurationMs}ms;`);
  }
  lines.push('  }');
  lines.push('}');
  lines.push('');

  lines.push(':root[data-reduce-motion="true"] {');
  for (const name of Object.keys(tokens.motion.curves)) {
    lines.push(`  --st-duration-${toKebab(name)}: ${tokens.motion.reducedMotionMaxDurationMs}ms;`);
  }
  lines.push('}');
  lines.push('');

  lines.push('@media (forced-colors: active) {');
  lines.push('  :root {');
  lines.push('    --st-color-bg-fallback: Canvas;');
  lines.push('    --st-color-surface-card: Canvas;');
  lines.push('    --st-color-surface-raised: Canvas;');
  lines.push('    --st-color-surface-subtle: Canvas;');
  lines.push('    --st-color-stroke-subtle: CanvasText;');
  lines.push('    --st-color-text-primary: CanvasText;');
  lines.push('    --st-color-text-secondary: GrayText;');
  lines.push('    --st-color-text-tertiary: GrayText;');
  lines.push('    --st-color-accent: Highlight;');
  lines.push('    --st-color-accent-hover: Highlight;');
  lines.push('    --st-color-accent-pressed: Highlight;');
  lines.push('    --st-color-on-accent: HighlightText;');
  lines.push('    --st-shadow-elev1: none;');
  lines.push('    --st-shadow-elev2: none;');
  lines.push('  }');
  lines.push('}');
  lines.push('');

  return lines.join('\n');
}

function generateCppHeader(tokens: DesignTokens): string {
  const lines: string[] = [];
  lines.push('#pragma once');
  lines.push('');
  lines.push('// AUTO-GENERATED FROM design/tokens.json -- DO NOT EDIT MANUALLY.');
  lines.push('// Run: npm.cmd --prefix ui/web run gen:tokens');
  lines.push('');
  lines.push('#include <cstdint>');
  lines.push('');
  lines.push('namespace screentranslate::tokens {');
  lines.push('');
  lines.push('struct ColorRgba {');
  lines.push('  float r;');
  lines.push('  float g;');
  lines.push('  float b;');
  lines.push('  float a;');
  lines.push('  std::uint32_t argb;');
  lines.push('};');
  lines.push('');
  lines.push('struct ColorPalette {');
  for (const key of Object.keys(tokens.colors.light)) {
    lines.push(`  ColorRgba ${key};`);
  }
  lines.push('};');
  lines.push('');

  const emitPalette = (name: string, palette: TokenPalette) => {
    lines.push(`inline constexpr ColorPalette ${name} = {`);
    const entries = Object.entries(palette);
    entries.forEach(([key, val], idx) => {
      const c = parseColorToRgba(val);
      const comma = idx < entries.length - 1 ? ',' : '';
      lines.push(
        `    /* ${key} */ {${fmtFloat(c.r)}, ${fmtFloat(c.g)}, ${fmtFloat(c.b)}, ${fmtFloat(c.a)}, ${c.argb}}${comma}`,
      );
    });
    lines.push('};');
    lines.push('');
  };

  emitPalette('LightColors', tokens.colors.light);
  emitPalette('DarkColors', tokens.colors.dark);

  lines.push('namespace fonts {');
  lines.push(`inline constexpr const wchar_t* kPrimarySans = L"${tokens.fonts.sans[0] ?? 'Segoe UI Variable'}";`);
  lines.push(`inline constexpr const wchar_t* kFallbackSans = L"${tokens.fonts.sans[1] ?? 'Segoe UI'}";`);
  lines.push(`inline constexpr const wchar_t* kChineseFallback = L"${tokens.fonts.sans[2] ?? 'Microsoft YaHei UI'}";`);
  lines.push(`inline constexpr const wchar_t* kJapaneseFallback = L"${tokens.fonts.sans[3] ?? 'Yu Gothic UI'}";`);
  lines.push(`inline constexpr const wchar_t* kIconPrimary = L"${tokens.fonts.iconPrimary}";`);
  lines.push(`inline constexpr const wchar_t* kIconFallback = L"${tokens.fonts.iconFallback}";`);
  lines.push('}  // namespace fonts');
  lines.push('');

  lines.push('struct TypeStyle {');
  lines.push('  float sizeDip;');
  lines.push('  float lineHeightDip;');
  lines.push('  int weight;');
  lines.push('};');
  lines.push('');
  lines.push('namespace type_ramp {');
  for (const [name, style] of Object.entries(tokens.typeRamp)) {
    lines.push(
      `inline constexpr TypeStyle ${name} = {${fmtFloat(style.size)}, ${fmtFloat(style.lineHeight)}, ${style.weight}};`,
    );
  }
  lines.push('}  // namespace type_ramp');
  lines.push('');

  lines.push('namespace spacing {');
  for (const [name, px] of Object.entries(tokens.spacing)) {
    lines.push(`inline constexpr float s${name} = ${fmtFloat(px)};`);
  }
  lines.push('}  // namespace spacing');
  lines.push('');

  lines.push('namespace radii {');
  for (const [name, px] of Object.entries(tokens.radii)) {
    lines.push(`inline constexpr float ${name} = ${fmtFloat(px)};`);
  }
  lines.push('}  // namespace radii');
  lines.push('');

  lines.push('namespace icons {');
  for (const [name, codepoint] of Object.entries(tokens.icons)) {
    lines.push(`inline constexpr wchar_t ${name} = L'\\u${codepoint.toUpperCase()}';`);
  }
  lines.push('}  // namespace icons');
  lines.push('');

  lines.push('struct CurveSpec {');
  lines.push('  std::uint32_t durationMs;');
  lines.push('  // Coefficients for IDCompositionAnimation::AddCubic(0.0, a0, a1, a2, a3)');
  lines.push('  // Scaled by duration T in seconds: a1 = normA1 / T, a2 = normA2 / T^2, a3 = normA3 / T^3');
  lines.push('  float a0;');
  lines.push('  float a1;');
  lines.push('  float a2;');
  lines.push('  float a3;');
  lines.push('  float cubicX1;');
  lines.push('  float cubicY1;');
  lines.push('  float cubicX2;');
  lines.push('  float cubicY2;');
  lines.push('};');
  lines.push('');
  lines.push('namespace motion {');
  lines.push(`inline constexpr std::uint32_t kMinInterruptDurationMs = ${tokens.motion.minInterruptDurationMs}u;`);
  lines.push(`inline constexpr std::uint32_t kReducedMotionMaxDurationMs = ${tokens.motion.reducedMotionMaxDurationMs}u;`);
  for (const [name, curve] of Object.entries(tokens.motion.curves)) {
    const tSec = curve.durationMs / 1000;
    const p = curve.normalizedPolynomial;
    const a0 = p.a0;
    const a1 = p.a1 / tSec;
    const a2 = p.a2 / (tSec * tSec);
    const a3 = p.a3 / (tSec * tSec * tSec);
    const [x1, y1, x2, y2] = curve.cubicBezier;
    lines.push(
      `inline constexpr CurveSpec ${name} = {${curve.durationMs}u, ${fmtFloat(a0)}, ${fmtFloat(a1)}, ${fmtFloat(a2)}, ${fmtFloat(a3)}, ${fmtFloat(x1)}, ${fmtFloat(y1)}, ${fmtFloat(x2)}, ${fmtFloat(y2)}};`,
    );
  }
  lines.push('}  // namespace motion');
  lines.push('');
  lines.push('}  // namespace screentranslate::tokens');
  lines.push('');

  return lines.join('\n');
}

function writeOrCheck(filePath: string, content: string, checkOnly: boolean): boolean {
  const existing = fs.existsSync(filePath) ? fs.readFileSync(filePath, 'utf8') : null;
  if (checkOnly) {
    if (existing !== content) {
      console.error(`[gen-tokens] Out of date or missing: ${path.relative(repoRoot, filePath)}`);
      return false;
    }
    return true;
  }

  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  fs.writeFileSync(filePath, content, { encoding: 'utf8' });
  console.log(`[gen-tokens] Wrote ${path.relative(repoRoot, filePath)}`);
  return true;
}

function main(): void {
  const checkOnly = process.argv.includes('--check');
  const raw = fs.readFileSync(tokensPath, 'utf8');
  const tokens = JSON.parse(raw) as DesignTokens;

  const css = generateCss(tokens);
  const cpp = generateCppHeader(tokens);

  const okCss = writeOrCheck(cssOutPath, css, checkOnly);
  const okCpp = writeOrCheck(cppOutPath, cpp, checkOnly);

  if (checkOnly) {
    if (!okCss || !okCpp) {
      console.error('[gen-tokens] Token check failed. Run: npm.cmd --prefix ui/web run gen:tokens');
      process.exit(1);
    }
    console.log('[gen-tokens] All generated token files are up to date.');
  }
}

main();
