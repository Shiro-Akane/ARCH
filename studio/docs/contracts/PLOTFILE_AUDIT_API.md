# Local Plotfile audit API

These loopback-only, read-only operations expose observed file structure and bounded
raw samples. They are not a scientific result certification or a formal Viewer.
Use the existing exact Origin, X-ARCH-Studio, protocol and desktop ownership headers.
The Plotfile query routes use POST with a JSON body limited to 1 MiB and 10 s.
Run history uses GET. The Host rejects browser program, argument, working
directory and environment overrides.

## Metadata

POST /api/plotfile/audit-metadata

    {"projectId":"current-session-id","relativePath":"results/plt_0000.h5"}

Response: protocolVersion, projectId, relativePath and metadata. The metadata
includes exact file SHA/device/inode/size/mtime/ctime, blocks/cellShape and fields.
Legacy files retain unknown completion, units and provenance unless recorded.
Formal arch-plot-publication-1 files expose the recorded completion marker,
arch-plot-identity-1 typed source/config/build/binary/EOS identity and field units.
A readable file or stable hash alone does not prove publication completion or
physical correctness; rendering eligibility is checked separately.

## Raw slice

POST /api/plotfile/audit-slice

    {
      "projectId":"current-session-id",
      "relativePath":"results/plt_0000.h5",
      "expectedFileSha256":"<SHA-256 from metadata>",
      "slice":{"field":"PRES","block":2,"start":[0],"count":[1]}
    }

Response: protocolVersion, projectId, relativePath and result.
result.payload contains field, block, start, shape, x1-fastest order,
original global linearIndices, values and aligned stored Cartesian cell centers.
start/count follow stored cellShape order: [x] / [y,x] / [z,y,x].
Select one block and at most 512 samples. This route returns individual cells.
Float32/float64 raw values are retained; NaN/Infinity/-Infinity use explicit strings
with a diagnostic, not null, zero, abs or epsilon substitutions.
Stored Cartesian centers are not native curved-cell bounds/volumes.
Unknown units remain null; do not label them CGS by guessing.

The existing fixture has four blocks of16 cells: global sample32 corresponds to
block2/start0, not block0/start32. Consumers must use actual metadata shape.

## Identity, cancellation and errors

Project mismatch, traversal, absolute paths, symlinks and stale expected file SHA
reject. Selection is copied before await; the selected path must still match the
pinned file at read completion. A changed Project session rejects a late response.
Client disconnect aborts its reader signal; worker timeout/cancel/output limit
release capacity only after child close. Live HTTP disconnect is verified while an exactly-owned reader worker is
explicitly SIGSTOP-stalled; metadata and slice both reap and recover. This does
not claim natural HDF5 instruction timing or native desktop-close coverage.

All queries share one isolated reader with a 15 s lifetime. Ordinary JSON reads
have a 64 KiB output budget. The 256 MiB Node heap cap excludes native and WASM allocations.
Errors:400 invalid selection/file identity,409 BUSY or changed session,
413 OUTPUT_LIMIT,504 TIMEOUT,422 worker/read response failure.
A disconnected client receives no successful late result.
No endpoint executes Core, writes a file, starts simulation, or changes Config.
Formal completion/provenance/native geometry publication remains a Core IO
contract prerequisite for the final scientific Viewer.


## Candidate global display overview (Linux only)

POST /api/plotfile/audit-overview uses the existing Origin/protocol headers and owned worker:

    {"projectId":"session","relativePath":"results/plt_0000.h5",
     "expectedFileSha256":"<64 lowercase hex>",
     "overview":{"field":"DENS","width":32,"height":24}}

Only published candidate NativeGrid Cartesian 1D/2D is accepted. Axes are 1..32 pixels;
1D height=1. Existing 64 MiB file/64 KiB worker-output limits remain.
Response audit-overview-1 retains observed identity/unknown scientific certification.
Overview values are coordinate overlap weighted DISPLAY means in x1-fastest [height,width],
not native values or cell-measure integrals. Nonfinite contribution/empty/overflow masks to null.
representativeIndices select the largest-overlap raw native cell (first encounter ties).
Inspector fetches that index through audit-slice with the same digest. Do not label the mean
as a native value at the mouse position.

All leaf geometry and selected fields are scanned; the complete file is hashed.
Fixed pixels bound response, not first-overview scan cost. Zoom/pan redraw existing LOD.
Viewport refinement and native hierarchy outline contracts are not implemented yet.


### Native leaf outlines in overview

Optional overview.nativeBlocks (candidate-leaf-outlines-1) contains only stored-active-leaf,
file-local records. Records include index, firstCellIndex, level, logicalKey/coordinates,
native cell envelope lower/upper and x1-first no-ghost cellShape. No parent/coarse records
or fields are synthesized. totalBlocks is the full stored count; at most128 records are
returned. complete=false means limited outlines, while the field scan still covers all cells.
Clients must validate shape/count/index/key/extent consistency and associate records only
with the enclosing observed file digest. Level visibility is display-only and filters
outlines, not field contributions or scientific data.


### Exact stored native point

