// The finished web page in a browser, with the made-up disc of fake-disc.js. In contrast to
// game.test.mjs the game runs at its normal speed here. Needs build/port/web.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';

import { available, devices, openBrowser, serve } from './browser.mjs';
import { readTables } from './tables.mjs';

const PAGE = '/build/port/web/';

test('the page', { skip: available ? false : 'Playwright is not installed', concurrency: 4 }, async (t) => {
  const tables = readTables();
  // This server's game stops with an error after a second.
  const game = readFileSync(new URL('../../build/port/web/game.js', import.meta.url), 'utf8');
  const broken = game.replace(/\n  frame\(.*\) \{\n/, (start) => `${start}    if (this.frames === 60) { throw new Error('made up'); }\n`);
  assert.notEqual(broken, game);
  const [server, brokenServer, browser] = await Promise.all([serve(), serve({ [`${PAGE}game.js`]: broken }), openBrowser()]);
  t.after(async () => {
    await browser.close();
    server.close();
    brokenServer.close();
  });

  const visit = async (context, { url = server.url, expected = [] } = {}) => {
    const page = await context.newPage();
    page.problems = [];
    page.on('pageerror', (error) => page.problems.push(error.message));
    page.on('console', (message) => {
      if (message.type() === 'error' && !expected.some((text) => message.text().includes(text))) {
        page.problems.push(message.text());
      }
    });
    await page.goto(`${url}${PAGE}index.html`);
    await until(page, 'choose');
    await page.waitForFunction(() => document.getElementById('status').textContent.startsWith('No disc'));
    return page;
  };
  const until = (page, state, timeout = 40000) => page.waitForFunction((state) => {
    const { state: now } = document.getElementById('player').dataset;
    if (now === 'failed' && state !== 'failed') {
      throw new Error(document.getElementById('report').textContent);
    }
    return now === state;
  }, state, { timeout });
  // Chooses a file, as if with the browser's dialog. Without `start` it is the made-up disc.
  const choose = (page, name, start) => page.evaluate(async ([tables, name, start]) => {
    const { makeDisc, toFile } = await import('/port/tests/fake-disc.js');
    const transfer = new DataTransfer(), input = document.getElementById('file');
    transfer.items.add(start ? new File([new Uint8Array(start), new Uint8Array(0x1000)], name) : toFile(makeDisc(tables)));
    input.files = transfer.files;
    input.dispatchEvent(new Event('change'));
  }, [start ? null : tables, name, start]);
  const play = async (page) => {
    await choose(page);
    await until(page, 'ready');
    await page.click('#play');
    await until(page, 'playing');
  };
  // How bright the middle of the picture is, from 0 to 255.
  const brightness = async (page) => {
    const picture = await page.locator('#screen').screenshot({ animations: 'disabled' });
    return page.evaluate(async (picture) => {
      const image = new Image(), context = new OffscreenCanvas(8, 8).getContext('2d');
      image.src = `data:image/png;base64,${picture}`;
      await image.decode();
      context.drawImage(image, image.width * 0.2, image.height * 0.2, image.width * 0.6, image.height * 0.5, 0, 0, 8, 8);
      return context.getImageData(0, 0, 8, 8).data.reduce((most, value, i) => (i % 4 === 3 ? most : Math.max(most, value)), 0);
    }, picture.toString('base64'));
  };
  const wait = async (page, what, condition, seconds = 15) => {
    for (let i = 0; i < seconds * 10; i++) {
      if (await condition()) {
        return;
      }
      await page.waitForTimeout(100);
    }
    assert.fail(`not after ${seconds} seconds: ${what}`);
  };
  // The first screen is the health warning, which goes away with a button.
  const checkGame = async (page, press) => {
    await wait(page, 'the health warning', async () => await brightness(page) > 60);
    // It does not react at first, for longer if the computer is busy.
    await page.waitForTimeout(2500);
    let next = 0;
    await wait(page, 'dark after a button', async () => {
      if (Date.now() >= next) {
        await press();
        next = Date.now() + 2000;
      }
      return await brightness(page) < 40;
    }, 10);
    await wait(page, 'the first logo', async () => await brightness(page) > 60, 5);
  };

  const tests = {
    async 'plays, and keeps saved games'() {
      const context = await browser.newContext(), page = await visit(context);
      const enter = (key) => page.keyboard.press(key, { delay: 60 });
      await play(page);
      await checkGame(page, () => enter('Enter'));
      // Through the title and the questions about the memory card.
      await wait(page, 'saved', async () => {
        await enter('Enter');
        await page.waitForTimeout(400);
        await enter('KeyX');
        await page.waitForTimeout(400);
        return (await page.textContent('#card')).startsWith('Saved');
      }, 12);
      const [speed] = (await page.textContent('#numbers')).match(/\d+(?=%)/);
      t.diagnostic(`${speed}% speed, ${await page.textContent('#speed')}`);
      assert.deepEqual(page.problems, []);
      await page.reload();
      const text = await page.evaluate(async (path) => {
        const { load } = await import(`${path}storage.js`);
        return String.fromCharCode(...(await load('card')).subarray(0x2000, 0x2020));
      }, PAGE);
      assert.ok(text.startsWith('GYQE01') && text.includes('MarioBaseball'), text);
      await context.close();
    },

    async 'refuses other files'() {
      const context = await browser.newContext(), page = await visit(context);
      const label = (id, revision = 0) => [...new TextEncoder().encode(id), 0, revision, ...new Array(20).fill(0), 0xC2, 0x33, 0x9F, 0x3D];
      const files = {
        'notes.txt': [[1, 2, 3, 4], 'not a GameCube disc'],
        'game.rvz': [[0x52, 0x56, 0x5A, 1], 'compressed (RVZ)'],
        'europe.iso': [label('GYQP01'), 'another version of the game (GYQP01'],
        'revision.iso': [label('GYQE01', 1), 'revision 1'],
        'other.iso': [label('GALE01'), 'another game (GALE01)'],
      };
      for (const [name, [start, message]] of Object.entries(files)) {
        await choose(page, name, start);
        await page.waitForFunction((text) => document.getElementById('message').textContent.includes(text), message, { timeout: 5000 })
          .catch(async () => assert.fail(`${name}: ${await page.textContent('#message')}`));
        assert.equal(await page.isVisible('#notice'), true);
        assert.equal(await page.isVisible('#report'), false);
      }
      await page.click('#dismiss');
      await choose(page);
      await until(page, 'ready');
      assert.equal(await page.isVisible('#notice'), false);
      assert.deepEqual(page.problems, []);
      await context.close();
    },

    // Safari before version 17 has no WebGL in workers.
    async 'plays without a worker, also after losing the graphics processor'() {
      const context = await browser.newContext();
      await context.addInitScript(() => { delete HTMLCanvasElement.prototype.transferControlToOffscreen; });
      const page = await visit(context);
      await play(page);
      await wait(page, 'the health warning', async () => await brightness(page) > 60);
      await page.evaluate(() => {
        const lose = document.getElementById('screen').getContext('webgl2').getExtension('WEBGL_lose_context');
        lose.loseContext();
        setTimeout(() => lose.restoreContext(), 300);
      });
      await page.waitForTimeout(1000);
      await checkGame(page, () => page.keyboard.press('Enter', { delay: 60 }));
      assert.deepEqual(page.problems, []);
      await context.close();
    },

    async 'reports a crash'() {
      const context = await browser.newContext(), page = await visit(context, { url: brokenServer.url, expected: ['made up'] });
      await play(page);
      await until(page, 'failed');
      assert.equal(await page.textContent('#message'), 'made up');
      const report = await page.textContent('#report');
      for (const part of ['Error: made up', 'game.js', 'Frame 60', 'Graphics: ', 'Load dll. (0)']) {
        assert.ok(report.includes(part), `${part} is missing in:\n${report}`);
      }
      for (const button of ['#copy', '#reload']) {
        assert.equal(await page.isVisible(button), true);
      }
      await page.click('#reload');
      await until(page, 'choose');
      await context.close();
    },

    async 'runs only once at a time'() {
      const context = await browser.newContext(), first = await visit(context), second = await visit(context, { expected: ['another tab'] });
      await play(first);
      await choose(second);
      await until(second, 'ready');
      await second.click('#play');
      await until(second, 'failed');
      assert.match(await second.textContent('#message'), /already runs in another tab/);
      assert.equal(await first.evaluate(() => document.getElementById('player').dataset.state), 'playing');
      await context.close();
    },
  };

  // Phones, both ways up. Every button on the screen has to be in sight and free.
  for (const name of ['iPhone SE (3rd gen)', 'iPhone 13 landscape', 'Pixel 7', 'Galaxy S8 landscape', 'iPad Mini', 'iPad Mini landscape']) {
    tests[`has buttons on the screen on ${name}`] = async () => {
      const { defaultBrowserType, ...device } = devices[name], context = await browser.newContext(device), page = await visit(context);
      const wide = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
      assert.ok(wide <= 0, `the page is ${wide} pixels too wide`);
      await choose(page);
      await until(page, 'ready');
      await page.tap('#play');
      await until(page, 'playing');
      const places = await page.evaluate(() => [...document.querySelectorAll('#touch [data-button], #touch [data-stick], .toolbar')]
        .map((one) => [one.dataset.button ?? (one.className), { ...one.getBoundingClientRect().toJSON(), round: getComputedStyle(one).borderRadius === '50%' }]));
      assert.equal(places.length, 10);
      const { width, height } = page.viewportSize();
      places.forEach(([one, a], i) => {
        assert.ok(a.left >= 0 && a.top >= 0 && a.right <= width + 1 && a.bottom <= height + 1, `${one} is outside: ${JSON.stringify(a)}`);
        for (const [other, b] of places.slice(i + 1)) {
          const apart = a.right <= b.left || b.right <= a.left || a.bottom <= b.top || b.bottom <= a.top || (a.round && b.round &&
            Math.hypot(a.x + a.width / 2 - b.x - b.width / 2, a.y + a.height / 2 - b.y - b.height / 2) >= (a.width + b.width) / 2);
          assert.ok(apart, `${one} and ${other} overlap`);
        }
      });
      if (name === 'iPhone 13 landscape') {
        await checkGame(page, () => page.tap('[data-button="Start"]', { force: true }));
      }
      assert.deepEqual(page.problems, []);
      await context.close();
    };
  }
  await Promise.all(Object.entries(tests).map(([name, run]) => t.test(name, run)));
});
