'use strict';
const { spawnSync } = require('node:child_process');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');

function run(tool, args, capture = false) {
  const r = spawnSync(tool, args, { cwd: __dirname, windowsHide: true, encoding: 'utf8', stdio: capture ? 'pipe' : 'inherit', env: { ...process.env, CL: '/MP4' } });
  if (r.error || r.status !== 0) throw r.error || Error(tool + ' failed: ' + (r.stderr || r.status));
  return r.stdout?.trim();
}
// Packages the runtime and its loader. The tests are built and run only with `test`.
function build({ output = path.join(__dirname, 'out'), work = path.join(__dirname, 'build/package'), gpu = false, test = gpu } = {}) {
  const git = (...args) => run('git', args, true);
  const sourceCommit = git('rev-parse', 'HEAD');
  if (git('rev-parse', '--is-shallow-repository') !== 'false') throw Error('Fetch the full EFMR history before packaging');
  const revision = git('rev-list', '--count', '--first-parent', 'HEAD');
  const version = '1.1.0.' + revision;
  run('cmake', ['-S', __dirname, '-B', work, '-A', 'x64', '-DREVISION=' + revision, '-DREV_COMMIT=' + sourceCommit, '-DEF_GPU_TEST=' + (gpu ? 'ON' : 'OFF')]);
  run('cmake', ['--build', work, '--config', 'Release', ...(test ? [] : ['--target', 'efvulkan', 'efmr_loader']), '--parallel', '4', '--', '/nr:false']);
  if (test) run('ctest', ['--test-dir', work, '-C', 'Release', '--output-on-failure']);
  const files = {};
  const pack = (name, source) => {
    const bytes = fs.readFileSync(source);
    const file = path.join(output, name);
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, bytes);
    files[name] = crypto.createHash('sha256').update(bytes).digest('hex');
  };
  pack('efmr.dll', path.join(work, 'Release/efmr.dll'));
  pack('EFMRLoader.exe', path.join(work, 'Release/EFMRLoader.exe'));
  pack('d3dx.ini', path.join(__dirname, 'package/d3dx.ini'));
  // The EFMI script library that Mods call into.
  const core = path.join(__dirname, 'vendor/efmi-package/EFMI/Core/EFMI');
  for (const entry of fs.readdirSync(core, { recursive: true, withFileTypes: true })) {
    if (!entry.isFile()) continue;
    const source = path.join(entry.parentPath, entry.name);
    pack(path.posix.join('Core/EFMI', ...path.relative(core, source).split(path.sep)), source);
  }
  pack('LICENSE', path.join(__dirname, 'LICENSE'));
  pack('licenses/EFMI-Package.txt', path.join(__dirname, 'vendor/efmi-package/LICENSE'));
  pack('licenses/MinHook.txt', path.join(__dirname, 'vendor/minhook/LICENSE.txt'));
  pack('licenses/PCRE2.md', path.join(__dirname, 'vendor/pcre2/LICENCE.md'));
  pack('licenses/SPIRV-Reflect.txt', path.join(__dirname, 'vendor/spirv-reflect/LICENSE'));
  pack('licenses/glslang.txt', path.join(__dirname, 'vendor/glslang/LICENSE.txt'));
  pack('licenses/SPIRV-Tools.txt', path.join(__dirname, 'vendor/SPIRV-Tools/LICENSE'));
  pack('licenses/SPIRV-Headers.txt', path.join(__dirname, 'vendor/SPIRV-Headers/LICENSE'));
  pack('licenses/Vulkan-Headers.txt', path.join(__dirname, 'vendor/Vulkan-Headers/LICENSES/MIT.txt'));
  const manifest = {
    source: 'https://github.com/QAQ-Revival/EFMR', sourceCommit,
    sourceDirty: !!git('status', '--porcelain', '--untracked-files=no'),
    version, backend: 'vulkan-native', vendor: 'nvidia', activityProtocol: 1,
    runtime: 'efmr.dll', loader: 'EFMRLoader.exe', files
  };
  fs.writeFileSync(path.join(output, 'component.json'), JSON.stringify(manifest, null, 2) + '\n');
  return manifest;
}
if (require.main === module) build({ gpu: process.argv.includes('--gpu'), test: process.argv.includes('--test') || process.argv.includes('--gpu') });
module.exports = { build };
