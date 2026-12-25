// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * W12 (owner ruling 2026-12-21): STANDARD_SAMPLE_RATES and STANDARD_QUANTA, the last
 * two items of omx-contract's data/rates.json, are this library's (data/primitives/rates.json, beside the rates V25
 * moved). A move, not a change: each item's text is the golden frozen from omx-contract's data/rates.json at a027e6b2
 * (release 0.29.4), key for key and value for value, in the order it held them. The consumer's read is
 * omx-dsp/definitions.h, whose two lists are the very lines omx-contract/numbers.h rendered for them.
 */
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';
import { OC, loadData, renderC, resolveData } from './oc.mjs';
import { HERE, UNION, editData, relOf, scratchData, scratchDir } from './helpers.mjs';

const GOLDEN_TEXT = readFileSync(join(HERE, 'test/contract/golden/standard-rates.json'), 'utf8');
const GOLDEN = JSON.parse(GOLDEN_TEXT);
const NAMES = Object.keys(GOLDEN);
const OWN = join(HERE, 'data/primitives/rates.json');
const DEFS = (dir) => renderC(resolveData(loadData(dir)), { pkg: 'omx-dsp' }).find((f) => f.path === 'omx-dsp/definitions.h').text;
// the two lists as omx-contract/numbers.h (0.29.4) rendered them: a count line, its doc, and the initialiser
const LINES = [
  '#define OMX_STANDARD_QUANTA_COUNT 6u',
  '#define OMX_STANDARD_QUANTA_INIT { 32, 64, 128, 256, 512, 1024 }',
  '#define OMX_STANDARD_SAMPLE_RATES_COUNT 6u',
  '#define OMX_STANDARD_SAMPLE_RATES_INIT { 44100, 48000, 88200, 96000, 176400, 192000 }',
];

test('the owner is this library: both items live in its data/primitives/rates.json', () => {
  for (const n of NAMES) assert.equal(relOf(n), 'data/primitives/rates.json', n);
});

test('the items moved byte for byte and in their order: each is the golden as written, key order included', () => {
  const mine = JSON.parse(readFileSync(OWN, 'utf8'));
  for (const n of NAMES) assert.equal(JSON.stringify(mine[n], null, 2), JSON.stringify(GOLDEN[n], null, 2), n);
  const order = Object.keys(mine).filter((k) => NAMES.includes(k));
  assert.deepEqual(order, NAMES, 'the moved items keep the order omx-contract\'s data/rates.json held them in');
  // the text itself, each item's block as the file spells it at two spaces' indent
  const text = readFileSync(OWN, 'utf8');
  for (const n of NAMES) {
    const block = `  "${n}": ${JSON.stringify(GOLDEN[n], null, 2).replace(/\n/g, '\n  ')}`;
    assert.ok(text.includes(block), `${n}: the file's text is not the golden's`);
  }
});

test('omx-contract declares neither item', () => {
  const theirs = loadData(join(OC, 'data')).items;
  assert.ok(theirs.has('PARAM_SCALES'), 'the read holds omx-contract\'s domains');
  for (const n of NAMES) assert.ok(!theirs.has(n), n);
});

test('the consumer read: the compiled header gives the six rates and the six quanta from omx-dsp/definitions.h', () => {
  const dir = scratchDir('omx-dsp-standard-rates-');
  const src = join(dir, 'read.c');
  writeFileSync(src, `#include <stdio.h>
#include <omx-dsp/definitions.h>
int main(void) {
  static const unsigned r[] = OMX_STANDARD_SAMPLE_RATES_INIT;
  static const unsigned q[] = OMX_STANDARD_QUANTA_INIT;
  for (unsigned i = 0; i < OMX_STANDARD_SAMPLE_RATES_COUNT; i++) printf("r%u ", r[i]);
  for (unsigned i = 0; i < OMX_STANDARD_QUANTA_COUNT; i++) printf("q%u ", q[i]);
  printf("%u %u\\n", (unsigned)(sizeof r / sizeof *r), (unsigned)(sizeof q / sizeof *q));
  return 0;
}
`);
  execFileSync('cc', ['-std=c11', '-Wall', '-Werror', `-I${join(HERE, 'include')}`, `-I${join(OC, 'include')}`, '-o', join(dir, 'read'), src]);
  const out = execFileSync(join(dir, 'read'), { encoding: 'utf8' }).trim();
  const want = [...GOLDEN.STANDARD_SAMPLE_RATES.values.map((v) => `r${v}`), ...GOLDEN.STANDARD_QUANTA.values.map((v) => `q${v}`), '6 6'].join(' ');
  assert.equal(out, want);
});

test('the committed header (held equal to the render by `make definitions-check`) carries the lines numbers.h rendered', () => {
  const h = readFileSync(join(HERE, 'include/omx-dsp/definitions.h'), 'utf8');
  for (const l of LINES) assert.ok(h.includes(`${l}\n`), l);
});

test('the render of the union defines them in omx-dsp/definitions.h', () => {
  const h = DEFS(UNION);
  for (const l of LINES) assert.ok(h.includes(`${l}\n`), l);
});

test('sabotage: a union without an item renders a header without its defines', () => {
  for (const [n, macro] of [['STANDARD_SAMPLE_RATES', 'OMX_STANDARD_SAMPLE_RATES_INIT'], ['STANDARD_QUANTA', 'OMX_STANDARD_QUANTA_INIT']]) {
    const dir = scratchData();
    editData(dir, 'primitives/rates.json', (d) => { delete d[n]; });
    assert.ok(!DEFS(dir).includes(`#define ${macro} `), n);
  }
});
