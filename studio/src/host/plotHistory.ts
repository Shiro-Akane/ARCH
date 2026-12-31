/** A receipt only identifies a candidate. Reading the file and checking its
 * own complete publication, run ID and scientific hashes precede display.
 */
import { PROTOCOL_VERSION } from './contracts.ts';
import type { AuditResponse } from './plotfileAudit.ts';
import { record } from './previewValidation.ts';

export const plotId = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;
const digest = (x: unknown): x is string => typeof x === 'string' && /^[a-f0-9]{64}$/.test(x);
const bytesCap = 64*1024*1024;
export const historySize = 32;
export interface Receipt {
    plotRun: string;
    index: number;
    time: number;
    bytes: number;
    sha256: string | null;
    effective: string;
    relativePath: string;
}

export interface PlotSelection {
    receipt: Receipt;
    recovered: boolean;
}

/** Pause follows the verified display, even if the Run's rolling window
 * has already dropped it. Keep only the receipt, never a second payload. */
export function holdPlot(shown: PlotSelection | undefined, pending: Receipt, recovered: boolean): PlotSelection {
    return shown ? {receipt:shown.receipt, recovered:shown.recovered} : {receipt:pending, recovered};
}

export function plotChoices(history: Receipt[], held: PlotSelection | null) {
    if (!held || history.some(x=>x.index===held.receipt.index)) return history;
    return [...history,held.receipt].sort((a,b)=>a.index-b.index);
}

export interface PlotHistory {
    runId: string;
    caseId: string;
    binary: string;
    config: string;
    mode: 'run' | 'restart';
    frames: Receipt[];
    rejected: number;
    omitted: number;
    catchingUp: boolean;
    partial: boolean;
}

export function isPublicationPath(path: unknown): path is string {
    return typeof path === 'string' && path.length <= 2048 && /_plt_[0-9]{4,10}\.h5$/.test(path)
        && !/[\\:%\p{Cc}]/u.test(path) && path.split('/').every(s => s && s !== '.' && s !== '..');
}

export function validReceipt(v: unknown): v is Receipt {
    if (!record(v) || typeof v.plotRun !== 'string' || !plotId.test(v.plotRun)
        || typeof v.index !== 'number' || !Number.isSafeInteger(v.index) || v.index < 0 || v.index > 2147483647
        || typeof v.time !== 'number' || !Number.isFinite(v.time) || v.time < 0
        || typeof v.bytes !== 'number' || !Number.isSafeInteger(v.bytes) || v.bytes < 1
        || (v.bytes > bytesCap ? v.sha256 !== null : !digest(v.sha256))
        || !digest(v.effective) || !isPublicationPath(v.relativePath)) return false;
    return v.relativePath.endsWith('_plt_'+String(v.index).padStart(4,'0')+'.h5');
}

export function nextReceipt(last: Receipt | undefined, next: Receipt) {
    return !last || (last.plotRun === next.plotRun && last.effective === next.effective
        && next.index > last.index && next.time >= last.time);
}

export function readPlotHistory(value: unknown, projectId: string, runId: string): PlotHistory {
    if (!record(value) || value.protocolVersion !== PROTOCOL_VERSION || value.projectId !== projectId
        || !plotId.test(runId) || value.runId !== runId || !digest(value.binary) || !digest(value.config)
        || typeof value.caseId !== 'string' || !/^[A-Za-z][A-Za-z0-9_]*$/.test(value.caseId)
        || (value.mode !== 'run' && value.mode !== 'restart')
        || typeof value.rejected !== 'number' || !Number.isSafeInteger(value.rejected) || value.rejected < 0
        || typeof value.omitted !== 'number' || !Number.isSafeInteger(value.omitted) || value.omitted < 0
        || typeof value.catchingUp !== 'boolean' || typeof value.partial !== 'boolean'
        || !Array.isArray(value.frames) || value.frames.length > historySize)
        throw Error('Run and Plotfile history do not match.');
    const frames: Receipt[] = [];
    for (const frame of value.frames) {
        if (!validReceipt(frame) || !nextReceipt(frames.at(-1),frame))
            throw Error('Invalid Plotfile identity or sequence.');
        frames.push(frame);
    }
    return { runId, caseId:value.caseId, config:value.config, binary:value.binary, mode:value.mode,
        frames, rejected:value.rejected, omitted:value.omitted, catchingUp:value.catchingUp, partial:value.partial };
}

export function matchPublication(source: AuditResponse, job: PlotHistory, frame: Receipt) {
    const a = source.audit, id = a.candidateSourceIdentity;
    if (!frame.sha256 || source.relativePath !== frame.relativePath || a.file.sha256 !== frame.sha256
        || a.file.bytes !== frame.bytes || a.time !== frame.time || a.completion.state !== 'complete'
        || id?.version !== 'arch-plot-identity-1' || id.runId !== frame.plotRun || id.caseId !== job.caseId
        || id.binarySha256 !== job.binary || id.rawConfigSha256 !== job.config
        || id.studioPublication !== job.runId+'/'+frame.index
        || id.effectiveConfigSha256 !== frame.effective || a.timeUnit !== 's')
        throw Error('The publication changed or belongs to another run. Retaining the last verified view.');
}

/** Restart segments can resume numbering at a nonzero index. */
export function skipped(h: PlotHistory, previous: number | undefined, current: number) {
    const first = previous === undefined
        ? (h.mode === 'restart' ? h.frames[0]?.index ?? current : 0)
        : previous + 1;
    if (first >= current) return '';
    const range = first === current - 1 ? '#' + first : '#' + first + ' through #' + (current - 1);
    return 'Skipped ' + range + ' on the last jump.';
}

export function readCandidates(value: unknown, projectId:string, h: PlotHistory) {
    if (!record(value) || value.protocolVersion !== PROTOCOL_VERSION || value.projectId !== projectId
        || value.config !== h.config || value.binary !== h.binary || value.caseId !== h.caseId
        || value.runId !== h.runId || typeof value.truncated !== 'boolean'
        || !Array.isArray(value.candidates) || value.candidates.length>128
        || value.candidates.some(path => !isPublicationPath(path)))
        throw Error('Invalid Run output listing.');
    return { candidates:value.candidates as string[], truncated:value.truncated };
}

/** A missing console line can be recovered from a completed, Run-bound
 * publication. A known original digest always takes precedence. */
export function recoverPublication(source: AuditResponse, h: PlotHistory): Receipt {
    const { audit:a,relativePath }=source;
    const index=Number(/_plt_([0-9]{4,10})\.h5$/.exec(relativePath)?.[1]);
    const known=h.frames.find(frame=>frame.index===index);
    const id=a.candidateSourceIdentity;
    const frame=known ?? {index,relativePath,plotRun:id?.runId,time:a.time,bytes:a.file.bytes,
        sha256:a.file.sha256,effective:id?.effectiveConfigSha256};
    if (!validReceipt(frame) || h.frames.some(other=>other.index!==index
        && !(other.index<index ? nextReceipt(other,frame) : nextReceipt(frame,other))))
        throw Error('This file is outside the selected publication sequence.');
    matchPublication(source,h,frame);
    return frame;
}
