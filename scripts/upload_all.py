"""Run PlatformIO's OpenOCD upload once per connected debug probe, in parallel.

Called with the OpenOCD command line PlatformIO would run. Each Proton's onboard debug probe is
found by its USB serial number; with one probe this is the same as a normal upload.
"""
import subprocess
import sys

from serial.tools import list_ports

DEBUGPROBE = (0x2E8A, 0x000C)  # Raspberry Pi Debug Probe firmware, as on the Proton
# each OpenOCD would otherwise try to open the same GDB, telnet and TCL ports
NO_SERVERS = ["-c", "gdb_port disabled", "-c", "telnet_port disabled", "-c", "tcl_port disabled"]


def probe_serials():
    return sorted({p.serial_number for p in list_ports.comports()
                   if (p.vid, p.pid) == DEBUGPROBE and p.serial_number})


def main():
    cmd = sys.argv[1:]
    serials = probe_serials()
    if len(serials) <= 1:
        sys.exit(subprocess.call(cmd))

    # the probe has to be chosen before "program" starts OpenOCD up
    program = next(i for i, arg in enumerate(cmd) if arg.startswith("program"))
    before, after = cmd[:program - 1], cmd[program - 1:]

    print("Uploading to %d boards: %s" % (len(serials), ", ".join(serials)), flush=True)
    runs = []
    for serial in serials:
        argv = before + ["-c", "adapter serial " + serial] + NO_SERVERS + after
        runs.append((serial, subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)))

    failed = []
    for serial, proc in runs:
        output, _ = proc.communicate()
        print("\n===== probe %s =====\n%s" % (serial, output), flush=True)
        if proc.returncode:
            failed.append(serial)

    if failed:
        print("Upload FAILED on: " + ", ".join(failed))
        sys.exit(1)
    print("Uploaded to all %d boards" % len(serials))


if __name__ == "__main__":
    main()
