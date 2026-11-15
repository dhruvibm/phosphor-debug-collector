# OpenPOWER platform admission

The OpenPOWER extension validates request syntax, type selection and local
entry metadata. For normal collection requests it calls the independent ODC
provider before constructing a public entry:

- Service/interface: `org.open_power.Dump.Admission`
- Object: `/org/open_power/dump/admission`
- Method: `Validate(s dumpType) -> void`
- Input: a fully qualified `com.ibm.Dump.Create.DumpType` value
- Bound: five seconds for the entire call

ODC owns host-state, BIOS dump-active and platform dump-enable policy and
collector readiness. The provider never calls PDC and never starts collection.
It runs independently of the collection monitor so synchronous ODC-originated
CreateDump calls cannot wait on that monitor's own callback loop.

Disabled, NotAllowed and Unavailable are returned synchronously to callers.
Provider absence, activation failure, timeout and unexpected D-Bus errors
become Unavailable before entry publication. There is no permissive local
fallback. The image must install the paired ODC provider and activation files.

Restricted System/Resource NotStarted registration bypasses admission. It
records already collected data and must not trigger collection or a reboot.
ODC revalidates eligibility before disruptive execution; eligibility can change
after admission. The fixed CreateDump wire signature is unchanged.
