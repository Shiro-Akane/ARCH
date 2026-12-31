/** The Core reports array sizes. It does not predict runtime peak memory. */
import type {ResourceEstimate} from '../../host/workflowContracts';

function count(value: number | null) {
  if (value === null) return 'Unavailable / overflow';
  return Number.isSafeInteger(value) ? value.toLocaleString() : '≈ ' + value.toExponential(6);
}

export function ResourceTable({data}: {data: ResourceEstimate}) {
  const heat = data.srHeatBytesPerBlock;
  return <section aria-label="Full-domain refinement estimate">
    <h4>Full-domain refinement estimate</h4>
    <p>{data.assumption}. {data.scope}.</p>
    <div style={{overflowX: 'auto'}}>
      <table>
        <thead><tr>
          {['Level', 'Leaf blocks', 'Active cells', 'Base state bytes', 'With species bytes', 'Overflow']
            .map(title => <th key={title} scope="col">{title}</th>)}
        </tr></thead>
        <tbody>{data.levels.map(level => <tr key={level.level}>
          <td>{level.level}</td>
          <td>{count(level.fullDomainLeafBlocks)}</td>
          <td>{count(level.activeCells)}</td>
          <td>{count(level.baseStateBytes)}</td>
          <td>{count(level.stateBytesIncludingSpecies)}</td>
          <td>{level.overflow ? 'Yes' : 'No'}</td>
        </tr>)}</tbody>
      </table>
    </div>
    <p>Configured pool capacity {count(data.configuredPoolCapacity)} · Base array bytes at capacity {count(data.poolPreallocatedBaseBytes)}</p>
    {heat !== undefined && heat > 0 && <p>
      The totals include {count(heat)} bytes per block for the three SRHD heat flux arrays.
    </p>}
    <p>Species count {data.speciesCount ?? 'unknown'}. Excluded items include {data.excludes.join(', ')}.</p>
    <p>Use these counts to estimate the scale of the mesh. Peak memory and CUDA allocations depend on the run.
      Approximate marks indicate counts beyond exact browser integer precision.</p>
  </section>;
}
