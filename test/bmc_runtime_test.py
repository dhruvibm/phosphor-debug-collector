#!/usr/bin/env python3
"""Exercise the real dump-manager daemon on a private Linux D-Bus."""

import argparse
import json
import re
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--binary", type=Path, required=True)
parser.add_argument("--workdir", type=Path, required=True)
parser.add_argument("--disposable-container", action="store_true")
args = parser.parse_args()
if (
    not args.disposable_container
    or os.geteuid() != 0
    or not Path("/.dockerenv").exists()
):
    parser.error(
        "run as root only inside an explicitly disposable Docker container"
    )
if Path("/usr/bin/dreport").exists():
    parser.error("refusing to replace an existing /usr/bin/dreport")
BINARY = args.binary.resolve()
if not BINARY.is_file():
    parser.error("the built dump-manager binary does not exist")
ROOT = args.workdir.resolve()
STORAGE = Path("/var/lib/phosphor-debug-collector/dumps")
ROOT.mkdir(exist_ok=True)
ROOT.chmod(0o777)
STORAGE.parent.mkdir(exist_ok=True)
os.chown(STORAGE.parent, 65534, 65534)
shutil.rmtree(STORAGE, ignore_errors=True)
worker = """#!/usr/bin/python3
import json, os
from pathlib import Path
import signal, sys, time
args = sys.argv[1:]
root = Path('/out/bmc-runtime')
(root / 'workerpid').write_text(str(os.getpid()))
(root / 'workerargs.json').write_text(json.dumps(args))
mode = (root / 'mode').read_text()
if mode == 'stop':
    os.kill(os.getpid(), signal.SIGSTOP)
    sys.exit(23)
if mode == 'signal':
    time.sleep(.1)
    os.kill(os.getpid(), signal.SIGKILL)
if mode == 'empty':
    sys.exit(0)
if mode == 'exit':
    time.sleep(.1)
    sys.exit(23)
path = Path(args[args.index('-d') + 1])
id = args[args.index('-i') + 1]
path.mkdir(parents=True)
if mode != 'fast':
    time.sleep(.15)
(path / '.dreport.closed').write_bytes(b'temporary')
if mode == 'persist_fail':
    (path / '.preserve').write_text('block metadata directory creation')
with (path / '.dreport.archive').open('wb') as output:
    output.write(b'complete payload')
    output.flush()
    os.fsync(output.fileno())
    os.rename(path / '.dreport.archive', path / ('obmcdump_' + id + '_1700000000.bin'))
if mode == 'publish_fail':
    time.sleep(.2)
    sys.exit(23)
"""
worker = worker.replace("Path('/out/bmc-runtime')", f"Path({str(ROOT)!r})")
Path("/usr/bin/dreport").write_text(worker)
Path("/usr/bin/dreport").chmod(0o755)
config = ROOT / "bus.conf"
config.write_text(
    """<!DOCTYPE busconfig PUBLIC '-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN' 'http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd'>
<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>
<policy context='default'><allow user='*'/><allow own='*'/><allow send_destination='*'/><allow receive_sender='*'/></policy></busconfig>"""
)
address, bus_pid = subprocess.check_output(
    [
        "dbus-daemon",
        "--config-file=" + str(config),
        "--fork",
        "--print-address=1",
        "--print-pid=1",
    ],
    text=True,
).splitlines()
env = dict(
    os.environ,
    DBUS_SYSTEM_BUS_ADDRESS=address,
    DBUS_SESSION_BUS_ADDRESS=address,
)
log = (ROOT / "daemon.log").open("w")


def unprivileged():
    os.setgroups([])
    os.setgid(65534)
    os.setuid(65534)


def start_daemon():
    return subprocess.Popen(
        [str(BINARY)], env=env, stdout=log, stderr=log, preexec_fn=unprivileged
    )


daemon = start_daemon()
monitor_log = (ROOT / "actions.log").open("w")
monitor = subprocess.Popen(
    [
        "stdbuf",
        "-oL",
        "dbus-monitor",
        "--address",
        address,
        "type='signal',interface='xyz.openbmc_project.Dump.Actions'",
    ],
    stdout=monitor_log,
    stderr=subprocess.DEVNULL,
)


def actions():
    text = (ROOT / "actions.log").read_text()
    return re.findall(
        r'member=Completed\n   string "([^"]+)"\n   string "([^"]+)"\n   object path "([^"]+)"\n   uint32 (\d+)\n   string "([^"]+)"',
        text,
    )


service = "xyz.openbmc_project.Dump.Manager"
base = "/xyz/openbmc_project/dump/bmc"


