/**
 * Read back the actual Studio shader with Electron and a private profile.
 * From the project root, run the local Electron binary with
 * validation/io/verify_plotfile_raycaster.cjs NEW_PROFILE. Requires WebGL2.
 * The test operates only on synthetic scalar fields in an empty renderer.
 */
const { app, BrowserWindow } = require('electron');
const { join, resolve } = require('node:path');
const { readFileSync, mkdirSync } = require('node:fs');
const { createRequire } = require('node:module');

async function main() {
    const args = process.argv.slice(1).filter(arg => !arg.startsWith('--'));
    if (args.length !== 2) throw Error('Supply a new Electron profile directory.');
    const dir = resolve(args[1]);
    mkdirSync(dir);
    app.setPath('userData', dir);
    const root = resolve(__dirname, '../../studio');
    const ts = createRequire(join(root,'package.json'))('typescript');
    const src = readFileSync(join(root,'src/components/Preview/volumeRaycaster.ts'), 'utf8');
    const js = ts.transpileModule(src, { compilerOptions: {
        target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS,
    }}).outputText;

    await app.whenReady();
    const win = new BrowserWindow({ width: 128, height: 128, show: false,
        webPreferences: { sandbox: true, contextIsolation: true, nodeIntegration: false } });
    await win.loadURL('about:blank');
    const result = await win.webContents.executeJavaScript(
        '(() => { try { const exports = {};\n'+js+'\nreturn ('+probe.toString()+')(exports.createRaycaster); }'
        +'catch (err) { return { error: String(err) }; } })()');
    if (result.error) throw Error('WebGL2 validation failed. '+result.error);
    console.log('Verified WebGL2', JSON.stringify(result));
}

main().then(() => app.exit(0), error => { console.error(error); app.exit(1); });
setTimeout(() => app.exit(124), 60000).unref();

function probe(createRaycaster) {
    const canvas = document.createElement('canvas');
    const renderer = createRaycaster(canvas);
    const gl = canvas.getContext('webgl2');
    const axis = i => [0,1,2].map(j => i === j ? 1 : 0);
    const rgb = x => {
        const knots = [[0,.1,.18,.34],[.4,.07,.62,.69],[.72,.87,.94,.75],[1,1,.55,.22]];
        const i = x < .4 ? 0 : x < .72 ? 1 : 2;
        const a = knots[i], b = knots[i+1], f = (x-a[0])/(b[0]-a[0]);
        return a.slice(1).map((v,j) => v*(1-f)+b[j+1]*f);
    };
    const report = { renders: 0, pixels: 0, peak: 0 };
    for (const key of ['RED_BITS','GREEN_BITS','BLUE_BITS','ALPHA_BITS']) {
        if (gl.getParameter(gl[key]) !== 8) throw Error('Expected an RGBA8 framebuffer.');
    }

    function draw(size, span, samples, w, h, view, mode, opacity = 0, threshold = 0) {
        canvas.width = w;
        canvas.height = h;
        const box = { lower: span.map(x=>-x/2), upper: span.map(x=>x/2),
            lastVisible: size.map(x=>x-1), width: 1, height: 1 };
        renderer.render({span,size}, samples, {...box,...view}, {mode,opacity,threshold});
        const pixels = new Uint8Array(w*h*4);
        gl.readPixels(0, 0, w, h, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
        if (gl.getError() !== gl.NO_ERROR) throw Error('Readback failed.');
        report.renders++;

        // Premultiplied RGBA8. Allow one code for conversion/dithering
        // and one for FP32 shader arithmetic, separately for each channel.
        return (i, j, channels) => {
            const expected = channels.map(c => Math.round(255*c));
            const actual = pixels.slice((i+w*j)*4,(i+w*j)*4+4);
            const error = Math.max(...expected.map((x,k) => Math.abs(x-actual[k])));
            report.pixels++;
            report.peak = Math.max(report.peak, error);
            if (error > 2) throw Error(JSON.stringify({render:report.renders,i,j,error,expected,actual:[...actual]}));
        };
    }
    function rgba(value, alpha) {
        return [...rgb(value),1].map(c => c*alpha);
    }

    // x1 changes fastest. Each projected cell has a different maximum.
    const size = [7,11,5], span = [.5,1,.25];
    const ramp = Float32Array.from({length:7*11*5}, (_,i) => (i+1)/(7*11*5));
    for (const d of [0,1,2]) {
        const x = (d+1)%3, y = (d+2)%3;
        for (const sign of [-1,1]) for (const clip of [false,true]) {
            const last = size.map(n=>n-1);
            const high = span.map(s=>s/2);
            if (clip) {
                last[d] = 1;
                high[d] = span[d]*(2/size[d]-.5);
            }
            const check = draw(size, span, ramp, size[x], size[y], {
                direction: axis(d).map(k=>sign*k), right: axis(x), up: axis(y),
                width: span[x], height: span[y], upper: high, lastVisible: last,
            }, 'maximum', 0, .2);
            for (let i=0; i<size[x]; ++i) for (let j=0; j<size[y]; ++j) {
                const p = [0,0,0];
                p[x] = i;
                p[y] = j;
                p[d] = last[d];
                const v = ramp[p[0]+7*(p[1]+11*p[2])];
                check(i, j, rgba(v, v >= Math.fround(.2) ? 1 : 0));
            }
        }
    }

    // Opacity is defined over 1/32 of the longest side. The x faces
    // limit the oblique chord. A central ray spans the ball's diameter.
    const a = .035;
    const view = {direction:axis(2), right:axis(0), up:axis(1)};
    const oblique = {direction:[.8,.6,0], right:[.6,-.8,0], up:axis(2)};
    for (const n of [8,32,64]) {
        const samples = new Float32Array(n**3).fill(.75);
        const box = draw([n,n,n], span, samples, 1, 1, oblique, 'opacity', a);
        box(0, 0, rgba(.75, 1-(1-.75*a)**(32*.5/.8)));
        const sphere = new Float32Array(n**3);
        for (let z=0; z<n; z++) for (let y=0; y<n; y++) for (let x=0; x<n; x++) {
            const r2 = [x,y,z].reduce((s,i)=>s+((i+.5)/n-.5)**2, 0);
            sphere[x+n*(y+n*z)] = r2 < .25**2 ? 1 : 0;
        }
        const ball = draw([n,n,n], [1,1,1], sphere, 1, 1, view, 'opacity', a);
        ball(0, 0, rgba(1, 1-(1-a)**16));
    }

    // Reversing a chord changes the front colour even at fixed opacity.
    const slabs = new Float32Array([.25,.875]);
    for (const sign of [1,-1]) {
        const reverse = {...view,direction:[0,0,sign]};
        const check = draw([1,1,2], [1,1,1], slabs, 1, 1, reverse, 'opacity', a);
        const [first,last] = sign > 0 ? slabs : slabs.slice().reverse();
        const front = rgba(first, 1-(1-a*first)**16);
        const back = rgba(last, 1-(1-a*last)**16);
        check(0, 0, front.map((v,i) => v+(1-front[3])*back[i]));
    }
    renderer.dispose();
    return report;
}
