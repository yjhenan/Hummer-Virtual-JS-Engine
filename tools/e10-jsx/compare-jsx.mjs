#!/usr/bin/env node
// E10 第二阶段前半：原生 JSX 与宿主 acorn 的可重复对拍。
//
// 每个用例是「前置桩 + 片段」的一份完整源码。同一份输入：
//   - 宿主路径：vendor/acorn + acorn-jsx 5.3.2 + module-transform.js，
//     取出转换后的代码，再用 qjs 跑（不带 QJS_JSX）；
//   - 原生路径：原样交给 qjs（QJS_JSX=1），模块用例再加 QJS_REJECT_TLA=1。
// 比较求值后的 __wsJsx 调用树（stdout）以及报错与否与报错行号。列号、
// 文案只记录不判失败（acorn 按 UTF-16、QuickJS 按 UTF-8，边界列会有差异）。
//
// 另外重跑 build/works/examples 下 73 个构建产物：两条路径都要编译成功，
// 且 acorn 输出的换行数必须与源码一致（行号保持）。
//
// 依赖：
//   - qjs 与 compile-module：sh tools/e10-jsx/build-desktop.sh
//   - 宿主 vendor：默认 <widget-script>/android/core/build/.../mergeDebugAssets/
//     widget-script/vendor；可用 WS_VENDOR 覆盖。
// 环境变量：
//   QJS            原生 qjs.exe（默认 .tooling/e10-jsx/qjs.exe）
//   QJS_COMPILE    compile-module.exe（默认 .tooling/e10-jsx/compile-module.exe）
//   WIDGET_SCRIPT  widget-script 仓库（默认 ../widget-script）
//   WS_VENDOR      含 acorn/acorn.js 与 acorn-jsx/acorn-jsx.js 的目录
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import cp from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const WIDGET_SCRIPT = process.env.WIDGET_SCRIPT || path.resolve(ROOT, '../widget-script');
const VENDOR = process.env.WS_VENDOR || path.join(
  WIDGET_SCRIPT, 'android/core/build/intermediates/assets/debug/mergeDebugAssets/widget-script/vendor');
const QJS = process.env.QJS || path.join(ROOT, '.tooling/e10-jsx/qjs.exe');
const QJS_COMPILE = process.env.QJS_COMPILE || path.join(ROOT, '.tooling/e10-jsx/compile-module.exe');

for (const [label, file] of [
  ['qjs', QJS],
  ['compile-module', QJS_COMPILE],
  ['acorn', path.join(VENDOR, 'acorn/acorn.js')],
  ['acorn-jsx', path.join(VENDOR, 'acorn-jsx/acorn-jsx.js')],
  ['module-transform.js', path.join(WIDGET_SCRIPT, 'script-sdk/host-assets/widget-script/module-transform.js')],
]) {
  if (!fs.existsSync(file)) {
    console.error(`缺少 ${label}: ${file}`);
    process.exit(2);
  }
}

// 宿主同一份解析器与转换器。
globalThis.acorn = require(path.join(VENDOR, 'acorn/acorn.js'));
require(path.join(VENDOR, 'acorn-jsx/acorn-jsx.js'));
require(path.join(WIDGET_SCRIPT, 'script-sdk/host-assets/widget-script/module-transform.js'));

const PRELUDE = `class E10Node { constructor(key) { this.key = key; } }
class View extends E10Node {}
class Text extends E10Node {}
class Span extends E10Node {}
class Image extends E10Node {}
const ui = { Card: class Card extends E10Node {} };
ui.Card.__e10name = 'ui.Card';
function LabelRow(props) { return { comp: 'LabelRow', props: props }; }
function expand(list) { const out = []; for (const c of list) { if (Array.isArray(c)) { for (const x of c) out.push(x); } else out.push(c); } return out; }
function __wsJsx(tag, props, ...children) {
  children = expand(children);
  if (typeof tag === 'string') return { type: tag, props: props, children: children };
  if (typeof tag === 'function') {
    if (tag.prototype instanceof E10Node) return { type: tag.__e10name || tag.name, props: props, children: children };
    return tag(Object.assign({}, props || {}, { children: children }));
  }
  return { type: String(tag), props: props, children: children };
}
`;

