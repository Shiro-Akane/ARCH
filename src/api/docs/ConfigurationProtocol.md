# Configuration transport protocol v3

The current Core publishes this configuration transport. Host and Studio consume
nullable values, provenance and structured diagnostics. Configuration inspection
is separate from initialization and run readiness. CONFIGURATION_API.md describes
the interface and its coverage. Required/default classification remains owned by
ConfigurationContractPlan.zh-CN.md; this document defines transport rather than
a separate scientific parameter catalogue.

## Envelope and compatibility

Keep schemaVersion "1.0". configuration-schema and configuration-inspection
use version "3"; capabilities.extensions.configuration must advertise "3".
Every embedded configuration result carries its own version. Unsupported
versions fail with an actionable incompatibility message and keep editor text.
Do not translate v3 missing values into v2 fallback values.

Existing commands, stdin UTF-8 limits (1 MiB), response limit (8 MiB including
newline), stdout JSON/stderr logs, and exit categories remain. Success exits 0;
request errors 2; invalid/incomplete configuration 3; response overflow 7.
A bounded error is a complete JSON envelope, never a prefix of a large reply.
Preserve confirmed request identity when possible, set coverage flags false
for omitted data, and include RESPONSE_TOO_LARGE; never label truncation ok.

## Schema parameter

Retain key/type/group/presentation/options/path/units/constraints. Add:

- requirement: {kind: "required"|"conditional"|"optional", condition: Condition}.
- applicability: Condition. Applicability and requirement are independent.
- allowedDefault: null or {value: scalar, source: "documented-default",
  evidence: string}. A legacy fallback is not sufficient evidence.
- templateRecommendations: [{value: scalar, evidence: string}]. These are
  opt-in edits; inspection and runtime must not apply them as defaults.
- usage: "simulation"|"verification"; caseId is null for standard parameters
  and an exact registered model ID for case declarations.
- defaultValue/defaultSource are removed in v3 to prevent accidental fallback.

Condition is {id: string, dependencies: string[], description: string}.
IDs identify Core-owned registered predicates, not frontend executable
expressions. Core evaluates them; clients must not infer conditions from
labels or dimensional guesses. Schema publishing does not evaluate a config.

Options retain canonical value and acceptedNames. The optional `hydro_model`
parameter defaults to `newtonian`. Its options include `available` and, for an
unavailable equation, an English `unavailableReason`. Preserve explicit input
when displaying an unavailable option. In builds with SRHD device support
metadata, `options.srhdCudaAvailable` is a boolean for the linked SRHD CUDA
implementation. An absent property means unknown in an older executable.
A true value still requires runtime device and case checks.

The Core rejects an unknown model with
`UNKNOWN_HYDRO_MODEL` and a known but omitted solver with
`HYDRO_MODEL_NOT_COMPILED` before creating the case. Other methods retain
their existing option schema. Units preserve known/dimensionless/not-applicable/
coordinate-dependent/mixed-state/not-specified distinction, including null unit.

A case that is absent from this executable needs a separate check. A
recognized built-in case filtered by the model selection reports
`CASE_NOT_COMPILED` with a rebuild command. An unrecognized registration key
reports `UNKNOWN_CASE`. For a built-in Newtonian initializer requested with
SRHD, `CASE_HYDRO_MODEL_CONFLICT` identifies the combination before Setup.
This applies even in a Newtonian-only executable. A concurrent missing-solver
hint applies only after choosing a compatible case. A Newtonian run of
`SrWave` requires BOTH to provide that fixture and the Newtonian solver. The list returned by `--list-cases` contains actual
registrations only.

## Inspection parameter

Each returned parameter contains:

- key, caseId, type, group, usage.
- inputState: "missing"|"present"|"invalid"|"duplicate".
- rawValue: string|null; locations: SourceLocation[].
- parsedValue: scalar|null: strict explicit token conversion ONLY.
- resolvedValue: scalar|null: pre-Setup configuration resolution.
- valueSource: "input"|"case-defined"|"derived"|"documented-default"|null.
- sourceEvidence: null or {owner:string, dependencies:string[]}.
- valueStage: "configuration-resolution-before-setup".
- requirement: {conditionId:string, state:"satisfied"|"not-applicable"|
  "unknown-dependency", required:boolean|null, missingDependencies:string[]}.
- applicability: {conditionId:string, state: same enum,
  missingDependencies:string[]}.
- units: the schema unit descriptor; no client conversion.

