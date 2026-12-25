"""Interactive le_shell's line editing, on a pseudo-terminal.

The test queues a command with `le_shell_enqueue_tcl_command`, as a GUI
action does, while a half-typed line sits at the prompt: the command must
run, the shell must survive, and the half-typed line must still be there
to finish. Then Up recalls the last line, Tab completes a command name,
Ctrl-C drops a half-typed line, and `help` fits the terminal's width as it
is when the command runs. HOME points at the work directory so
the user's saved settings are neither read nor written.

Usage: shell_gui_command_test.py <le_shell> <le_tcl module> <procs> <work dir>
"""

import fcntl
import os
import pty
import select
import struct
import subprocess
import sys
import termios
import time


def main() -> int:
    le_shell, module, procs, work_dir = sys.argv[1:5]
    os.makedirs(work_dir, exist_ok=True)
    primary, secondary = pty.openpty()
    proc = subprocess.Popen(
        [le_shell, "-module", module, "-procs", procs],
        stdin=secondary,
        stdout=secondary,
        stderr=secondary,
        env={**os.environ, "HOME": work_dir, "TERM": "xterm"},
        close_fds=True,
    )
    os.close(secondary)
    output = bytearray()

    def read_until(marker: bytes, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        while marker not in output:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([primary], [], [], remaining)[0]:
                return False
            try:
                chunk = os.read(primary, 4096)
            except OSError:
                return False
            if not chunk:
                return False
            output.extend(chunk)
        return True

    def fail(message: str) -> int:
        proc.kill()
        proc.wait()
        print(f"{message}\noutput:\n{output.decode(errors='replace')}", file=sys.stderr)
        return 1

    if not read_until(b"le_shell > ", 60):
        return fail("no prompt")
    # The typed line queues the command; "puts ab" is half-typed at the
    # next prompt when the event hook runs it.
    os.write(primary, b"le_shell_enqueue_tcl_command {puts gui_[string toupper command]_ran}\nputs ab")
    if not read_until(b"gui_COMMAND_ran", 20):
        return fail("queued command didn't run")
    if not read_until(b"le_shell > puts ab", 10):
        return fail("half-typed line not redrawn")
    os.write(primary, b"c\n")
    if not read_until(b"abc", 10):
        return fail("half-typed line lost")
    # Up recalls the last line.
    del output[:]
    os.write(primary, b"\x1b[A\n")
    if not read_until(b"\nabc", 20):
        return fail("Up didn't recall the last line")
    # Tab completes the only command starting with this, adding a space;
    # Ctrl-C then drops the line.
    del output[:]
    os.write(primary, b"read_le\t")
    if not read_until(b"le_shell > read_lef ", 20):
        return fail("Tab didn't complete the command name")
    os.write(primary, b"\x03")
    # Ctrl-C drops the half-typed line; the next one runs on its own.
    os.write(primary, b"puts never_[string toupper run]\x03")
    if not read_until(b"le_shell > ", 10):
        return fail("no prompt after Ctrl-C")
    os.write(primary, b"puts after_[string toupper interrupt]\n")
    if not read_until(b"after_INTERRUPT", 10):
        return fail("the line after Ctrl-C didn't run")
    if b"never_RUN" in output:
        return fail("Ctrl-C didn't drop the line")
    for columns in (70, 110):
        fcntl.ioctl(primary, termios.TIOCSWINSZ, struct.pack("HHHH", 40, columns, 0, 0))
        del output[:]
        os.write(primary, b"help get_p*\nputs help_[string toupper done]\n")
        if not read_until(b"help_DONE", 20):
            return fail("help didn't finish")
        entries = [line for line in output.decode().replace("\r", "").split("\n") if line.startswith(("get_p", "    "))]
        longest = max((len(line) for line in entries), default=0)
        if not columns - 25 < longest < columns:
            return fail(f"help's longest line is {longest} on a terminal {columns} wide")
    # ::le_shell_builtin_exit skips the interactive `exit`'s unsaved-changes prompt.
    os.write(primary, b"::le_shell_builtin_exit 3\n")
    try:
        status = proc.wait(timeout=20)
    except subprocess.TimeoutExpired:
        return fail("le_shell didn't exit")
    if status != 3:
        return fail(f"expected exit status 3, got {status}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
