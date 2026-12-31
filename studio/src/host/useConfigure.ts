/**
 * Coordinate renderer Configure requests, polling and typed status.
 * Reject stale operation/project responses and clean up client observers. The
 * Host controller owns the actual child and its cancellation/completion boundary.
 */
import { useEffect, useRef, useState } from 'react';
import { useHost } from './hostContext';
import { BuildStatusRequests } from './BuildStatusRequests';
import { buildRequest, validateBuildEvents } from './BuildAdapter';
import { validateConfigureStatus } from './ConfigureAdapter';
import type { ConfigureStatus } from './ConfigureAdapter';
import type { BuildEvents } from './contracts';
export function useConfigure() {
    const { snapshot, connected } = useHost(), projectId = snapshot?.session.projectId;
    const [status, setStatus] = useState<ConfigureStatus>(), [log, setLog] = useState<BuildEvents>(), [error, setError] = useState('');
    const [pending, setPending] = useState(false), requests = useRef(new BuildStatusRequests());
    useEffect(() => {
        const channel = requests.current;
        let gone = false, timer: ReturnType<typeof setTimeout>;
        async function poll() {
            if (!connected || !projectId)
                return;
            const current = channel.poll();
            try {
                if (!current()) return;
                const next = validateConfigureStatus(await buildRequest('/api/configure/status'), projectId);
                if (!current())
                    return;
                setStatus(next);
                if (next.operationId) {
                    const events = validateBuildEvents(await buildRequest('/api/configure/' + next.operationId + '/events'), projectId, next.operationId);
                    if (current())
                        setLog(events);
                }
                if (current())
                    setError('');
            }
            catch (e) {
                if (current())
                    setError(e instanceof Error ? e.message : 'Configure unavailable');
            }
            finally {
                if (!gone)
                    timer = setTimeout(() => void poll(), 1000);
            }
        }
        void poll();
        return () => {
            gone = true;
            clearTimeout(timer);
            if (channel.reset()) setPending(false);
        };
    }, [projectId, connected]);
    const current = connected && status?.projectId === projectId ? status : undefined;
    async function action(cancel = false, selected?: string) {
        if (!current?.profileId || !projectId || (cancel && !current.operationId))
            return false;
        const request = requests.current.begin();
        if (!request) return false;
        setPending(true);
        setError('');
        try {
            const next = cancel
                ? await buildRequest('/api/configure/' + current.operationId + '/cancel', undefined, 'POST')
                : await buildRequest('/api/configure', { projectId, profileId: selected ?? current.profileId });
            const checked = validateConfigureStatus(next, projectId);
            if (!request.current()) return false;
            setStatus(checked);
            return true;
        }
        catch (e) {
            if (request.current())
                setError(e instanceof Error ? e.message : 'Configure failed');
            return false;
        }
        finally {
            if (request.finish()) setPending(false);
        }
    }
    return { status: current, error: connected ? error : '', pending, start: (selected?: string) => action(false,selected), cancel: () => action(true),
        log: log?.projectId === projectId && log?.buildId === current?.operationId ? log : undefined };
}
