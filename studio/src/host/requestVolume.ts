/** The volume reply carries the same verified metadata as the original
 * selection. Never bind a binary display or column to a different file.
 */
import { postPlotfile, readPlotfileBytes } from './plotfileReader.ts';
import { validatePlotfileAudit } from './plotfileAudit.ts';
import type { AuditResponse } from './plotfileAudit.ts';
import { copyVolumeRequest, decodeVolume, validateVolume, volumePacketCap } from './plotfileVolume.ts';
import type { VolumeRequest } from './plotfileVolume.ts';

export async function requestVolume(selected: AuditResponse, query: VolumeRequest, signal: AbortSignal) {
    const { projectId, relativePath, audit } = selected;
    const volume = copyVolumeRequest(query);
    const response = await postPlotfile('volume', {
        projectId, relativePath, volume, expectedFileSha256: audit.file.sha256,
    }, signal);
    if (response.headers.get('content-type') !== 'application/octet-stream')
        throw Error('Expected a binary native volume.');
    const { header, values } = decodeVolume(await readPlotfileBytes(response,volumePacketCap));
    const returned = validatePlotfileAudit(header, projectId, relativePath).audit;
    if (returned.file.sha256 !== audit.file.sha256 || returned.file.bytes !== audit.file.bytes
        || returned.time !== audit.time || returned.candidateSourceIdentity?.runId !== audit.candidateSourceIdentity?.runId)
        throw Error('The selected file changed. Refresh its metadata before reading a volume.');
    return validateVolume(header.info, values, volume, returned);
}
