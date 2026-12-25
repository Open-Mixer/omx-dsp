// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * The CURVE_* words are written once, in data/primitives/curve.json: include/omx-dsp/curve_words.h and
 * shapes/curve-io.schema.json are tools/curve-words.mjs's render of it, and neither a word added to the data nor a word
 * edited in a render passes.
 */
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cpSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { test } from 'node:test';
import { HERE, scratchDir } from './helpers.mjs';

const TOOL = join(HERE, 'tools/curve-words.mjs');
const HEADER = 'include/omx-dsp/curve_words.h';
const SCHEMA = 'shapes/curve-io.schema.json';
const FILES = ['data/primitives/curve.json', 'tools/curve-io.schema.in.json', HEADER, SCHEMA];

const run = (...args) => {
  const r = spawnSync(process.execPath, [TOOL, ...args], { encoding: 'utf8' });
  return { status: r.status, out: r.stdout + r.stderr };
};

/** A scratch tree of the tool's files, `rel` edited by `edit`, which must change it. */
function planted(rel, edit) {
  const dir = scratchDir('omx-dsp-curve-words-');
  for (const f of FILES) { mkdirSync(dirname(join(dir, f)), { recursive: true }); cpSync(join(HERE, f), join(dir, f)); }
  const was = readFileSync(join(dir, rel), 'utf8');
  const now = edit(was);
  assert.notEqual(now, was, `the plant in ${rel} matched nothing`);
  writeFileSync(join(dir, rel), now);
  return run('--check', '--root', dir);
}

test('the committed header and schema are the render of the data', () => {
  const r = run('--check');
  assert.equal(r.status, 0, r.out);
});

test('sabotage: a role added to the data turns both files red until they are written again', () => {
  const r = planted(FILES[0], (s) => { const d = JSON.parse(s); d.CURVE_ROLES.ids.push('plantedRole'); return JSON.stringify(d); });
  assert.equal(r.status, 1, r.out);
  for (const f of [HEADER, SCHEMA]) assert.ok(r.out.includes(`${f} differs`), r.out);
});

for (const [rel, from, to] of [[HEADER, '"peaking"', '"bell"'], [SCHEMA, '"knee_start"', '"kneeStart"']]) {
  test(`sabotage: a word edited in ${rel} is named`, () => {
    const r = planted(rel, (s) => s.replace(from, to));
    assert.equal(r.status, 1, r.out);
    assert.ok(r.out.includes(`${rel} differs`), r.out);
  });
}

test('sabotage: a template that names a set the data does not hold is refused', () => {
  const r = planted(FILES[1], (s) => s.replace('"CURVE_LEGS"', '"CURVE_LIMBS"'));
  assert.notEqual(r.status, 0, r.out);
  assert.ok(r.out.includes('CURVE_LIMBS is no set'), r.out);
});
