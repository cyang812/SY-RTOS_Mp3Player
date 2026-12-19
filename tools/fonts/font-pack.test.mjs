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

const widePixels = Array.from({ length: 64 }, () => Array(64).fill(255));
const narrowPixels = Array.from({ length: 64 }, () => Array(63).fill(255));
const partitionGlyphs = Array.from({ length: 4096 }, (_, index) => ({
  code: 0x1000 + index, advanceWidth: 64,
  bbox: { x: 0, y: 0, width: index < 1022 ? 64 : 63, height: 64 },
  pixels: index < 1022 ? widePixels : narrowPixels
}));
const tailGlyph = {
  code: 0x2000, advanceWidth: 1,
  bbox: { x: 0, y: 0, width: 1, height: 16 },
  pixels: Array.from({ length: 16 }, () => [255])
};

test('a font exactly filling the 8 MiB font partition is accepted', () => {
  const pack = encodePack({
    size: 24, ascent: 64, descent: 0, glyphs: [...partitionGlyphs, tailGlyph]
  });
  assert.equal(pack.length, 8388608);
  assert.equal(pack.readUInt32LE(8), 8388608);
});

test('a font extending one byte into update storage is rejected', () => {
  const overflowGlyph = {
    ...tailGlyph,
    bbox: { ...tailGlyph.bbox, height: 17 },
    pixels: [...tailGlyph.pixels, [255]]
  };
  assert.throws(() => encodePack({
    size: 24, ascent: 64, descent: 0, glyphs: [...partitionGlyphs, overflowGlyph]
  }), /font partition/i);
});
