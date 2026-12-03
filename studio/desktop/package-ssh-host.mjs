/** Build the read-only Linux Host on the workstation. A deployment needs the
 * resulting module and a compatible Node runtime, without a package install.
 */
import {isBuiltin} from 'node:module';
import {mkdir, mkdtemp, rename, rm, writeFile} from 'node:fs/promises';
import path from 'node:path';
import {build} from 'vite';

const studio = path.resolve(import.meta.dirname, '..');
const result = await build({
  root: studio,
  configFile: false,
  publicDir: false,
  build: {
    ssr: 'host/ssh.ts',
    target: 'node24',
    write: false,
    minify: false,
    rolldownOptions: {output: {entryFileNames: 'arch-studio-ssh-host.mjs'}},
  },
});
const [host] = result.output;
if (result.output.length !== 1 || host.type !== 'chunk' || host.dynamicImports.length ||
    !host.imports.every(isBuiltin) || host.moduleIds.some(id => id.split(/[\\/]/).includes('node_modules'))) {
  throw new Error('SSH Host packaging requires one module with only Node built-in dependencies.');
}
const directory = process.argv[2] ? path.resolve(process.argv[2]) : path.join(studio, '.local', 'ssh-host');
await mkdir(directory, {recursive: true});
const temporary = await mkdtemp(path.join(directory, '.package-'));
const target = path.join(directory, host.fileName);
try {
  await writeFile(path.join(temporary, host.fileName), host.code);
  await rename(path.join(temporary, host.fileName), target);
} finally {
  await rm(temporary, {recursive: true, force: true});
}
console.log(target);
