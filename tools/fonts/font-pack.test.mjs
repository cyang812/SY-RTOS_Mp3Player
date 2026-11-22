import assert from 'node:assert/strict';
import { test } from 'node:test';
import { encodePack, crc32 } from './font-pack.mjs';

const glyph = {
  code: 65, advanceWidth: 2,
  bbox: { x: 0, y: 0, width: 1, height: 3 },
  pixels: [[0], [128], [255]]
};
const font = { size: 24, ascent: 3, descent: 0, glyphs: [glyph] };

test('rasterized glyph opacity is preserved in a bounded QSPI pack', () => {
  const pack = encodePack(font);
  const offset = pack.readUInt32LE(36);
  assert.equal(pack.length, 58);
  assert.deepEqual([...pack.subarray(offset)], [0x08, 0xf0]);
  assert.equal(pack.readUInt32LE(12), crc32(pack.subarray(16)));
  assert.equal(crc32(Buffer.from('123456789')), 0xcbf43926);
});

test('invalid geometry and duplicate codepoints cannot produce an asset', () => {
  assert.throws(() => encodePack({ ...font, glyphs: [{ ...glyph, pixels: [[0]] }] }));
  assert.throws(() => encodePack({ ...font, glyphs: [glyph, glyph] }));
});
