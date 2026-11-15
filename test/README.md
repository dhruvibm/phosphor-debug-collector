# Private-bus BMC runtime checks

`bmc_runtime_test.py` runs the real generic dump-manager daemon and its generated
D-Bus dispatch against a private bus. It covers failed, signaled and stopped
workers, user dump exclusion, temporary file closes, final file readiness,
metadata persistence failures, request snapshots, action identity and restart
suppression. The fixture runs the daemon without root privileges so directory
permissions can induce actual filesystem failures.

Run it only in a disposable Docker container that has the real build dependencies,
`busctl`, `dbus-daemon`, `dbus-monitor` and Python installed. Build the generic
manager with the default BMC storage and dreport program paths. The fixture validates a named
Unavailable reply on failed property persistence against the installed callback.
The companion PDI property error declarations describe this public error contract;
the implementation also supports older generated setters using the SDK's internal
D-Bus error wrapper. The test installs
a fake `/usr/bin/dreport` and removes the container's default BMC dump storage;
it refuses to replace an existing collection program or run outside Docker.
For example, with a source mount at `/source` and a writable build area `/out`:

```sh
python3 /source/test/bmc_runtime_test.py \
    --binary /out/pdc-core/phosphor-dump-manager \
    --workdir /out/bmc-runtime --disposable-container
```

The ordinary Meson suites need neither root nor this fixture. These checks
exercise Linux source and private-bus behavior, not an image or physical BMC.