// mode: 'script'（默认）或 'module'（顶层 await 用例）。
const CASES = [
  // —— 第 7 节的 39 个原有对照 ——
  ['basic', `const k = 'row';
globalThis.result = <View key={k}><Text>hi</Text></View>;`],
  ['attrs', `const k = 'row', fn = () => 1;
globalThis.result = <View key={k} style={{ fontSize: 14 }} onTap={fn} flag />;`],
  ['text-whitespace', `globalThis.result = <Text key="t">
  a
  b
</Text>;`],
  ['text-inline-space', `const n = 3;
globalThis.result = <Text key="t">{n} items<Span>x</Span> <Span>y</Span></Text>;`],
  ['fragment-child', `globalThis.result = <View key="v"><><Text key="a">A</Text><Text key="b">B</Text></></View>;`],
  ['fragment-root', `globalThis.result = <><Text key="a">A</Text></>;`],
  ['spread-order', `const p = { key: 't', style: { fontSize: 12 } };
globalThis.result = <Text {...p} style={{ fontSize: 20 }}>x</Text>;`],
  ['spread-none', `const p = { a: 1 };
globalThis.result = <View {...p} />;`],
  ['member-tag', `globalThis.result = <ui.Card key="c">x</ui.Card>;`],
  ['member-tag-upper', `const Comp = { Inner: class Inner extends E10Node {} };
globalThis.result = <Comp.Inner key="c" />;`],
  ['lowercase-tag', `globalThis.result = <div key="d">x</div>;`],
  ['namespaced-attr', `globalThis.result = <View xml:lang="zh" key="v" />;`],
  ['empty-expr-attr', `globalThis.result = <View key="v" x={} />;`],
  ['entities', `globalThis.result = <Text key="t" title="a&amp;b">&lt;&gt;&amp;&nbsp;&#65;&#x42;</Text>;`],
  ['nested-expressions', `const items = ['a', 'b'], on = true;
globalThis.result = <View key="v">{items.map((item, i) => <Text key={'t' + i}>{item}</Text>)}{on && <Text key="yes">yes</Text>}</View>;`],
  // —— E10 转正前回归：预扫描跨 JSX（括号包裹的元素、map 箭头函数、
  //    默认参数、嵌套、条件）不能留下 pending 异常，值要与 acorn 一致 ——
  ['map-arrow-paren-body', `const items = ['a', 'b'];
globalThis.result = <View key="v">{items.map((item, i) => (<Text key={'t' + i}>{item}</Text>))}</View>;`],
  ['arrow-jsx-paren-body', `const f = (x) => (<Text>{x}</Text>);
globalThis.result = f('z');`],
  ['arrow-default-jsx', `const f = (a = (<Text>d</Text>)) => a;
globalThis.result = f();`],
  ['paren-nested-jsx', `globalThis.result = (<View key="v"><Text key="t"><Span key="s">x</Span></Text></View>);`],
  ['conditional-paren-jsx', `const on = true;
globalThis.result = on ? (<Text key="y">yes</Text>) : (<View key="n">no</View>);`],
  ['map-arrow-conditional', `const items = [1, 0];
globalThis.result = items.map((x) => (x ? <Text key={x}>y</Text> : <Span key={x}>n</Span>));`],
  ['function-component', `globalThis.result = <LabelRow key="fn" label="L" value="V">child</LabelRow>;`],
  ['nested-jsx-attr', `globalThis.result = <View key="v" icon=<Image key="i" src="x.svg" /> />;`],
  ['no-attrs-null', `globalThis.result = <View key="v"><Text>x</Text></View>;`],
  ['tag-comments', `globalThis.result = <View /* c1 */ key="v" // c2
  />;`],
  ['multiple-roots', `const a = <Text key="a">A</Text>;
const b = <Text key="b">B</Text>;
globalThis.result = [a, b];`],
  ['bool-and-null', `globalThis.result = <View key="v" a b={false} c={null} d={undefined} />;`],
  ['deep-nest', `globalThis.result = <View key="a"><Text key="b"><Span key="c">{1 + 2}</Span></Text></View>;`],
  ['tab-text', `globalThis.result = <Text key="t">a\tb</Text>;`],
  ['nbsp-text', `globalThis.result = <Text key="t">a&nbsp;b</Text>;`],
  ['spread-null', `globalThis.result = <View key="v" {...null} />;`],
  ['spread-undefined', `globalThis.result = <View key="v" {...undefined} />;`],
  ['spread-multi', `const a = { x: 1 }, b = { x: 2, y: 3 };
globalThis.result = <View a="0" {...a} b="1" {...b} c="2" />;`],
  ['data-attr', `globalThis.result = <View key="v" data-x="1" aria-label="x" />;`],
  ['empty-child', `globalThis.result = <View key="v">{}{/* c */}<Text>x</Text></View>;`],
  ['brace-in-text', `globalThis.result = <Text key="t">a } b</Text>;`],
  ['gt-in-text', `globalThis.result = <Text key="t">a > b</Text>;`],
  ['copy-entity', `globalThis.result = <Text key="t" title="&copy;">&copy;&#169;</Text>;`],
  ['dashed-tag', `globalThis.result = <my-widget key="d" />;`],
  ['colon-tag', `globalThis.result = <svg:rect key="d" />;`],
  ['dollar-tag', `const $Foo = class $Foo extends E10Node {};
globalThis.result = <$Foo key="d" />;`],
  ['underscore-tag', `const _Foo = class _Foo extends E10Node {};
globalThis.result = <_Foo key="d" />;`],
  ['deep-member-tag', `const A = { B: { C: class C extends E10Node {} } };
globalThis.result = <A.B.C key="d" />;`],
  ['attr-empty-string', `globalThis.result = <View key="v" x="" y='' />;`],
  ['multiline-spaces', `globalThis.result = <Text key="t">
    a  b
      c
</Text>;`],

  // —— 第二阶段前半新增：Fragment、实体、文本、标签/属性规则 ——
  ['fragment-empty', `globalThis.result = <View key="v"><></></View>;`],
  ['fragment-attr-value', `globalThis.result = <View key="v" icon=<><Image key="i" /></> />;`],
  ['fragment-nested', `globalThis.result = <><View key="v"><><Text key="t">x</Text></></View></>;`],
  ['entity-named-sample', `globalThis.result = <Text key="t">&copy;&reg;&trade;&hellip;&mdash;&AElig;&hearts;&zwj;</Text>;`],
  ['entity-numeric', `globalThis.result = <Text key="t">&#65;&#x42;&#X43;&#;&#x;</Text>;`],
  ['entity-hex-over-ffff', `globalThis.result = <Text key="t">&#x1F600;</Text>;`],
  ['entity-dec-over-ffff', `globalThis.result = <Text key="t">&#65536;</Text>;`],
  ['entity-dec-max', `globalThis.result = <Text key="t">&#1114111;</Text>;`],
  ['entity-hex-beyond-max', `globalThis.result = <Text key="t">&#x110000;</Text>;`],
  ['entity-surrogate', `globalThis.result = <Text key="t">&#xD800;</Text>;`],
  ['entity-surrogate-pair', `globalThis.result = <Text key="t">&#xD83D;&#xDE00;</Text>;`],
  ['entity-unknown', `globalThis.result = <Text key="t">&unknown;&AMP;&abcdefghi;</Text>;`],
  ['entity-too-long', `globalThis.result = <Text key="t">&abcdefghij;</Text>;`],
  ['entity-in-attr', `globalThis.result = <Text key="t" title="&copy;&#x1F600;&unknown;" />;`],
  ['text-tabs', `globalThis.result = <Text key="t">a\tb\t\tc</Text>;`],
  ['text-crlf', `globalThis.result = <Text key="t">a\r\nb</Text>;`],
  ['text-lone-cr', `globalThis.result = <Text key="t">a\rb</Text>;`],
  ['text-trim-tabs', `globalThis.result = <Text key="t">
\t a \t
\t b \t
</Text>;`],
  ['text-nbsp-only', `globalThis.result = <Text key="t"> &nbsp; </Text>;`],
  ['text-numeric-newline', `globalThis.result = <Text key="t">a&#10;b</Text>;`],
  ['spread-empty', `globalThis.result = <View key="v" {...} />;`],
  ['unicode-attr', `globalThis.result = <View key="v" 中文="x" />;`],
  ['digit-attr', `globalThis.result = <View key="v" 1a="x" />;`],
  ['dot-attr', `globalThis.result = <View key="v" a.b="x" />;`],
  ['tag-space', `globalThis.result = < View key="v" />;`],
  ['closing-space', `globalThis.result = <View key="v">x< /View>;`],
  ['fragment-space', `globalThis.result = < >x< />;`],
  ['plain-no-jsx', `globalThis.result = 1 + 2;`],
  ['jsx-then-syntax-error', `const el = <View key="v" />;
const = 1;`],
  // 顶层 await：宿主转换期拒绝，原生在模块解析期拒绝；嵌套函数里允许。
  ['tla-await', `globalThis.result = <Text key="t">x</Text>;
await 1;`, 'module'],
  ['tla-for-await', `for await (const x of []) {}
globalThis.result = <Text key="t">x</Text>;`, 'module'],
  ['tla-nested-ok', `async function f() {
  for await (const x of []) { return x; }
  return await Promise.resolve(1);
}
void f;
globalThis.result = <Text key="t">ok</Text>;`, 'module'],
];

