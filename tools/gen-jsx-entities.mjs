#!/usr/bin/env node
// 从 acorn-jsx 的 xhtml.js 生成 QuickJS JSX 解析用的命名实体表（C 头文件）。
//
// 宿主的 JSX 语义以 acorn-jsx 5.3.2 为准（ADR-0042），quickts 原生解析要
// 解出同一套 XHTML 1.0 命名实体，因此不手抄表，由本脚本生成。
//
// 用法：
//   node tools/gen-jsx-entities.mjs <acorn-jsx 包目录>/xhtml.js [--out <文件>]
//
// 不给 --out 时写到 stdout。生成物开头注明“生成文件，勿手改”、来源包与版本
// 以及生成命令；表按名称的字节序升序排列，供 ts_jsx_lookup_entity() 二分。
//
// acorn-jsx 的 xhtml.js 是 CommonJS 模块（module.exports = {...}），这里用
// createRequire 直接加载，和 acorn-jsx 运行时看到的是同一份数据。
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);

function usage(message) {
  if (message) console.error(message);
  console.error('用法: node tools/gen-jsx-entities.mjs <xhtml.js> [--out <文件>]');
  process.exit(2);
}

const args = process.argv.slice(2);
let source = null;
let out = null;
for (let i = 0; i < args.length; i++) {
  if (args[i] === '--out') {
    if (i + 1 >= args.length) usage('--out 需要一个文件路径');
    out = args[++i];
  } else if (args[i].startsWith('--')) {
    usage('未知参数: ' + args[i]);
  } else if (source === null) {
    source = args[i];
  } else {
    usage('多余的参数: ' + args[i]);
  }
}
if (!source) usage('缺少 xhtml.js 路径');

source = path.resolve(source);
if (!fs.existsSync(source)) usage('找不到文件: ' + source);

// 版本信息尽量从同目录的 package.json 取；取不到就写 unknown。
let version = 'unknown';
const packageJson = path.join(path.dirname(source), 'package.json');
if (fs.existsSync(packageJson)) {
  try {
    version = JSON.parse(fs.readFileSync(packageJson, 'utf8')).version || version;
  } catch {
    // 版本只是注释信息，读不到不影响生成。
  }
}

const table = require(source);
const entries = Object.keys(table).map((name) => {
  const value = table[name];
  const codePoints = Array.from(value);
  if (codePoints.length !== 1) {
    throw new Error(`实体 &${name}; 不是单个码点: ${JSON.stringify(value)}`);
  }
  const code = codePoints[0].codePointAt(0);
  // XHTML 1.0 表全在 BMP；code 用 uint16_t 存，省掉每个条目的对齐填充。
  if (code > 0xFFFF) throw new Error(`实体 &${name}; 超出 BMP: U+${code.toString(16)}`);
  return { name, code };
});
entries.sort((a, b) => Buffer.compare(Buffer.from(a.name, 'utf8'), Buffer.from(b.name, 'utf8')));

const lines = [];
lines.push('/* 生成文件，勿手改。');
lines.push(` * 来源：acorn-jsx ${version} 的 xhtml.js（XHTML 1.0 命名实体表，MIT）。`);
lines.push(' * 上游：https://github.com/acornjs/acorn-jsx');
lines.push(' * 生成命令：');
lines.push(' *   node tools/gen-jsx-entities.mjs <acorn-jsx>/xhtml.js > quickts_jsx_entities.h');
lines.push(' *');
lines.push(' * 表按名称的字节序升序排列；ts_jsx_lookup_entity() 用二分查找。');
lines.push(' * 数值实体（&#NN; / &#xHH;）不在这张表里，由 quickts_jsx.h 按 acorn 的');
lines.push(' * String.fromCharCode 语义处理（>0xFFFF 截到 16 位）。');
lines.push(' */');
lines.push('#ifndef QUICKTS_JSX_ENTITIES_H');
lines.push('#define QUICKTS_JSX_ENTITIES_H');
lines.push('');
lines.push('/* 名称与码点分两个平行数组：每个条目 8 + 2 字节，比 struct 少对齐填充。 */');
lines.push('static const char *const ts_jsx_entity_names[] = {');
for (const { name } of entries)
  lines.push(`    "${name}",`);
lines.push('};');
lines.push('');
lines.push('static const uint16_t ts_jsx_entity_codes[] = {');
for (const { code } of entries)
  lines.push(`    0x${code.toString(16).toUpperCase().padStart(4, '0')},`);
lines.push('};');
lines.push('');
lines.push('#define TS_JSX_ENTITY_COUNT (sizeof(ts_jsx_entity_names) / sizeof(ts_jsx_entity_names[0]))');
lines.push('#define TS_JSX_ENTITY_NONE 0xFFFFFFFFu');
lines.push('');
lines.push('#endif /* QUICKTS_JSX_ENTITIES_H */');
lines.push('');

const text = lines.join('\n');
if (out) {
  fs.writeFileSync(out, text, 'utf8');
  console.log(`已生成 ${out}（${entries.length} 个实体，acorn-jsx ${version}）`);
} else {
  process.stdout.write(text);
}
