const checksumTable = Uint32Array.from({ length: 256 }, (_, value) => {
  for (let bit = 0; bit < 8; bit++) value = (value >>> 1) ^ ((value & 1) ? 0xedb88320 : 0);
  return value >>> 0;
});

export function crc32(bytes) {
  let value = 0xffffffff;
  for (const byte of bytes) value = checksumTable[(value ^ byte) & 0xff] ^ (value >>> 8);
  return (value ^ 0xffffffff) >>> 0;
}

export function encodePack(font) {
  const glyphs = [...font.glyphs].sort((left, right) => left.code - right.code);
  if (font.size !== 24 || glyphs.length === 0 || glyphs.length > 65535) {
    throw new Error('Expected a bounded 24-pixel font');
  }
  let bytes = 32 + glyphs.length * 24;
  let previous = -1;
  const bitmaps = glyphs.map(glyph => {
    const { width, height, x, y } = glyph.bbox;
    if (!Number.isInteger(glyph.code) || glyph.code <= previous || glyph.code > 0x10ffff ||
        (glyph.code >= 0xd800 && glyph.code <= 0xdfff) ||
        ![width, height, x, y].every(Number.isInteger) ||
        width < 0 || height < 0 || width > 64 || height > 64 ||
        x < -64 || x > 64 || y < -64 || y > 64 ||
        glyph.advanceWidth < 0 || glyph.advanceWidth > 128 ||
        glyph.pixels.length !== height || glyph.pixels.some(row => row.length !== width)) {
      throw new Error('Invalid glyph geometry or codepoint');
    }
    previous = glyph.code;
    const bitmap = Buffer.alloc(Math.ceil(width * height / 2));
    let pixel = 0;
    for (const row of glyph.pixels) {
      for (const opacity of row) {
        if (!Number.isInteger(opacity) || opacity < 0 || opacity > 255) {
          throw new Error('Invalid glyph opacity');
        }
        bitmap[pixel >> 1] |= (opacity >> 4) << ((pixel & 1) ? 0 : 4);
        pixel++;
      }
    }
    bytes += bitmap.length;
    return bitmap;
  });
  if (bytes > 8 * 1024 * 1024) throw new Error('Font exceeds the 8 MiB QSPI font partition');
  const pack = Buffer.alloc(bytes);
  pack.write('SYFNT01\0', 0, 'ascii');
  pack.writeUInt32LE(bytes, 8);
  pack.writeUInt16LE(24, 16);
  pack.writeUInt16LE(4, 18);
  pack.writeUInt16LE(font.ascent - font.descent, 20);
  pack.writeUInt16LE(-font.descent, 22);
  pack.writeUInt32LE(glyphs.length, 24);
  pack.writeUInt32LE(32, 28);
  let bitmapOffset = 32 + glyphs.length * 24;
  glyphs.forEach((glyph, index) => {
    const record = 32 + index * 24;
    pack.writeUInt32LE(glyph.code, record);
    pack.writeUInt32LE(bitmapOffset, record + 4);
    pack.writeUInt32LE(bitmaps[index].length, record + 8);
    pack.writeUInt16LE(Math.round(glyph.advanceWidth), record + 12);
    pack.writeUInt16LE(glyph.bbox.width, record + 14);
    pack.writeUInt16LE(glyph.bbox.height, record + 16);
    pack.writeInt16LE(glyph.bbox.x, record + 18);
    pack.writeInt16LE(glyph.bbox.y, record + 20);
    bitmaps[index].copy(pack, bitmapOffset);
    bitmapOffset += bitmaps[index].length;
  });
  pack.writeUInt32LE(crc32(pack.subarray(16)), 12);
  return pack;
}
