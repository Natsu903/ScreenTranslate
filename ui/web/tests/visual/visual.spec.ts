import { expect, test } from '@playwright/test';

const SCENARIOS = [
  { name: 'empty', query: '?mockScenario=empty', assertText: '译文将在此处显示…' },
  { name: 'loading', query: '?mockScenario=loading', assertText: '加载中' },
  { name: 'streaming', query: '?mockScenario=streaming', assertText: '保存您的更改。' },
  { name: 'completed', query: '?mockScenario=ready', assertText: '请在关闭窗口前保存您的更改。' },
  { name: 'truncated', query: '?mockScenario=truncated', assertText: '已截断 · 拆分重译' },
  { name: 'missingModel', query: '?mockScenario=missingModel', assertText: '未检测到可用翻译模型' },
] as const;

const THEMES = [
  { name: 'light', query: '&theme=light&material=solid', forcedColors: 'none' as const },
  { name: 'dark', query: '&theme=dark&material=solid', forcedColors: 'none' as const },
  {
    name: 'highContrast',
    query: '&highContrast=true',
    forcedColors: 'active' as const,
  },
] as const;

test.describe('T39 Visual & Layout Regression', () => {
  for (const scenario of SCENARIOS) {
    for (const theme of THEMES) {
      test(`${scenario.name} [${theme.name}]`, async ({ page }) => {
        await page.emulateMedia({
          forcedColors: theme.forcedColors,
          reducedMotion: theme.name === 'highContrast' ? 'reduce' : 'no-preference',
        });
        await page.goto(`/${scenario.query}${theme.query}`);
        await expect(page.getByText(scenario.assertText)).toBeVisible();

        // Ensure no horizontal overflow at default 880x520
        const hasOverflow = await page.evaluate(
          () => document.documentElement.scrollWidth > document.documentElement.clientWidth,
        );
        expect(hasOverflow).toBe(false);
      });
    }
  }

  test('narrow <720px switches TranslatorCard to stacked 1-column layout', async ({ page }) => {
    await page.setViewportSize({ width: 620, height: 520 });
    await page.goto('/?mockScenario=ready&theme=light&material=solid');
    const card = page.getByRole('region', { name: '翻译工作区' });
    await expect(card).toBeVisible();

    const columns = await card.evaluate((el) => getComputedStyle(el).gridTemplateColumns);
    expect(columns.trim().split(/\s+/).length).toBe(1);
  });

  test('settings tabs all render and Esc returns to translator with draft preserved', async ({
    page,
  }) => {
    await page.goto('/?mockScenario=ready&theme=dark&accent=system&material=solid');
    const editor = page.getByLabel('待翻译原文');
    await editor.fill('Preserved draft across settings');

    await page.getByRole('button', { name: '打开设置' }).click();
    await expect(page.getByRole('region', { name: '设置', exact: true })).toBeVisible();

    for (const tab of ['取词与截图', '模型与性能', '本机 API', '外观', '诊断与关于', '常规']) {
      await page.getByRole('button', { name: tab }).click();
    }

    await page.keyboard.press('Escape');
    await expect(page.getByLabel('待翻译原文')).toHaveValue('Preserved draft across settings');
  });

  test('changing a setting keeps user on settings page without jumping back', async ({ page }) => {
    await page.goto('/?mockScenario=ready&theme=light&material=solid');
    await page.getByRole('button', { name: '打开设置' }).click();
    await expect(page.getByRole('region', { name: '设置', exact: true })).toBeVisible();

    await page.getByRole('button', { name: '外观' }).click();
    await page.getByText('深色', { exact: true }).click();
    await expect(page.getByRole('region', { name: '设置', exact: true })).toBeVisible();

    await page.getByRole('button', { name: '诊断与关于' }).click();
    await expect(page.getByRole('button', { name: '打开日志目录' })).toBeVisible();
    const hasOverflow = await page.evaluate(
      () => document.documentElement.scrollWidth > document.documentElement.clientWidth,
    );
    expect(hasOverflow).toBe(false);
  });

  test('T14: settings tabs have zero horizontal overflow at 560/620/720/880px', async ({ page }) => {
    const viewports = [
      { width: 560, height: 380 },
      { width: 620, height: 440 },
      { width: 720, height: 520 },
      { width: 880, height: 640 },
    ];
    for (const vp of viewports) {
      await page.setViewportSize(vp);
      await page.goto('/?mockScenario=ready&theme=light&material=solid&route=settings');
      await expect(page.getByRole('region', { name: '设置', exact: true })).toBeVisible();
      for (const tab of ['常规', '取词与截图', '模型与性能', '本机 API', '外观', '诊断与关于']) {
        await page.getByRole('button', { name: tab }).click();
        const overflow = await page.evaluate(() => {
          const doc = document.documentElement;
          return doc.scrollWidth > doc.clientWidth + 2;
        });
        expect(overflow, `Overflow at ${vp.width}x${vp.height} tab=${tab}`).toBe(false);
      }
    }
  });

  test('T14: context menu stays inside viewport and closes on Escape', async ({ page }) => {
    await page.setViewportSize({ width: 620, height: 440 });
    await page.goto('/?mockScenario=ready&theme=light&material=solid');
    const editor = page.getByLabel('待翻译原文');
    await expect(editor).toBeVisible();
    const box = await editor.boundingBox();
    expect(box).not.toBeNull();
    if (box) {
      await editor.click({
        button: 'right',
        position: { x: Math.max(8, box.width - 8), y: Math.max(8, box.height - 8) },
      });
    }
    const menu = page.getByRole('menu', { name: '编辑上下文菜单' });
    await expect(menu).toBeVisible();
    const menuBox = await menu.boundingBox();
    expect(menuBox).not.toBeNull();
    if (menuBox) {
      expect(menuBox.x).toBeGreaterThanOrEqual(0);
      expect(menuBox.y).toBeGreaterThanOrEqual(0);
      expect(menuBox.x + menuBox.width).toBeLessThanOrEqual(620);
      expect(menuBox.y + menuBox.height).toBeLessThanOrEqual(440);
    }
    await page.keyboard.press('Escape');
    await expect(menu).not.toBeVisible();
  });
});
