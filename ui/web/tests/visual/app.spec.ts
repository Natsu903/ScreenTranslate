import { expect, test } from '@playwright/test';

test('renders translator shell and navigates to settings', async ({ page }) => {
  await page.goto('/');
  await expect(page.getByLabel('待翻译原文')).toBeVisible();
  await expect(page.getByRole('button', { name: /翻译\s*Ctrl/ })).toBeVisible();

  await page.getByRole('button', { name: '打开设置' }).click();
  await expect(page.getByRole('region', { name: '设置', exact: true })).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(page.getByLabel('待翻译原文')).toBeVisible();
});