function runQjs(file, { jsx, tla, module }) {
  const env = Object.assign({}, process.env);
  if (jsx) env.QJS_JSX = '1'; else delete env.QJS_JSX;
  if (tla) env.QJS_REJECT_TLA = '1'; else delete env.QJS_REJECT_TLA;
  const args = module ? ['-m', file] : [file];
  const r = cp.spawnSync(QJS, args, { encoding: 'utf8', env, timeout: 30000 });
  return { status: r.status, out: (r.stdout || '').trim(), err: (r.stderr || '').trim() };
}

function parseNativeError(stderr) {
  const m = /:(\d+):(\d+)/.exec(stderr || '');
  const first = (stderr || '').split(/\r?\n/)[0] || '';
  return {
    line: m ? Number(m[1]) : null,
    col: m ? Number(m[2]) : null,
    message: first.replace(/^SyntaxError:\s*/, '').trim(),
  };
}

function parseTransformError(error) {
  const m = /^(\d+):(\d+):\s*([\s\S]*)$/.exec(error || '');
  if (!m) return { line: null, col: null, message: (error || '').trim() };
  return { line: Number(m[1]), col: Number(m[2]), message: m[3].trim() };
}

function evalAcorn(source, mode) {
  const ok = globalThis.__wsTransform.module(source);
  if (!ok) {
    return { ok: false, ...parseTransformError(globalThis.__wsTransform.moduleResult('error')) };
  }
  let code = globalThis.__wsTransform.moduleResult('code');
  const jsx = globalThis.__wsTransform.moduleResult('jsx') === 'true';
  if (!code) code = source;
  return { ok: true, code, jsx };
}

