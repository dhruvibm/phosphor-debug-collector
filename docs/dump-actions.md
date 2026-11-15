# Successful dump entry actions

The manager hosts `xyz.openbmc_project.Dump.Actions` at its configured root
(normally `/xyz/openbmc_project/dump`). The `Completed` signal has signature
`ssous`: opaque event ID, action, entry object path, allocated uint32 dump ID,
and the final file basename captured before removal. Actions are `Delete` and
`Offload`. The interface is introspectable; its proposed central PDI schema is
provided in `interfaces/xyz/openbmc_project/Dump/Actions.interface.yaml`.

Delete is emitted only from an explicit successful delete operation, after
local removal succeeds and before the object is erased. A filesystem failure
retains the object and returns an error. Destructors and daemon shutdown do not
emit action signals. Quota rotation is an actual delete and is observable.

Offload is emitted on a live entry's false-to-true Offloaded transition. An
InitiateOffload implementation sets it only after transfer succeeds. A producer
that sets Offloaded through D-Bus remains responsible for acknowledging a
successful transfer. Initial construction, metadata restoration and repeated
true values do not emit an action.

Each process has a random session identity and a monotonically increasing event
sequence. Observers can deduplicate an event, identify the entry after deletion,
and implement platform policy without querying a removed object. The manager
does not create PELs or implement platform audit policy.

Delivery is best effort to connected observers. There is no durable outbox,
replay or exactly-once audit guarantee across observer downtime or D-Bus failure.
The interface is a separate upstream review contract; it does not depend on
undelivered generated PDI headers in order to register the actual signal ABI.

A storage error before metadata replacement retains the previous value. A
post-replacement directory-sync error is different: the new value is visible,
but durability is unconfirmed. The property operation returns Unavailable and
emits no successful action. Read the current value and retry idempotently after
storage recovery; a successful confirmation emits at most one live action.
The private prospective completion record is revalidated and synchronized on
recovery before Completed is published.