A missing token has parsedValue/rawValue null and locations [] even if a
registered default/model declaration supplies resolvedValue. Explicit false,
zero and empty string are real inputs, not absence. An invalid token remains
raw, with both values and source null; no rescue default. Duplicate entries
have rawValue null, parsedValue/resolvedValue null, source null, and all
occurrences in locations (each has rawValue). Never pick first/last silently.
A type-valid but range/combination-invalid token retains parsedValue for
display but has resolvedValue/source null and a diagnostic.

SourceLocation is {source:"stdin"|string, line:positive integer,
column:positive integer, endColumn:positive integer, rawValue:string|null}.
Columns count UTF-8 bytes, 1-based and end-exclusive; full-line malformed input
uses its physical line span. Missing keys have no invented source position.
rawValue is the exact value span after existing comment stripping, before
trim; identity hashes all original input bytes, including whitespace/comments.

Registered case-defined/derived values require authoritative declarations;
an observed Get(key, default) call does not authorize a physical default.
Derived dependencies must already be valid. Inspection does not execute Setup
to discover declarations or defaults. After Setup changes, runtime must
revalidate before publishing a complete immutable run configuration.

## Completeness, execution and diagnostics

identity retains caseId/requestId/configRevision (SHA-256 of exact UTF-8 input).
Host independently binds project/source/binary/build/session/editor revision.

coverage contains standardParametersComplete, auxiliaryParametersComplete, caseParametersComplete,
conditionsComplete and diagnosticsComplete booleans. An error response may
contain partial records, but must mark the corresponding coverage false.
Completeness is {state:"complete"|"incomplete"|"invalid"|"undetermined",
scope:"declared-configuration-before-setup"}. "complete" requires all applicable
declared requirements resolved and all applicable checks evaluated. It is
never equivalent to simulation readiness.

execution retains setup=not_executed, eos=not_loaded, cuda=not_initialized,
filesystem=not_accessed, simulationReadiness=not_checked. caseRegistration and
caseDeclarations say checked/not_checked separately. static validationStage is
"syntax"|"typed-input"|"conditional-resolution"; later run validation is separate.

Each diagnostic has code, severity, parameterKey:string|null, module:string|null,
conditionId:string|null, message, expected:{type:string|null,units:object|null},
locations:SourceLocation[], relatedKeys:string[]. Stable codes include existing
INVALID_INTEGER/INVALID_NUMBER/INVALID_BOOLEAN/INVALID_EXPRESSION/INVALID_OPTION/
INVALID_RANGE/RETIRED_PARAMETER plus MALFORMED_LINE, EMPTY_KEY, DUPLICATE_PARAMETER,
MISSING_PARAMETER, UNKNOWN_PARAMETER, UNRESOLVED_DEPENDENCY.
Do not report a dependent requirement as missing while its condition is unknown.
Collect all currently decidable errors; unknown case/species membership must
not be guessed. A global syntax error is not assigned a fabricated key.

Configuration validity and draft persistence are independent. Save preserves
raw invalid/incomplete text under the existing ownership and conflict checks.
Save does not grant Run/Restart/Preview eligibility. Explicit forbidden keys
remain visible with errors until an explicit Undo-able remove.

## Protocol fixtures and regression

Core and Studio use the same [configuration fixtures](../../../tests/api/fixtures/configuration).
The syntax input preserves explicit zero and false alongside malformed lines and duplicate keys.
Captured responses exercise complete and partial editor states.

Actual-response tests cover declared cases, empty input, missing switches and
required inputs, documented defaults, case-defined/derived values, inactive
invalid tokens, retired/unknown keys, unknown methods, path presence, raw-text
identity, unknown cases, response limits and stale Host identity.

## Declaration scope and derived summaries

The schema's parameters array is the standard catalogue. auxiliaryParameters
declares shared nonstandard input such as log_dir; caseDeclarations contains
(caseId, source, sourceSha256, parameters). caseDeclarationsComplete says whether
all registered models are represented, not whether one selected case is complete.
The Core schema enumerates all registered declarations. Dynamic composition
requires selected input. All seven editable Sod primitive inputs are required;
Get fallback arguments are not published as defaults.

Inspection parameters flatten the selected declarations with caseId retained.
Auxiliary coverage is separate. log_dir may derive from resolved out_dir as in
the existing CLI; it is not a physical default. The optional resolved summary
contains named values with valueSource and sourceEvidence, e.g. dimension from
the three explicit block counts. These summaries are not new editable keys.

The schema is query-only. Inspection evaluates formal-evolution requirements
by default; an explicit init-only caller uses the same resolver with initial-state
purpose, which can omit tmax. This internal purpose does not add a legacy-default
mode or permit ordinary runs to omit their endpoint.
