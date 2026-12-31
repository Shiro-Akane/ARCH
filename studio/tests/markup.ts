/** Load the actual TSX tree for Node's static markup tests. Vite and
 * desktop tests own CSS and layout. Verify side-effect stylesheet paths
 * before omitting the styles from the server-side render.
 */
import { existsSync } from 'node:fs';
import { readFile } from 'node:fs/promises';
import ts from 'typescript';

const cache = new Map<string,string>();

async function moduleUrl(url: URL): Promise<string> {
    const known = cache.get(url.href);
    if (known) return known;
    const compiled = ts.transpileModule(await readFile(url,'utf8'), {
        compilerOptions: {
            module: ts.ModuleKind.ESNext, jsx: ts.JsxEmit.ReactJSX, target: ts.ScriptTarget.ES2022,
        },
    }).outputText;
    let text = compiled.replace(/^import ['"](\.\.?\/[^'"]+\.css)['"];$/gm, (_, path: string) => {
        if (!existsSync(new URL(path, url))) throw Error('Missing stylesheet '+path+' in '+url.href);
        return '';
    });
    for (const [, spec] of compiled.matchAll(/from ["']([^"']+)["']/g)) {
        let target: string;
        if (spec.startsWith('.')) {
            let child = new URL(spec, url);
            if (!existsSync(child)) child = new URL(spec+'.tsx', url);
            if (!existsSync(child)) child = new URL(spec+'.ts', url);
            target = await moduleUrl(child);
        } else target = import.meta.resolve(spec);
        text = text.replaceAll('from "'+spec+'"','from "'+target+'"')
            .replaceAll("from '"+spec+"'","from '"+target+"'");
    }
    const result = 'data:text/javascript;base64,'+Buffer.from(text).toString('base64');
    cache.set(url.href, result);
    return result;
}

export async function component(path: string, name: string) {
    return (await import(await moduleUrl(new URL('../src/'+path, import.meta.url))))[name];
}
