# New collection requests and restored entries

The OpenPOWER manager at `/xyz/openbmc_project/dump/system` exposes
`org.open_power.Dump.Collection.Requested(o Entry)` as an introspectable signal.
It emits this signal only after a new normal InProgress CreateDump entry has
durable request metadata and has been announced with InterfacesAdded.

Restoration, NotStarted entry-only registration, final-file completion and
property updates never emit Requested. InterfacesAdded is discovery: it does
not authorize another collection or reboot. This distinction requires no
wall-clock guesses and preserves original request timestamps across restarts.

ODC matches the dump-manager sender and this signal, reads the named entry's
current properties, and verifies InProgress before dispatch. It revalidates
platform eligibility before disruptive execution. The independent admission
provider checks collector readiness before new normal requests are accepted.
The proposed central PDI schema is provided under `interfaces/org/open_power`.

Delivery is best effort, without a durable acknowledged dispatch protocol. A
consumer crash or D-Bus failure can leave a durable pending request for explicit
reconciliation. It is never automatically turned into another MPIPL. The
paired ODC collector must start at boot and retain its durable MPIPL activation
lease; a matching existing lease suppresses another StartUnit even when its
previous activation outcome is unknown. Deploy the paired PDC/ODC interfaces
and service activation files together.