function evalNative(source, mode, dir, name) {
  const file = path.join(dir, name + (mode === 'module' ? '.mjs' : '.js'));
  fs.writeFileSync(file, source, 'utf8');
  const r = runQjs(file, { jsx: true, tla: mode === 'module', module: mode === 'module' });
  if (r.status !== 0) return { ok: false, ...parseNativeError(r.err), stderr: r.err };
  // compile-module 在成功编译后检查 pending 异常；预扫描残留会以 PENDING 失败。
  const pendingFile = path.join(dir, name + '.pending.js');
  fs.writeFileSync(pendingFile, source, 'utf8');
  const probe = cp.spawnSync(QJS_COMPILE, [pendingFile], { encoding: 'utf8', timeout: 30000 });
  if (probe.status !== 0 && /(^|\n)PENDING /.test(probe.stderr || '')) {
    return { ok: true, out: r.out, pending: (probe.stderr || '').trim() };
  }
  return { ok: true, out: r.out };
}

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'e10-jsx-'));
const report = [];
let same = 0;
const remaining = [];
for (const [name, snippet, mode = 'script'] of CASES) {
  const source = PRELUDE + snippet + '\nprint(JSON.stringify(globalThis.result));\n';
  const acornTransform = evalAcorn(source, mode);
  let acorn;
  if (!acornTransform.ok) {
    acorn = acornTransform;
  } else {
    const file = path.join(dir, name + '.acorn' + (mode === 'module' ? '.mjs' : '.js'));
    fs.writeFileSync(file, acornTransform.code, 'utf8');
    const r = runQjs(file, { jsx: false, tla: false, module: mode === 'module' });
    acorn = r.status === 0
      ? { ok: true, out: r.out }
      : { ok: false, ...parseNativeError(r.err), stderr: r.err };
  }
  const native = evalNative(source, mode, dir, name);

  let isSame;
  let note = '';
  if (native.ok && native.pending) {
    isSame = false;
    note = `原生残留 pending 异常 ${native.pending}`;
  } else if (acorn.ok && native.ok) {
    isSame = acorn.out === native.out;
    if (!isSame) note = '值不同';
  } else if (!acorn.ok && !native.ok) {
    isSame = acorn.line === native.line;
    if (acorn.col !== native.col) note += `列 ${acorn.col}/${native.col} `;
    if (acorn.message !== native.message) note += '文案不同 ';
  } else {
    isSame = false;
    note = acorn.ok ? '宿主放行、原生报错' : '宿主报错、原生放行';
  }
  report.push({ name, mode, isSame, acorn, native, note });
  if (isSame) {
    same++;
    console.log(`SAME  ${name}`);
  } else {
    console.log(`DIFF  ${name}  [${mode}] ${note}`);
    console.log(`  acorn : ${acorn.ok ? 'ok  ' + acorn.out.slice(0, 160) : `${acorn.line}:${acorn.col}: ${acorn.message}`}`);
    console.log(`  native: ${native.ok ? (native.pending ? 'PENDING ' + native.pending : 'ok  ' + native.out.slice(0, 160)) : `${native.line}:${native.col}: ${native.message}`}`);
  }
  const colDiff = !acorn.ok && !native.ok && acorn.col !== native.col;
  const msgDiff = !acorn.ok && !native.ok && acorn.message !== native.message;
  if (isSame && (colDiff || msgDiff)) {
    remaining.push(`${name}: 行 ${acorn.line}/${native.line}，列 ${acorn.col}/${native.col}，文案${msgDiff ? '不同' : '相同'}` +
      (msgDiff ? `\n    acorn : ${acorn.message}\n    native: ${native.message}` : ''));
  }
}

