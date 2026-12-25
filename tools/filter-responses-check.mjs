#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
//
// filter-responses-check.mjs — the section kinds the EQ design builds have one home: omx-contract's PARAM_FILTER_RESPONSES
// (its param domain, contract.d/param/param.json; Open-Mixer/omx-contract#208, omx-dsp#170). omx-dsp types the list
// nowhere: enum omx_eq_kind takes each code from the item's render, the X-macro OMX_PARAM_FILTER_RESPONSES(X) of
// <omx_vocabulary.h>, and no item of data/ holds the words again.
//
//   node tools/filter-responses-check.mjs <omx-contract checkout> [<data dir> <eq design header>]
//
// Findings, each named:
//   - an item of data/ (a set's ids, a list's values, a words item's words, at any depth) holding every word of the
//     item: the list typed again (BIQUAD_KINDS was one);
//   - an OMX_BIQUAD_KINDS_ name in the header: the copy's render, read again;
//   - an OMX_EQ_ kind of enum omx_eq_kind set to a number, or to anything but its OMX_FILTER_RESPONSE_ code;
//   - a header that does not expand OMX_PARAM_FILTER_RESPONSES(X), or misses a kind's member;
//   - a band-shape item (BAND_SHAPE_ITEMS below: an EQ's and a dynamic EQ's band types, the curve's shapes) holding an id
//     the item does not hold, or a word of it spelled another way (`bell`, `lowshelf`): each is a declared subset of the
//     words, spelled the same (owner ruling 2026-12-21, audit N3); only the states it names, which draw no filter, are its own;
//   - a band-shape item's label naming a bell (`Bell`): peaking is the one word, the label too (owner ruling 2026-12-21);
//   - an id (a set's or a choice's `ids`) anywhere in data/ spelled as a word of the item in another case (`lowshelf`).
// Exit 0 clean; 1 a finding; 2 usage or environment (no checkout, no item), never a pass.
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join, relative, resolve } from 'node:path';

const HERE = resolve(import.meta.dirname, '..');
const argv = process.argv.slice(2);
if (argv.length !== 1 && argv.length !== 3) {
  console.error('usage: filter-responses-check.mjs <omx-contract checkout> [<data dir> <eq design header>]');
  process.exit(2);
}
const [oc, dataDir = join(HERE, 'data'), header = join(HERE, 'include/omx-dsp/eq_design.h')] = argv;

let words;
try {
  const item = JSON.parse(readFileSync(join(oc, 'contract.d/param/param.json'), 'utf8')).components?.schemas?.PARAM_FILTER_RESPONSES;
  words = item?.oneOf?.map((w) => w.const);
} catch (e) {
  console.error(`filter-responses-check: no omx-contract param domain at ${oc}: ${e.message}`);
  process.exit(2);
}
if (!Array.isArray(words) || words.length === 0) {
  console.error(`filter-responses-check: ${oc}/contract.d/param/param.json has no PARAM_FILTER_RESPONSES words item (omx-contract#208)`);
  process.exit(2);
}

/**
 * The band-shape items of data/, each a declared subset of PARAM_FILTER_RESPONSES spelled the same, in its own order (a
 * port's integer, a shape's value): the file, how to find the item, and the ids it keeps that are no filter response.
 */
const BAND_SHAPE_ITEMS = [
  { file: 'kernels/eq.json', control: 'bandType', states: [] },
  { file: 'kernels/dyneq.json', control: 'bandType', states: [] },
  { file: 'primitives/curve.json', item: 'CURVE_SHAPES', states: ['off', 'unshaped'] },
];

const findings = [];
const holdsAll = (list) => words.every((w) => list.includes(w));

/** Every array of strings and every object's keys under `v`, with its JSON pointer. */
function scan(rel, v, at) {
  if (Array.isArray(v)) {
    if (v.every((x) => typeof x === 'string') && holdsAll(v)) findings.push(`${rel}${at}: holds every word of PARAM_FILTER_RESPONSES again (${v.join(', ')}): name omx-contract's item, never type it`);
    v.forEach((x, i) => scan(rel, x, `${at}/${i}`));
  } else if (v && typeof v === 'object') {
    if (at.endsWith('/words') && holdsAll(Object.keys(v))) findings.push(`${rel}${at}: words every word of PARAM_FILTER_RESPONSES again: name omx-contract's item, never type it`);
    for (const [k, x] of Object.entries(v)) scan(rel, x, `${at}/${k}`);
  }
}

