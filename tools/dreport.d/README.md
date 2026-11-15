# dreport

dreport is a shell script that uses plugin shell scripts to collect debug
information about the system and package it into a tar.xz archive file.

The phosphor-dump-manager application will automatically run dreport in certain
failure cases, and it can also be run manually by running `dreport` or
`dreport -v`.

## Dump Types

Collection profiles are selected by installed `pl_<type>.d` directories. Profile
names start with a lowercase letter and contain up to 64 lowercase letters,
digits or underscores. The standard profiles in [sample.conf](sample.conf) are:

- core: Triggered by an application core dump
- user: The type when manually called, such as from running `dreport`.
- elog: Triggered when there are specific phosphor-logging event logs.
- checkstop: Triggered on a specific type of host crash.
- ramoops: Triggered when there is a kernel panic.

Additional profiles can be installed without changing the engine. Missing or
invalid profiles produce a summary-only archive; an installed empty profile is
valid. Core and error-log profiles still prepare the PID and event-log identifier
in the parent engine so every plugin receives the same exported values.

Public D-Bus dump types are mapped to profiles and categories by the generated
PDC type map. A build may add YAML files using `-Ddump-type-yaml-files=...`, or an
extension can append `files(...)` objects to `dump_types_yaml_files` in its Meson
file. Inputs are merged after extension selection. Each entry has the form:

```yaml
- xyz.openbmc_project.Dump.Create.DumpType.Example:
      - example
      - BMC_DUMP
```

Additional public names require the corresponding D-Bus interface schema review.
The hook supplies mappings, not new D-Bus enum definitions. Default mappings cannot
be overridden, and duplicate public names, invalid profile identifiers, malformed
categories and ambiguous error mappings fail generation. Install the matching
`pl_example.d` profile separately.

## Plugins

The plugins are the shell scripts in the [plugins.d](plugins.d) subdirectory.
They can call [provided functions](include.d/functions) to add data to the dump
archive. Each plugin needs a comment line like the following to specify which
dump types should trigger it:

```bash
# config A B
```

- 'A' is a sequence of the dump types from the mapping defined in
  [sample.conf](sample.conf).
- 'B' is a priority determines the order the plugins run in.

For example, the `bmcstate` plugin has:

```bash
# config: 12345 5
```

It will run on dump types 1 (core), 2 (user), 3 (elog), 4 (checkstop), and 5
(ramooops) with a priority of 5.

During the bitbake build, the script will be linked into a directory based on
the dump type, with the priority built into the name:

```bash
/usr/share/dreport.d# find /usr/share/dreport.d/ -name *bmcstate
/usr/share/dreport.d/plugins.d/bmcstate
/usr/share/dreport.d/pl_user.d/E5bmcstate
/usr/share/dreport.d/pl_checkstop.d/E5bmcstate
/usr/share/dreport.d/pl_elog.d/E5bmcstate
/usr/share/dreport.d/pl_core.d/E5bmcstate
```

## Packaging extension

Platforms that require a different archive format can install a packaging
extension at `/usr/share/dreport.d/include.d/package`. The extension is sourced
after the default `package()` function is declared and can replace that function
with a platform implementation.

The replacement `package()` function is responsible for creating the archive,
copying it to `dump_dir`, removing the temporary collection directory and
returning one of the standard dreport error codes. The collection and argument
handling remain common. If the extension is not installed, dreport uses its
default packaging implementation.

The packaging function must return a nonzero status when initialization,
compression or publication fails. The engine gives each job a private scratch
directory and removes its partial archives and collection on failure. Producer-owned input files are not removed
on failure. It publishes a complete archive with a rename before closing
its output descriptor, so the dump manager observes the final filename only after
all bytes are copied. A platform replacement must preserve this close-after-rename
contract. `TMP_DIR` is exported as private per-job scratch; extensions must put
temporary output there and finish persistent publication before returning.
Individual collection plugins may fail without discarding other collected diagnostics.


## Request snapshot

For BMC requests, the manager passes `--extra` as one JSON argument. The engine
writes it verbatim to `createdump_params.json` before running collection plugins,
including for empty profiles. The exported `create_dump_params` variable is also
available to a packaging extension. No request field is evaluated as shell code.

The version 1 document contains `requested` with the six original fields
`DumpType`, `ErrorType`, `EventId`, `FilePath`, `OriginatorId` and `OriginatorType`.
Qualified D-Bus type strings and original value types are preserved. A missing
field is `null`; an explicitly empty string is `""`. `effective.collectionProfile`
records the selected collection profile separately, including the default `user`
profile or the profile selected by an error mapping. Manual invocations omit the
snapshot unless `--extra` is supplied. Command-line callers supplying `--extra`
are responsible for its JSON format; the engine treats it as opaque data.


The BMC worker must finish publication before returning success. At child exit,
the manager reconciles a matching final archive even if the event loop could not
install the directory watch before publication. A terminal worker without a
matching final archive leaves a Failed entry. Temporary and metadata files do
not count as a completed archive, and an already terminal entry is preserved.


## Core source cleanup

The corefile plugin copies a core into the collection before registering deferred
source cleanup. It verifies a byte-identical copy and an unchanged regular-file
identity across the copy. The private NUL-delimited queue is outside the collection
directory and is never archived. Before packaging, the engine also checks that
later plugins have not removed or modified the verified copy.

Only a successful `package()` return permits cleanup. The engine then removes an
original only if its device, inode, size, mode and subsecond modification/change
times still match. A failed package, rejected copy, changed or replaced source,
symlink or unverifiable copy retains the original. Temporary cleanup control data
is discarded on exit. Packaging extensions must finish publication before returning
success and package the verified collection contents.

Identity verification uses GNU-compatible `stat -c` with subsecond `%y`/`%z`
fields and `cmp -s`. If those tools or a regular-file identity cannot be obtained,
cleanup is skipped and the original is retained. Deployments with different
utilities must provide equivalent behavior before relying on source cleanup.

## Failed-job scratch cleanup

Collection names remain archive basenames, while each invocation uses a separate
private directory below the temporary root. Even concurrent jobs with the same
name cannot clean each other's data. Normal exits remove only that job's scratch,
including header and partial archive files; producer core and raw dump inputs
remain outside this ownership boundary. Packaging extensions must not use the
private scratch directory as their final publication destination.

If packaging fails after the producer removes or changes a core source, cleanup
preserves its staged bytes in a new `.dreport-core-recovered.*` file beside the
source, without overwriting a replacement or triggering another `core.*`
discovery. If that recovery cannot be written, only the exceptional staged core
is retained and its path is logged. Normal repeated
failures therefore leave no duplicate scratch copies. A hard bound cannot be
promised for sole surviving cores when persistent storage is unavailable; those
exceptions require operator recovery. SIGKILL or power loss can also bypass the
exit handler. Cleanup never deletes another job or the producer's original.