def ctl(*args, check=True):
    return subprocess.run(
        ["busctl", "--address=" + address, *args],
        env=env,
        text=True,
        capture_output=True,
        timeout=5,
        check=check,
    )


def wait(predicate, description, timeout=5):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        if predicate():
            return
        time.sleep(0.02)
    raise AssertionError(
        description + "\n" + (ROOT / "daemon.log").read_text()
    )


def mode(value):
    (ROOT / "mode").write_text(value)
    (ROOT / "workerpid").unlink(missing_ok=True)


def create():
    return ctl(
        "call",
        service,
        base,
        "xyz.openbmc_project.Dump.Create",
        "CreateDump",
        "a{sv}",
        "0",
    ).stdout.split('"')[1]


def status(path):
    result = ctl(
        "get-property",
        service,
        path,
        "xyz.openbmc_project.Common.Progress",
        "Status",
        check=False,
    )
    return (
        result.stdout.split(".")[-1].strip('"\n')
        if result.returncode == 0
        else ""
    )


def await_status(path, expected):
    wait(
        lambda: status(path) == expected,
        f"{path} did not become {expected}; got {status(path)}",
    )


def file_for(path):
    return (
        STORAGE
        / path.rsplit("/", 1)[-1]
        / ("obmcdump_" + path.rsplit("/", 1)[-1] + "_1700000000.bin")
    )


