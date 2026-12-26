# Local OpenPOWER entry management

The extension allocates entries and owns their local file lifecycle. ODC owns
collection, platform eligibility, producer correlation, IBM packaging and PEL
creation. File arrival never allocates an entry, matches another request by type,
or invokes a host-memory/NotifyDump transport.

## Entry-only registration

CreateDump defaults to InProgress. The additive parameter
`com.ibm.Dump.Create.CreateParameters.OperationStatus` accepts only the real
Progress enum strings InProgress or NotStarted. NotStarted is restricted to
System and Resource and bypasses collection admission. Resource remains Resource
with a B-prefixed identifier even without a resource selector. This wire contract
requires the paired PDI schema review; a literal key in C++ does not deploy it.
The PELID generated interface is another paired SDK requirement. Its uint32 EID
association is supplied through ErrorLogId; it is not a PLID or a logging-object
path. Values wider than uint32 are rejected. PDC does not create the PEL.

Keep ODC's `--enable-staged-entry-registration` disabled until the paired PDC,
PDI and ODC runtime have been deployed and tested. Restored pending entries keep
their exact original StartTime and status. ODC must distinguish their discovery
from a new collection request and must not replay activation after PDC restart.
Unknown/ambiguous raw producer identity remains an ODC reconciliation decision.

## Durable state and completion

`<dump-root>/.allocator.json` retains the low-28-bit high-water counter, including
after entry deletion. Corrupt allocator state refuses new registrations. On the
first upgrade, absent allocator metadata is initialized from existing known
entry directories; earlier deleted identifiers cannot be reconstructed.

`<ID>/.preserve/openpower_entry.json` version 2 is the entry reservation and
committed metadata record. It contains the exact ID, status, original StartTime,
originator, PELID, type-specific metadata, offload acknowledgement and, after
completion, final basename/size/time. Writes use a private temporary file,
file fsync, atomic rename and directory fsync. Pending reservations are committed
before publication. Old version-1 metadata and valid legacy artifacts are read
and upgraded without importing the older host transport.

Only a regular non-symlink final SYSDUMP/RSCDUMP file with matching entry directory,
ID, type tag and valid UTC timestamp can complete a known reservation. Multiple
final files are ambiguous and retained. The artifact and completed record are
committed before all final live properties and the last transition to Completed.
External property writes cannot manufacture Completed. Failed metadata writes
retain the prior live state and are retried by close/move events and periodic
reconciliation. Repeated events for the same committed artifact are idempotent;
a different artifact cannot silently replace an already completed entry.

Startup restores pending and completed entries and announces fully initialized
objects once. Only registered NotStarted and InProgress entries watch for file
publication. They share an inotify instance through sd-event. Completion,
failure, abort or deletion releases the entry's watch. Retrying a failed or
aborted entry re-arms it.

Recovery adds up to 64 new watches per pass to bound temporary directory
descriptors. It scans every pending directory after attempting to arm its
watch, including those still waiting for a watch. The five-second retry
therefore also covers missed events and watch setup failures. Corrupt records
or mismatching committed files remain on disk. PDC never deletes ODC's raw
staged copy. The final producer name and close/move publication convention are
readiness inputs. They do not prove PLDM transfer completion or qualify HMC
consumption.

Explicit local deletion removes the reservation directory, syncs its parent and
only then removes the object. Ordinary permission failures are checked before
payload/metadata removal. A filesystem failure returns a typed error and retains
the live object; unexpected storage failures can still require reconciliation.
Offload acknowledgement commits its state before the common successful-action
signal. Initial construction/restoration does not emit action audit events.

The focused tests use real generated interfaces and a private Linux bus. These
checks do not qualify an image, BMC, MPIPL, PLDM producer contract or hardware.