console.log(`\n用例 ${report.length} 个：一致 ${same}，不一致 ${report.length - same}`);
if (remaining.length > 0) {
  console.log(`\n同语义、位置/文案有差异（${remaining.length} 项）：`);
  for (const line of remaining) console.log('  - ' + line);
}

// —— build/works/examples：两条路径都要编译成功，acorn 输出换行数与源码一致 ——
let examplesFailed = 0;
const examplesDir = path.join(WIDGET_SCRIPT, 'build/works/examples');
if (fs.existsSync(examplesDir)) {
  const files = [];
  (function walk(d) {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) walk(p);
      else if (e.name.endsWith('.js')) files.push(p);
    }
  })(examplesDir);
  let acornOk = 0, nativeOk = 0, bothOk = 0, jsxFiles = 0;
  const lineBad = [], acornBad = [], nativeBad = [];
  for (const file of files) {
    const src = fs.readFileSync(file, 'utf8');
    const rel = path.relative(WIDGET_SCRIPT, file).replace(/\\/g, '/');
    const t = evalAcorn(src, 'script');
    const native = cp.spawnSync(QJS_COMPILE, [file], { encoding: 'utf8' });
    const nOk = native.status === 0;
    if (t.ok) acornOk++; else acornBad.push(`${rel} ${t.line}:${t.col} ${t.message}`);
    if (nOk) nativeOk++; else nativeBad.push(`${rel} ${(native.stderr || '').split('\n')[0]}`);
    if (t.ok && nOk) bothOk++;
    if (t.ok) {
      const code = t.code || src;
      if ((code.match(/\n/g) || []).length !== (src.match(/\n/g) || []).length) lineBad.push(rel);
      if (t.jsx) jsxFiles++;
    }
  }
  console.log(`\nbuild/works/examples：${files.length} 个 .js，含 JSX ${jsxFiles} 个；` +
    `acorn 通过 ${acornOk}，原生通过 ${nativeOk}，两边都通过 ${bothOk}`);
  console.log(`acorn 输出换行数与源码不一致：${lineBad.length}`);
  for (const rel of lineBad) console.log('  LINES ' + rel);
  for (const x of acornBad) console.log('  ACORN-FAIL ' + x);
  for (const x of nativeBad) console.log('  NATIVE-FAIL ' + x);
  if (lineBad.length > 0 || acornBad.length > 0 || nativeBad.length > 0) examplesFailed = 1;
} else {
  console.log(`\nSKIP build/works/examples：找不到 ${examplesDir}`);
}

fs.rmSync(dir, { recursive: true, force: true });
process.exitCode = (same === report.length && examplesFailed === 0) ? 0 : 1;
