// Draws the scenes in port/tests/scenes.guest.c in a browser and checks some pixels of each.
import assert from 'node:assert/strict';
import test from 'node:test';

import { available, openBrowser, serve } from './browser.mjs';

const WAYS = { 'as usual': '', 'all vertices on the GPU': '?flat=0', 'double resolution': '?scale=2' };
const EXCEPTIONS = { 'double resolution': ['scene_mipmaps'] }; // rightly uses the larger levels
const REPEATED = { scene_display_lists: 24 }; // these change from one frame to the next

test('scenes', { skip: available ? false : 'Playwright is not installed' }, async (t) => {
  const [server, browser] = await Promise.all([serve(), openBrowser()]);
  t.after(async () => {
    await browser.close();
    server.close();
  });
  await Promise.all(Object.entries(WAYS).map(([way, parameters]) => t.test(way, async (t) => {
    const page = await browser.newPage();
    const problems = [];
    page.on('pageerror', (error) => problems.push(error.message));
    await page.goto(`${server.url}/port/tests/scenes.html${parameters}`);
    await page.waitForFunction(() => window.ready, null, { timeout: 30000 })
      .catch((error) => assert.fail([...problems, error.message].join('\n')));
    for (const name of await page.evaluate(() => window.scenes)) {
      const skip = EXCEPTIONS[way]?.includes(name);
      await t.test(name.slice(6).replaceAll('_', ' '), { skip }, async () => {
        for (let frame = 0; frame < (REPEATED[name] ?? 1); frame++) {
          const { checks, failures, errors } = await page.evaluate((scene) => window.show(scene), name);
          assert.deepEqual([...failures, ...errors], [], `frame ${frame}`);
          assert.ok(checks > 0);
        }
      });
    }
  })));
});
