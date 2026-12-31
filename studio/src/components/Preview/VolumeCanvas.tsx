/** The two displays consume the same camera, clipping, texture and colour scale. */
import { useEffect, useLayoutEffect, useRef } from 'react';
import { traceInitRay } from '../../data/initVolume';
import type { VolumeDisplay, VolumeGeometry, VolumeStyle, VolumeView } from '../../data/initVolume';
import type { createRaycaster } from './volumeRaycaster';

const issue = (e: unknown) => e instanceof Error ? e.message : 'Volume display unavailable.';

interface Scene {
    view: VolumeView;
    geometry: VolumeGeometry;
    display: VolumeDisplay;
    style: VolumeStyle;
}

interface CanvasProps {
    scene: Scene;
    onError: (message: string) => void;
}

/** Retain one texture while the camera moves. The slice view never depends on this context. */
export function VolumeCanvas({ scene, onError }: CanvasProps) {
    const canvas = useRef<HTMLCanvasElement>(null);
    const renderer = useRef<ReturnType<typeof createRaycaster> | null>(null);
    const latest = useRef(scene);
    useEffect(() => {
        latest.current = scene;
        try { renderer.current?.render(scene.geometry, scene.display.texture, scene.view, scene.style); }
        catch (e) { onError(issue(e)); }
    }, [scene, onError]);
    useEffect(() => {
        const element = canvas.current!;
        let closed = false;
        const lost = () => onError('The WebGL2 context was lost.');
        element.addEventListener('webglcontextlost', lost);
        void import('./volumeRaycaster').then(({ createRaycaster }) => {
            if (closed) return;
            const { geometry, display, view, style } = latest.current;
            renderer.current = createRaycaster(element);
            renderer.current.render(geometry, display.texture, view, style);
        }).catch(e => { if (!closed) onError(issue(e)); });
        return () => {
            closed = true;
            element.removeEventListener('webglcontextlost', lost);
            renderer.current?.dispose();
            renderer.current = null;
        };
    }, [onError]);
    return <canvas ref={canvas} width={720} height={480} aria-label="Orthographic scalar volume" />;
}

/** Use one bounded image and the same physical chords as the inspector.
 * Cancel the pending frame on any scene change. Never display a partial
 * image, or leave old pixels under a different time, field or camera.
 */
export function SoftwareCanvas({ scene, onError }: CanvasProps) {
    const canvas = useRef<HTMLCanvasElement>(null);
    useLayoutEffect(() => {
        const element = canvas.current!;
        const context = element.getContext('2d');
        if (!context) {
            onError('The 2D canvas is unavailable.');
            return;
        }
        const { width, height } = element;
        const { geometry, display, view, style } = scene;
        // The compositor can throttle animation callbacks to one per second
        // after context loss. Yield between batches, then publish just once.
        let closed = false, timer = 0;
        context.clearRect(0,0,width,height);
        element.setAttribute('aria-busy','true');
        void import('./volumeRaycaster').then(({shadeRay}) => {
            if (closed) return;
            const image = context.createImageData(width,height);
            let index = 0;
            const paint = () => {
                if (closed) return;
                try {
                    const until = performance.now()+5;
                    do {
                        const u = (index%width+.5)/width, v = (Math.floor(index/width)+.5)/height;
                        const ray = traceInitRay(geometry,view,u,v);
                        const rgba = shadeRay(ray,display.texture,geometry.scale,style);
                        for (let k=0; k<4; k++) image.data[4*index+k] = 255*rgba[k];
                        index++;
                    } while (index < width*height && performance.now() < until);
                    if (index < width*height) timer = window.setTimeout(paint,10);
                    else {
                        context.putImageData(image,0,0);
                        element.setAttribute('aria-busy','false');
                    }
                } catch (err) { onError(issue(err)); }
            };
            timer = window.setTimeout(paint,0);
        }).catch(err => { if (!closed) onError(issue(err)); });
        return () => { closed = true; window.clearTimeout(timer); };
    }, [scene, onError]);
    return <canvas ref={canvas} width={288} height={192} aria-label="CPU orthographic scalar volume" />;
}