try:
    wait(
        lambda: ctl("status", service, check=False).returncode == 0,
        "daemon did not start",
    )
    assert STORAGE.is_dir(), "BMC storage was not created at startup"
    mode("exit")
    failed = create()
    await_status(failed, "Failed")
    mode("signal")
    killed = create()
    await_status(killed, "Failed")
    mode("empty")
    empty = create()
    await_status(empty, "Failed")
    mode("stop")
    stopped = create()
    wait(lambda: (ROOT / "workerpid").exists(), "worker did not start")
    pid = int((ROOT / "workerpid").read_text())
    time.sleep(0.1)
    assert status(stopped) == "InProgress"
    rejected = ctl(
        "call",
        service,
        base,
        "xyz.openbmc_project.Dump.Create",
        "CreateDump",
        "a{sv}",
        "0",
        check=False,
    )
    assert (
        rejected.returncode != 0 and "unavailable" in rejected.stderr.lower()
    ), rejected
    os.kill(pid, signal.SIGCONT)
    await_status(stopped, "Failed")
    mode("publish")
    completed = create()
    await_status(completed, "Completed")
    artifact = file_for(completed)
    assert artifact.read_bytes() == b"complete payload"
    metadata = json.loads(
        (artifact.parent / ".preserve/serialized_entry.json").read_text()
    )
    assert metadata["status"].endswith(".Completed") and metadata["size"] == 16
    ctl(
        "call",
        service,
        completed,
        "xyz.openbmc_project.Dump.Entry",
        "GetFileHandle",
    )
    arguments = json.loads((ROOT / "workerargs.json").read_text())
    snapshot = json.loads(arguments[arguments.index("--extra") + 1])
    assert snapshot["requested"]["DumpType"] is None
    assert snapshot["effective"]["collectionProfile"] == "user"
    # Wait for worker exit so that the user-dump reservation is released.
    time.sleep(0.2)
    mode("publish_fail")
    completed_then_failed = create()
    await_status(completed_then_failed, "Completed")
    time.sleep(0.35)
    assert status(completed_then_failed) == "Completed"
    mode("persist_fail")
    persist_failed = create()
    await_status(persist_failed, "Failed")
    assert file_for(persist_failed).read_bytes() == b"complete payload"
    time.sleep(0.2)
    mode("fast")
    # Delay only the manager: the worker publishes and exits before the
    # queued directory-create notification can install the file watch.
    fast = create()
    os.kill(daemon.pid, signal.SIGSTOP)
    time.sleep(0.5)
    os.kill(daemon.pid, signal.SIGCONT)
    await_status(fast, "Completed")
    assert file_for(fast).read_bytes() == b"complete payload"
    for _ in range(20):
        fast = create()
        await_status(fast, "Completed")
        time.sleep(0.03)
    mode("publish")
    raw_request = {
        "DumpType": "xyz.openbmc_project.Dump.Create.DumpType.UserRequested",
        "ErrorType": "raw=error\nwith a newline",
        "EventId": "42",
        "FilePath": "/tmp/path with spaces\n$(false)",
        "OriginatorId": "actor=one\n$literal",
        "OriginatorType": "xyz.openbmc_project.Common.OriginatedBy.OriginatorTypes.Client",
    }
    request_arguments = []
    for name, value in raw_request.items():
        request_arguments.extend(
            [
                "xyz.openbmc_project.Dump.Create.CreateParameters." + name,
                "s",
                value,
            ]
        )
    requested = ctl(
        "call",
        service,
        base,
        "xyz.openbmc_project.Dump.Create",
        "CreateDump",
        "a{sv}",
        str(len(raw_request)),
        *request_arguments,
    ).stdout.split('"')[1]
    await_status(requested, "Completed")
    arguments = json.loads((ROOT / "workerargs.json").read_text())
    snapshot = json.loads(arguments[arguments.index("--extra") + 1])
    assert snapshot["requested"] == raw_request
    time.sleep(0.1)
    assert not actions(), actions()
    preserve = file_for(completed).parent / ".preserve"
    preserve.chmod(0o555)
    failed_offload = ctl(
        "set-property",
        service,
        completed,
        "xyz.openbmc_project.Dump.Entry",
        "Offloaded",
        "b",
        "true",
        check=False,
    )
    assert failed_offload.returncode != 0
    assert daemon.poll() is None, "failed Offloaded persistence killed daemon"
    assert (
        ctl(
            "get-property",
            service,
            completed,
            "xyz.openbmc_project.Dump.Entry",
            "Offloaded",
        ).stdout.strip()
        == "b false"
    )
    assert not actions(), "failed Offloaded acknowledgement emitted an action"
    assert not json.loads((preserve / "serialized_entry.json").read_text())[
        "offloaded"
    ]
    preserve.chmod(0o755)
    ctl(
        "set-property",
        service,
        completed,
        "xyz.openbmc_project.Dump.Entry",
        "Offloaded",
        "b",
        "true",
    )
    wait(lambda: len(actions()) == 1, "missing offload action")
    offload_event = actions()[0]
    assert offload_event[1:] == (
        "Offload",
        completed,
        completed.rsplit("/", 1)[-1],
        file_for(completed).name,
    )
    ctl(
        "set-property",
        service,
        completed,
        "xyz.openbmc_project.Dump.Entry",
        "Offloaded",
        "b",
        "true",
    )
    time.sleep(0.1)
    assert len(actions()) == 1
    failing_parent = file_for(fast).parent
    failing_parent.chmod(0o555)
    failed_delete = ctl(
        "call",
        service,
        fast,
        "xyz.openbmc_project.Object.Delete",
        "Delete",
        check=False,
    )
    assert failed_delete.returncode != 0, failed_delete
    assert daemon.poll() is None, "failed filesystem delete killed daemon"
    assert status(fast) == "Completed", status(fast)
    assert file_for(fast).read_bytes() == b"complete payload"
    time.sleep(0.1)
    assert len(actions()) == 1, actions()
    failing_parent.chmod(0o755)
    ctl("call", service, fast, "xyz.openbmc_project.Object.Delete", "Delete")
    wait(lambda: len(actions()) == 2, "missing successful delete action")
    delete_event = actions()[1]
    assert delete_event[1:] == (
        "Delete",
        fast,
        fast.rsplit("/", 1)[-1],
        file_for(fast).name,
    )
    assert delete_event[0] != offload_event[0]
    assert not file_for(fast).exists()
    assert status(fast) == ""
    daemon.terminate()
    daemon.wait(timeout=5)
    time.sleep(0.1)
    assert len(actions()) == 2, "shutdown emitted an action"
    daemon = start_daemon()
    wait(
        lambda: ctl("status", service, check=False).returncode == 0,
        "restart failed",
    )
    await_status(completed, "Completed")
    ctl(
        "set-property",
        service,
        completed,
        "xyz.openbmc_project.Dump.Entry",
        "Offloaded",
        "b",
        "true",
    )
    time.sleep(0.1)
    assert (
        len(actions()) == 2
    ), "restore or repeated Offloaded=true emitted an action"
    print(
        "PASS: Offloaded persistence failure rolls back the value without an action;"
    )
    print(
        "successful actions carry prior entry/file identity and distinct IDs;"
    )
    print(
        "failed filesystem Delete retains entry/file without action and daemon stays alive;"
    )
    print(
        "repeat Offloaded=true, restart restoration and shutdown emit no action."
    )
    print(
        "PASS: storage startup, nonzero/signaled/stopped workers, user exclusion,"
    )
    print(
        "atomic publication after temp close, completed artifact preservation,"
    )
    print(
        "metadata-before-Completed, GetFileHandle, request JSON, persistence failure,"
    )
    print(
        "a frozen event-loop publication, and 20 fast publication iterations."
    )
finally:
    daemon.terminate()
    daemon.wait(timeout=5)
    monitor.terminate()
    monitor.wait(timeout=5)
    monitor_log.close()
    os.kill(int(bus_pid), signal.SIGTERM)
    log.close()
