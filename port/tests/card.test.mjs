// Memory cards from port/web/card.js in the hands of the console's card library.
import assert from 'node:assert/strict';
import test from 'node:test';

import { cardSize, formatCard } from '../web/card.js';
import { start } from './module.mjs';

function insert(image) {
  const memory = () => new Uint8Array(game.exports.memory.buffer);
  const game = start({
    card_size: (slot) => (slot === 0 && image ? cardSize(image) : 0),
    card_read: (slot, offset, to, length) => { memory().set(image.subarray(offset, offset + length), to); },
    card_write: (slot, offset, from, length) => { image.set(memory().subarray(from, from + length), offset); },
  });
  return (name, ...values) => {
    game.exports[name](...values);
    assert.deepEqual(game.messages.splice(0), []);
  };
}

test('a new card takes a save and keeps it', () => {
  const image = formatCard();
  insert(image)('card_save', 1234);
  insert(image)('card_load', 1234);
  insert(image)('card_of_another_game');
});

test('cards have different numbers, and never 0', () => {
  insert(formatCard())('card_number', 1, 0, 0);
  insert(formatCard({ time: 0x0012345678ABCDEFn, chip: [7, 200, 31, 4, 5, 66, 7, 80, 9, 10, 110, 12] }))('card_number', 1, 0, 0);
  // The library makes the number from 32 bytes, most of which are 0 here.
  insert(formatCard({ time: 0n, chip: [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12] }))('card_number', 0, 0x08080808, 0x05060708);
});

test('no card', () => insert(null)('card_missing'));

test('the game can format a blank card', () => {
  const image = new Uint8Array(0x80000).fill(0xFF);
  insert(image)('card_format');
  insert(image)('card_save', 5);
  insert(image)('card_load', 5);
});
