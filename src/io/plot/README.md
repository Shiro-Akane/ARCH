# Plot output routing

[PlotIO.cpp](PlotIO.cpp) collects configured analysis fields and delegates to the
shared [HDF5 writer](../hdf5/README.md). It consumes synchronized host-visible
state and EOS callbacks supplied by the driver.

Plot files support post-processing. Restart state belongs to [chk](../chk/README.md).
Output selection is separate from time advancement and mathematical models.

Native cylindrical 2D publishes the new `cylindrical-rz-pwc` chart with semantic
revision 1. Native axes are `(r,z,inactive)` in `(cm,cm,inactive)`; cell measure is
`cm^3` per unit azimuth. `VELX/VELY/VELZ` are the physical `(r,z,phi)` components,
so the third component contributes to kinetic energy despite having no spatial
phi derivative. Full-rotation integrals multiply these measures by `2*pi`.
Only formal native publications qualify this chart; old/empty/wrong identities
or axes/units are rejected. Studio reads the recorded bounds for r-z display,
Inspector and point queries. Scientific qualification remains separate.

## Optional managed publication notice

[PlotIO](PlotIO.cpp) and [SRHD publication](../srhd/Publication.cpp) pass
their current Plotfile index to the same writer. During a managed run,
Studio supplies a UUID v4 in `ARCH_STUDIO_RUN_ID`. A formal file records
that ID and the decimal index in `SourceIdentity/studio_publication` as
`UUID/index` (an attribute). The independent Core plot run ID still
identifies the scientific run.

[PlotNotice.h](PlotNotice.h) prepares a receipt after checked close.
The writer reports it to stdout only after successful rename. In order,
its space-separated fields are `[ARCH-PLT-1]`, Studio ID, Core ID, index,
physical time, file bytes, file SHA-256, input SHA-256, executable SHA-256,
effective configuration SHA-256 and the UTF-8 path encoded as hex.
Files beyond the Studio reader's 64 MiB budget have `-` in the file digest
field. Ordinary CLI runs omit the attribute and receipt. A failed notification
does not retry publication or consume a second index.

The [Studio audit contract](../../../studio/docs/contracts/PLOTFILE_AUDIT_API.md)
describes matching, bounded history and recovery.
