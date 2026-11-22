import { readFileSync, writeFileSync, mkdirSync, existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { createHash } from 'node:crypto';
import { createRequire } from 'node:module';
import { execFileSync } from 'node:child_process';
import { encodePack } from './font-pack.mjs';

const directory = dirname(fileURLToPath(import.meta.url));
const root = resolve(directory, '..', '..');
const config = JSON.parse(readFileSync(join(root, 'config', 'fonts.json'), 'utf8'));
const require = createRequire(import.meta.url);
const collect = require('lv_font_conv/lib/collect_font_data.js');
const opentype = require('lv_font_conv/node_modules/opentype.js');
const build = join(directory, '.build');
const source = join(build, 'NotoSansCJKsc-Regular.otf');
const license = join(root, 'third_party', 'fonts', 'LICENSE');
mkdirSync(build, { recursive: true });
mkdirSync(dirname(license), { recursive: true });

function download(relative, destination) {
  execFileSync('curl.exe', [
    '--fail', '--location', '--retry', '2', '--output', destination,
    `https://raw.githubusercontent.com/${config.repository}/${config.revision}/${relative}`
  ], { stdio: 'inherit' });
}

async function main() {
  if (!existsSync(source)) download(config.source, source);
  download(config.license, license);
  const binary = readFileSync(source);
  const blob = createHash('sha1').update(`blob ${binary.length}\0`).update(binary).digest('hex');
  if (blob !== config.gitBlobSha1) throw new Error('Source font does not match the pinned Git blob');
  const parsed = opentype.parse(binary.buffer.slice(binary.byteOffset, binary.byteOffset + binary.byteLength));
  const args = {
    size: config.size, bpp: 4, no_kerning: true, lcd: false, lcd_v: false,
    use_color_info: false,
    font: [{
      source_path: config.source, source_bin: binary, autohint_off: false,
      autohint_strong: false,
      ranges: config.ranges.map(([first, last]) => ({ range: [first, last, first] }))
    }]
  };
  console.log('Rasterizing the pinned Latin/CJK repertoire at 24px/4bpp...');
  const font = await collect(args);
  const available = new Set(font.glyphs.map(glyph => glyph.code));
  for (const required of [32, 65, 97, 48, 0x4e2d, 0x6587, 0x97f3, 0x4e50]) {
    if (!available.has(required)) throw new Error(`Required glyph U+${required.toString(16)} is missing`);
  }
  if (font.glyphs.length < 20000) throw new Error('CJK coverage is incomplete');
  const pack = encodePack(font);
  const output = join(build, 'cjk24.bin');
  writeFileSync(output, pack);
  const report = {
    repository: config.repository, revision: config.revision, source: config.source,
    sourceSha256: createHash('sha256').update(binary).digest('hex'),
    copyright: parsed.names.copyright, license: 'SIL Open Font License 1.1',
    converter: config.converter, glyphs: font.glyphs.length, bytes: pack.length,
    lineHeight: font.ascent - font.descent, baseline: -font.descent,
    sha256: createHash('sha256').update(pack).digest('hex'),
    requestedRanges: config.ranges
  };
  writeFileSync(join(build, 'cjk24.json'), JSON.stringify(report, null, 2) + '\n');
  console.log(JSON.stringify(report, null, 2));
  console.log(`Font asset: ${output}`);
}

main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
