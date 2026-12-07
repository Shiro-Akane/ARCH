/**
 * Provide selected-project snapshots and refresh state to renderer consumers.
 * Associate responses with the active Host/project and expose explicit errors.
 * This context does not independently discover files or interpret numerical input.
 */
import { desktop } from './desktop';
import { HttpLocalHostAdapter } from './LocalHostAdapter';
import { useEffect, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import type { ProjectSnapshot } from './contracts';
import { HostContext } from './hostContext';
export function LocalHostProvider({ children }: {
    children: ReactNode;
}) {
    const [snapshot,setSnapshot] = useState<ProjectSnapshot|null>(null);
    const [connected,setConnected] = useState(false);
    const lost = useRef(false);
    const [connectionLost,setConnectionLost] = useState(false);
    useEffect(() => {
        if (!desktop) return;
        let mounted = true;
        const unsubscribe = desktop.onSshLost?.(() => {
            lost.current = true;
            setConnectionLost(true);
            setSnapshot(null);
            setConnected(false);
        });
        void new HttpLocalHostAdapter().connect().then(value => {
            if (mounted && !lost.current) {setSnapshot(value);setConnected(true);}
        }).catch(() => {if (mounted && desktop?.sshSite) {lost.current=true;setConnectionLost(true);}});
        return () => {mounted = false;unsubscribe?.();};
    }, []);
    return <HostContext.Provider value={{snapshot,connected,update: value => {
        if (!lost.current) {setSnapshot(value);setConnected(true);}
    },failed: () => setConnected(false)}}>
        {desktop?.sshSite && <div className="workflow-actions"><span role="status">
            {connectionLost ? 'SSH connection lost' : connected ? 'Connected via SSH' : 'Opening SSH project'} · {desktop.sshSite}
        </span><button onClick={()=>void desktop?.closeSsh?.()}>{connectionLost ? 'Return to project chooser' : 'Disconnect'}</button></div>}
        {children}
    </HostContext.Provider>;
}
