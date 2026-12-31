// Node exercises the same no-import module and wrapper used by the browser.
import { readFileSync, readdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { spawnSync } from 'node:child_process';
import assert from 'node:assert/strict';
import { loadSub } from '../tools/embedded/sub.mjs';

const tmp = mkdtempSync(join(tmpdir(), 'SUB embedded '));
const binary = join(tmp, 'program.wasm');
function compile(source, ...flags) {
  const result = spawnSync('./subc', [source, '--native', '--target', 'wasm32', '-o', binary, ...flags],
                           {encoding: 'utf8', timeout: 30000,
                            env: {...process.env, PATH: tmp, SUB_CLANG: 'missing', SUB_LLVM: 'missing'}});
  assert.equal(result.status, 0, result.stderr || String(result.error));
  const bytes = readFileSync(binary);
  const module = new WebAssembly.Module(bytes);
  assert.deepEqual(WebAssembly.Module.imports(module), []);
  return bytes;
}

try {
  const run = await loadSub(compile('examples/embedded_router.sb'));
  assert.deepEqual(run('find document'), {status: 0, output: 'search\n'});
  assert.equal(run('calculate total').output, 'calculator\n');
  assert.equal(run('other').output, 'clarify\n');
  assert.equal(run('').status, 64);
  assert.equal(run('find').status, 0);
  const source = join(tmp, 'input.sb');
  writeFileSync(source, 'let a = args()\nprintln(a[0])');
  const bytes = compile(source, '-O0');
  const echo = await loadSub(bytes);
  assert.equal(echo('🧮').output, '🧮\n');
  assert.equal(echo('a'.repeat(65535)).output.length, 65536);
  assert.equal(echo('a'.repeat(65536)).status, 70);
  assert.equal(echo('embedded\0nul').status, 64);
  assert.equal(echo('ok').output, 'ok\n');
  const raw = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports;
  assert.equal(raw.sub_run(65537), 64);
  writeFileSync(source, 'println(read_file("private"))');
  const rejected = spawnSync('./subc', [source, '--target', 'wasm', '-o', binary], {encoding:'utf8'});
  assert.notEqual(rejected.status, 0);
  assert.match(rejected.stderr, /OS service/);

  const programs = ['tests/agent_vectors.sb', 'examples/agent_routing.sb',
                    'tests/native_formatting.sb', 'tests/native_array_ops.sb'];
  for (const file of readdirSync('tests/conformance').sort())
    if (file.endsWith('.sb')) programs.push(join('tests/conformance', file));
  for (const path of programs) {
    const ref = spawnSync('./subi', [path], {encoding:'utf8', timeout:30000});
    const execute = await loadSub(compile(path));
    const actual = execute();
    assert.equal(actual.status, ref.status, path);
    const expectedOutput = ref.stdout.replaceAll('\r\n', '\n');
    // The embedded ABI collects both output streams in one buffer.
    if (!ref.status) assert.equal(actual.output, expectedOutput, path);
    else assert.ok(actual.output.startsWith(expectedOutput + 'RuntimeError:'), path);
    assert.deepEqual(execute(), actual, path);
    console.log('PASS', path);
  }
} finally {
  rmSync(tmp, {recursive:true, force:true});
}
