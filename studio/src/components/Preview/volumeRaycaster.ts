/** Optional WebGL2 display of Cartesian Init samples. No Core or solver resources. */
import type { VolumeGeometry, VolumeStyle, VolumeView } from '../../data/initVolume';

const vertex = `#version 300 es
out vec2 uv;
void main() {
    uv = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0);
    gl_Position = vec4(uv*2.0-1.0, 0.0, 1.0);
}`;

const fragment = `#version 300 es
precision highp float;
precision highp int;
precision highp sampler3D;
in vec2 uv;
out vec4 color;
uniform sampler3D samples;
uniform vec3 right, up, direction, lower, upper, span;
uniform ivec3 lastVisible;
uniform float width, height, threshold, opacity;
uniform bool mip;

vec3 palette(float x) {
    vec3 a = vec3(0.10, 0.18, 0.34), b = vec3(0.07, 0.62, 0.69);
    vec3 c = vec3(0.87, 0.94, 0.75), d = vec3(1.0, 0.55, 0.22);
    if (x < 0.4) return mix(a, b, x / 0.4);
    if (x < 0.72) return mix(b, c, (x - 0.4) / 0.32);
    return mix(c, d, (x - 0.72) / 0.28);
}

void main() {
    vec3 origin = (uv.x-0.5)*width*right + (uv.y-0.5)*height*up;
    ivec3 size = textureSize(samples, 0);
    ivec3 advance = ivec3(sign(direction));
    float entry = -1e20, leave = 1e20;
    for (int i = 0; i < 3; i++) {
        if (direction[i] == 0.0) {
            if (origin[i] < lower[i] || origin[i] > upper[i]) discard;
        } else {
            float a = (lower[i] - origin[i])/direction[i];
            float b = (upper[i] - origin[i])/direction[i];
            entry = max(entry, min(a,b));
            leave = min(leave, max(a,b));
        }
    }
    if (entry >= leave) discard;
    // Match traceInitRay at binary32 precision. Tied crossings share one
    // integration endpoint, including crossings on the clipped box itself.
    const float eps = 1.1920928955078125e-7;
    float tie = 8.0 * eps * max(abs(entry), abs(leave));
    vec3 atEntry = (origin + entry*direction - lower)*vec3(size)/span;
    ivec3 cell = clamp(ivec3(mix(floor(atEntry), ceil(atEntry)-1.0, lessThan(advance,ivec3(0)))),
                       ivec3(0), lastVisible);
    float t = entry, largest = -1.0;
    vec4 sum = vec4(0.0);
    // Each iteration crosses at least one bin face, at most 64 per axis.
    for (int k = 0; k < 192; k++) {
        vec3 nextFace = (vec3(cell + max(advance,ivec3(0))) - 0.5*vec3(size))*span/vec3(size);
        vec3 hit = vec3(1e20);
        for (int i = 0; i < 3; i++)
            if (advance[i] != 0) hit[i] = (nextFace[i]-origin[i]) / direction[i];
        float crossing = min(hit.x, min(hit.y,hit.z));
        float end = crossing >= leave-tie ? leave : crossing <= entry+tie ? entry : crossing;
        float value = texelFetch(samples, cell, 0).r;
        if (value >= threshold && end > t) {
            largest = max(largest, value);
            if (!mip) {
                // Opacity is specified over 1/32 of the longest physical side.
                // The exponent converts it to the actual ray chord in this bin.
                float alpha = 1.0 - pow(1.0 - opacity * value, (end-t)*32.0);
                sum += (1.0 - sum.a) * alpha * vec4(palette(value), 1.0);
            }
        }
        if (end >= leave) break;
        for (int i = 0; i < 3; i++) if (hit[i] <= end+tie) cell[i] += advance[i];
        if (any(lessThan(cell, ivec3(0))) || any(greaterThan(cell,lastVisible))) break;
        t = max(t, end);
    }
    if (largest < 0.0) discard;
    color = mip ? vec4(palette(largest), 1.0) : sum;
}`;

export function createRaycaster(canvas: HTMLCanvasElement) {
    const gl = canvas.getContext('webgl2', { alpha: true, antialias: false, depth: false, premultipliedAlpha: true });
    if (!gl) throw new Error('WebGL2 is unavailable on this device.');
    const program = gl.createProgram(), texture = gl.createTexture();
    const dispose = () => { gl.deleteTexture(texture); gl.deleteProgram(program); };
    try {
        if (!program || !texture) throw new Error('The graphics device could not allocate the volume display.');
        for (const [type, text] of [[gl.VERTEX_SHADER, vertex], [gl.FRAGMENT_SHADER, fragment]] as const) {
            const shader = gl.createShader(type);
            if (!shader) throw new Error('The graphics device could not allocate a shader.');
            try {
                gl.shaderSource(shader, text);
                gl.compileShader(shader);
                if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS))
                    throw new Error('Volume shader compilation failed. ' + (gl.getShaderInfoLog(shader) ?? ''));
                gl.attachShader(program, shader);
            } finally { gl.deleteShader(shader); }
        }
        gl.linkProgram(program);
        if (!gl.getProgramParameter(program, gl.LINK_STATUS))
            throw new Error('Volume shader linking failed. ' + (gl.getProgramInfoLog(program) ?? ''));
        gl.useProgram(program);
        gl.bindTexture(gl.TEXTURE_3D, texture);
        for (const p of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER])
            gl.texParameteri(gl.TEXTURE_3D, p, gl.NEAREST);
        const location = (name: string) => gl.getUniformLocation(program, name);
        gl.uniform1i(location('samples'), 0);
        let uploaded: Float32Array | undefined;
        return {
            dispose,
            render(data: VolumeGeometry, samples: Float32Array<ArrayBuffer>, view: VolumeView, style: VolumeStyle) {
                if (samples !== uploaded) {
                    if (Math.max(...data.size) > gl.getParameter(gl.MAX_3D_TEXTURE_SIZE))
                        throw new Error('The volume exceeds the graphics device texture limit.');
                    gl.texImage3D(gl.TEXTURE_3D, 0, gl.R32F, ...data.size, 0, gl.RED, gl.FLOAT, samples);
                    uploaded = samples;
                }
                gl.viewport(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight);
                gl.uniform3fv(location('span'), data.span);
                gl.uniform3iv(location('lastVisible'), view.lastVisible);
                for (const name of ['right','up','direction','lower','upper'] as const)
                    gl.uniform3fv(location(name), view[name]);
                gl.uniform1f(location('width'), view.width);
                gl.uniform1f(location('height'), view.height);
                gl.uniform1i(location('mip'), style.mode === 'maximum' ? 1 : 0);
                gl.uniform1f(location('threshold'), style.threshold);
                gl.uniform1f(location('opacity'), style.opacity);
                gl.clear(gl.COLOR_BUFFER_BIT);
                gl.drawArrays(gl.TRIANGLES, 0, 3);
                if (gl.isContextLost() || gl.getError() !== gl.NO_ERROR)
                    throw new Error('The graphics device could not draw this volume.');
            },
        };
    } catch (error) { dispose(); throw error; }
}