POST /api/plotfile/audit-point uses the same protected origin/protocol and file identity:

    {"projectId":"session","relativePath":"results/plt_0000.h5",
     "expectedFileSha256":"<64 lowercase hex>",
     "pointQuery":{"field":"DENS","point":[0.5,6.5]}}

Formal arch-native-* bounds with arch-plot-identity-1 source evidence support
intrinsic point queries in Cartesian/spherical 1D–3D and cylindrical 1D/3D.
Point entries are the recorded x1/x2/x3 axes in their recorded units.
Cylindrical 2D files are rejected explicitly.
Point length equals the file dimension. Legacy candidate-cartesian-1 1D/2D
queries retain their existing scope.
Cell bounds are half-open, with the full-domain maximum included.
One exact match returns audit-point-1, a single raw slice plus pointEvidence.
No interpolation, nearest-cell or guessed-level fallback. NO_NATIVE_CELL and
AMBIGUOUS_NATIVE_CELL fail; current worker-error mapping is HTTP422.
Inspector validates the echoed request/coverage/boundary rule and the returned
cell bounds. Each point read currently scans bounds and hashes the full file;
fixed response size does not imply indexed or cheap reads. Formal point/slice
queries retain the stored FP64 values, native cell bounds and field units; this query capability does not enable a curved or 3D
overview renderer and does not certify the producing simulation.


### Explicit display viewport

overview may add viewport={"x":[min,max],"y":[min,max]}. Ranges must be finite,
increasing and contain only x/y. 1D spatial y is inactive and must be [0,1].
Response domain is the display viewport; globalDomain is the full stored bounds.
Native block records retain their full-file extents and identities.

All leaf bounds/selected fields are still scanned. Empty/outside pixels are null.
The UI retains one full and one refined bounded response. Fit restores retained
full data without reading; zoom/pan do not auto-query. Refine is a user action,
and results from superseded display revisions are discarded. No spatial-index
performance claim is made by this extension.

## Cartesian volume and column

`POST /api/plotfile/audit-volume` accepts the same project, path and expected
file digest as a raw slice. Use the following request for a full-domain
density display when the file declares `DENS`.

```json
{
  "projectId": "current-session-id",
  "relativePath": "output/scene_plt_0002.h5",
  "expectedFileSha256": "<SHA-256 from metadata>",
  "volume": {
    "field": "DENS",
    "size": [32, 32, 32],
    "window": {"lo": [0, 0, 0], "hi": [1, 1, 1]}
  }
}
```

The window specifies fractions of the domain along x, y and z. Each axis
takes 2–64 bins. The reader requires a formal three-dimensional Cartesian
publication with native geometry and a declared scalar. It checks coverage
against the recorded root grid, logical leaves, physical faces and cell
volumes. The mean in a display bin weights each stored value by the volume
of intersection with that bin. Storage order is x fastest. An Init preview
uses point samples, so identical times can give different displays.

To integrate a column, add a `ray` object to `volume`. Its `start` and `end`
are three-component physical positions in cm inside the window. The result
reports the length, number of crossed cells and sum of stored values times
their actual chord lengths. The field unit gains one factor of cm.
An internal face belongs to the cell on its high side, with the outer
maximum included. Use the point route for the original value and cell bounds.
Opacity in the display has no effect on the column.

A successful response uses `application/octet-stream`. The first four bytes
give an unsigned big-endian byte count for the following UTF-8 JSON header
(up to 65536 bytes). It carries the metadata response and `info` of version
`arch-volume-1`. The remaining bytes are little-endian FP64 bin means.
A column returns `info.column` with no trailing array. The [shared codec](../../src/host/plotfileVolume.ts)
checks the request, cardinality and finite values. The Host keeps one
isolated reader, the 15 s deadline and the 64 MiB file cap. This route also
limits work to 8192 leaves, 524288 cells, 4194304 bin intersections and
65536 chord intervals. Earlier JSON reads retain their 64 KiB response cap.

## Managed Run history

`GET /api/run/{runId}/plots` returns a bounded history of publication
notices for the selected Run or Restart. A poll consumes up to 1 MiB of its
private console. A partial line waits for its terminator. The first receipt
and the 31 most recent subsequent receipts are retained. The response marks
omissions, rejected messages and outstanding log data. Each new Restart
has its own Studio Run ID. A restarted Core can resume at a nonzero index.

The [producer](../../../src/io/plot/README.md) binds a new file to one
invocation and output index. The reader verifies the file again, including
case, path, file SHA-256, run IDs, raw and effective inputs, executable and
time. Formal metadata carries `hydroModel` from the effective record.
Version 1 predates equation selection and identifies Newtonian runs.
The selected editor model has no bearing on this field.

`GET /api/run/{runId}/plot-candidates` inspects the reserved output
directories, up to 2048 visited entries and 128 candidates. It indicates
truncation. Candidates still need explicit metadata validation. A recovered
file must carry a matching `studioPublication` value and pass the identity
checks. Its digest describes the current read. A directory timestamp or a
matching filename alone cannot establish that a Run published the file.
The [consumer checks](../../src/host/plotHistory.ts) distinguish these
recovered files from receipts replayed from the private log.
