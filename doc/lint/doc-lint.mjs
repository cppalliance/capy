#!/usr/bin/env node
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const PAGES_DIR = process.argv[2] ? path.resolve(process.argv[2]) : path.join(ROOT, 'modules/ROOT/pages');
const HEADERS_DIR = process.argv[3] ? path.resolve(process.argv[3]) : path.join(ROOT, '../include/boost/capy');

function walk(dir, ext, skipDir) {
  let out = [];
  for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, ent.name);
    if (ent.isDirectory()) {
      if (ent.name !== skipDir) out = out.concat(walk(p, ext, skipDir));
    } else if (ent.name.endsWith(ext)) out.push(p);
  }
  return out;
}

const DELIM = /^([-.+\/=_*])\1{3,}$/;
const SEE_LINE = /^(\s*)(\/\/\/)?\s*[@\\]see\b(.*)$/;
const SEE_REF = /[@\\]ref\s+[\w:~<>]+(?:\([^)]*\))?/g;
const NOT_REF = /^[@\\](?!ref\b)\w/;

function scanPage(lines, rel, fileDir, findings) {
  const stack = [];
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i], trimmed = line.trim();
    const d = DELIM.exec(trimmed);
    if (d) {
      const top = stack[stack.length - 1];
      if (top && '-+./'.includes(top.ch)) {
        if (d[1] === top.ch && trimmed.length === top.len) stack.pop();
      } else if (top && d[1] === top.ch && trimmed.length === top.len) {
        stack.pop();
      } else {
        stack.push({ ch: d[1], len: trimmed.length });
      }
      continue;
    }
    if (stack.length === 0 && /`(?:\+)?\[\[/.test(line)) {
      findings.ANCHOR.push({ file: rel, line: i + 1, message: 'escape `[[...]]` as `\\[[...]]` in backtick span' });
    }
    if (stack.some((b) => '-+./'.includes(b.ch)) || /^\s*\/\//.test(line)) continue;
    for (const m of line.matchAll(/xref:([^\s\[]+)\[/g)) {
      const target = m[1].split('#')[0];
      if (!target || target.includes(':')) continue;
      const baseDir = (target.startsWith('./') || target.startsWith('../')) ? fileDir : PAGES_DIR;
      if (!fs.existsSync(path.join(baseDir, target))) {
        findings.XREF.push({ file: rel, line: i + 1, message: `broken xref target '${m[1]}'` });
      }
    }
  }
}

function scanSeeLines(lines, rel, findings) {
  let open = false, slashes = false;
  const check = (text, i) => {
    const body = text.split('*/')[0];
    if (body.replace(SEE_REF, '').replace(/[\s,]/g, '') !== '') {
      findings.B6.push({ file: rel, line: i + 1, message: `@see entry without @ref: ${body.trim()}` });
    }
    return !text.includes('*/');
  };
  lines.forEach((l, i) => {
    const m = SEE_LINE.exec(l);
    if (m) { slashes = m[2] !== undefined; open = check(m[3], i); return; }
    if (!open) return;
    let text = l;
    if (slashes) {
      const s = /^\s*\/\/\/(.*)$/.exec(l);
      if (!s) { open = false; return; }
      text = s[1];
    }
    const t = text.trim();
    if (t === '' || t.startsWith('*/') || NOT_REF.test(t)) { open = false; return; }
    open = check(text, i);
  });
}

const findings = { ANCHOR: [], XREF: [], B6: [] };
for (const file of walk(PAGES_DIR, '.adoc')) {
  scanPage(fs.readFileSync(file, 'utf8').split(/\r?\n/), path.relative(PAGES_DIR, file), path.dirname(file), findings);
}
for (const file of walk(HEADERS_DIR, '.hpp', 'detail')) {
  scanSeeLines(fs.readFileSync(file, 'utf8').split(/\r?\n/), path.join('include/boost/capy', path.relative(HEADERS_DIR, file)), findings);
}

const summary = Object.fromEntries(Object.entries(findings).map(([k, v]) => [k, v.length]));
console.log(JSON.stringify({ summary, findings }, null, 2));
const total = Object.values(summary).reduce((a, b) => a + b, 0);
if (total > 0) {
  console.error(`doc-lint: ${total} finding(s)`);
  for (const [kind, list] of Object.entries(findings)) {
    for (const f of list) console.error(`  [${kind}] ${f.file}:${f.line} - ${f.message}`);
  }
  process.exit(1);
}
