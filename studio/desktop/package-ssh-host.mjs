/** Build the remote entries on the workstation. The read-only deployment needs
 * only the Host. A workbench also uses the ordinary Run and Plotfile workers.
 */
import {isBuiltin} from 'node:module';
import {copyFile, mkdir, mkdtemp, rename, rm, writeFile} from 'node:fs/promises';
import path from 'node:path';
import {build} from 'vite';

const studio = path.resolve(import.meta.dirname, '..');
const args = process.argv.slice(2);
const workbench = args[0] === '--workbench';
if (workbench) args.shift();
if (args.length > 1 || args[0]?.startsWith('-')) throw new Error('Usage: package-ssh-host.mjs [--workbench] [output-directory]');
const directory = args[0] ? path.resolve(args[0]) : path.join(studio, '.local', workbench ? 'ssh-workbench' : 'ssh-host');
await mkdir(directory, {recursive:true});
const temporary = await mkdtemp(path.join(directory, '.package-'));

async function bundle(entry, filename, plotfile = false) {
  const result = await build({
    root:studio, configFile:false, publicDir:false,
    ssr: {noExternal: plotfile ? ['h5wasm'] : []},
    build: {ssr:entry, target:'node24', write:false, minify:false,
      rolldownOptions:{output:{entryFileNames:filename}}},
  });
  const [chunk] = result.output;
  if (result.output.length !== 1 || chunk.type !== 'chunk' ||
      ![...chunk.imports,...chunk.dynamicImports].every(isBuiltin)) {
    throw new Error(filename+' requires an external runtime dependency.');
  }
  await writeFile(path.join(temporary, filename),chunk.code);
  return filename;
}

try {
  const files = [];
  if (workbench) {
    files.push(await bundle('host/runWorker.ts','arch-studio-run-worker.mjs'));
    // The isolated reader resolves this same filename in the source tree.
    files.push(await bundle('host/plotfileMetadataWorker.ts','plotfileMetadataWorker.ts',true));
    for (const name of ['licenses/h5wasm-LICENSE.txt','DEPENDENCY-LICENSES.json','../LICENSE']) {
      const target=path.basename(name);
      await copyFile(path.join(studio,name),path.join(temporary,target));
      files.push(target);
    }
  }
  files.push(await bundle('host/ssh.ts','arch-studio-ssh-host.mjs'));
  for (const name of files) await rename(path.join(temporary,name),path.join(directory,name));
  console.log(path.join(directory,'arch-studio-ssh-host.mjs'));
} finally {
  await rm(temporary,{recursive:true,force:true});
}