function walk(dir) {
  for (const name of readdirSync(dir).sort()) {
    const p = join(dir, name);
    if (statSync(p).isDirectory()) walk(p);
    else if (name.endsWith('.json')) scan(relative(HERE, p) || p, JSON.parse(readFileSync(p, 'utf8')), '#');
  }
}
walk(dataDir);

for (const b of BAND_SHAPE_ITEMS) {
  const p = join(dataDir, b.file);
  const name = b.item ?? `controls[${b.control}]`;
  let ids, labels;
  try {
    const doc = JSON.parse(readFileSync(p, 'utf8'));
    const at = b.item ? doc[b.item] : doc.controls?.find((c) => c.name === b.control);
    ids = at?.ids;
    labels = at?.labels ?? [];
  } catch (e) {
    console.error(`filter-responses-check: cannot read ${p}: ${e.message}`);
    process.exit(2);
  }
  if (!Array.isArray(ids)) {
    console.error(`filter-responses-check: ${relative(HERE, p) || p} has no ${name} ids: the band-shape item moved, name it here`);
    process.exit(2);
  }
  for (const id of ids) {
    if (words.includes(id) || b.states.includes(id)) continue;
    findings.push(`${relative(HERE, p) || p}#${name}: '${id}' is no word of PARAM_FILTER_RESPONSES: a band shape is spelled as omx-contract's item spells it`);
  }
  for (const l of labels) if (/\bbell\b/i.test(l)) findings.push(`${relative(HERE, p) || p}#${name}: label '${l}' names a bell: the shape is peaking, one word (owner ruling 2026-12-21)`);
}

/** Every id list in data/ (a set's or a choice's `ids`; labels are prose) against the words, case folded: a word spelled in
 * another case is the word typed again. */
function folds(rel, v, at) {
  if (Array.isArray(v)) {
    if (at.endsWith('/ids')) for (const x of v) {
      if (typeof x !== 'string') continue;
      const w = words.find((w) => w !== x && w.toLowerCase() === x.toLowerCase());
      if (w) findings.push(`${rel}${at}: '${x}' is ${w} of PARAM_FILTER_RESPONSES spelled another way`);
    }
    v.forEach((x, i) => folds(rel, x, `${at}/${i}`));
  } else if (v && typeof v === 'object') for (const [k, x] of Object.entries(v)) folds(rel, x, `${at}/${k}`);
}
(function walkFolds(dir) {
  for (const name of readdirSync(dir).sort()) {
    const p = join(dir, name);
    if (statSync(p).isDirectory()) walkFolds(p);
    else if (name.endsWith('.json')) folds(relative(HERE, p) || p, JSON.parse(readFileSync(p, 'utf8')), '#');
  }
})(dataDir);

const text = readFileSync(header, 'utf8');
const hrel = relative(HERE, header) || header;
if (/OMX_BIQUAD_KINDS_/.test(text)) findings.push(`${hrel}: reads OMX_BIQUAD_KINDS_, the render of a copy of PARAM_FILTER_RESPONSES`);
if (!/OMX_PARAM_FILTER_RESPONSES\(/.test(text)) findings.push(`${hrel}: does not expand OMX_PARAM_FILTER_RESPONSES(X), the render of omx-contract's item`);
const body = /enum omx_eq_kind \{([^}]*)\}/.exec(text)?.[1];
if (body === undefined) findings.push(`${hrel}: has no enum omx_eq_kind`);
else {
  const members = [...body.matchAll(/\b(OMX_EQ_[A-Z0-9_]+)\s*=\s*([^,/\n]+)/g)].map((m) => [m[1], m[2].trim()]);
  for (const [name, value] of members) {
    if (!/^OMX_FILTER_RESPONSE_[A-Z0-9_]+$/.test(value)) findings.push(`${hrel}: ${name} = ${value}: a kind takes its code from omx-contract's item (OMX_FILTER_RESPONSE_<NAME>), never a number or a copy`);
  }
  const snake = (w) => w.replace(/([a-z0-9])([A-Z])/g, '$1_$2').toUpperCase();
  const used = new Set(members.map(([, v]) => v));
  for (const w of words) if (!used.has(`OMX_FILTER_RESPONSE_${snake(w)}`)) findings.push(`${hrel}: enum omx_eq_kind has no kind for ${w} (OMX_FILTER_RESPONSE_${snake(w)})`);
}

for (const f of findings) console.error(`filter-responses-check: ${f}`);
if (findings.length) process.exit(1);
console.log(`filter-responses-check: ${words.length} words of PARAM_FILTER_RESPONSES, typed nowhere in ${relative(HERE, dataDir) || dataDir}, read by ${hrel}`);
