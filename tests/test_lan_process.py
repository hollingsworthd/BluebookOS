"""Linux integration check for the deployed guest launcher and a loopback test daemon."""

import os
from pathlib import Path
import secrets
import shlex
import sys
import time
from unittest.mock import patch

from test_host import ROOT, host_daemon


def test_lan_process(binary):
    guest = ROOT / "deploy/bluebookos-guest"
    owner = shlex.quote(str(Path.home()))
    runtime = shlex.quote(os.getenv("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}")
    marker = "/tmp/guest-" + secrets.token_hex(12)
    with patch.dict(os.environ, BLUEBOOKOS_TEST_CANARY="private"), \
            host_daemon(binary, terminal="/bin/cat", lan_terminal=guest) as post:

        def open_guest():
            reply = post(200, lan=True, type="open", cols=90, rows=24)
            assert set(reply) == {"token"} and reply["token"]
            return reply["token"]

        def send(token, command):
            post(204, lan=True, type="input", token=token, data=command + "\n")

        def expect(token, output):
            deadline = time.monotonic() + 12
            received = b""
            while time.monotonic() < deadline:
                received += post((200, 204), lan=True, type="read", token=token)
                if output in received:
                    return
            raise AssertionError((output, received[-1024:]))

        def check(token, command):
            # A PTY echoes typed commands. Only the shell can produce the formatted status.
            send(token, command + r"""; printf '\nRESULT:%d\n' "$?" """)
            expect(token, b"RESULT:0")

        def close(token):
            post(204, lan=True, type="close", token=token)
            post(410, lan=True, type="read", token=token)

        first = open_guest()
        # Wait for real command output while the shell is still blocked on input.
        send(first, r"""printf '\nLIVE:%s\n' "$(uname -s)"; read -r ack && printf 'ACK:%s\n' "$ack" """)
        expect(first, b"LIVE:Linux")
        post(204, lan=True, type="input", token=first, bytes=list(b"continue\n"))
        expect(first, b"ACK:continue")
        post(204, lan=True, type="resize", token=first, cols=103, rows=37)
        check(first, r"""[[ $- == *i* && -t 0 && -t 1 && $(stty size) == '37 103' ]]""")
        check(first, '[[ $(whoami) == guest && $(pwd) == /home/guest ]]')
        check(first, '[[ ! -w /usr/bin && ! -e /etc/shadow && ! -e /run/user ]]')
        check(first, '[[ $(awk \'BEGIN {print 6 * 7}\') == 42 ]]')
        check(first, '[[ $(wc -l < /proc/net/dev) == 3 ]] && grep -q "lo:" /proc/net/dev')
        check(first, f"[[ $HOME != {owner} && ! -e {owner} && ! -e {runtime} ]]")
        check(first, '[[ -z $BLUEBOOKOS_TEST_CANARY$BLUEBOOKOS_HOME$BLUEBOOKOS_ROOT'
                     '$XDG_RUNTIME_DIR$DBUS_SESSION_BUS_ADDRESS ]]')
        staged = ROOT / "build/guest-tools"
        for name in ("git", "codex", "opencode"):
            path = staged / name
            if path.is_file() and not path.is_symlink() and os.access(path, os.X_OK):
                mount = f"/opt/bluebookos/bin/{name}"
                check(first, f"[[ $(command -v {name}) == {mount} && ! -w {mount} ]]")
        git = os.access("/usr/bin/git", os.X_OK) or os.access(staged / "git", os.X_OK)
        if git:
            check(first, "git status && echo hello > greeting && git add greeting && "
                         "git -c user.name=guest -c user.email=guest@localhost commit -qm hello && "
                         "git status --short && [[ $(git show HEAD:greeting) == hello ]]")
        check(first, f"printf first > {marker}")

        second = open_guest()
        assert first != second
        check(second, "[[ ! -e greeting ]]")
        if git:
            check(second, "git status && ! git rev-parse --verify HEAD")
        check(second, f"[[ ! -e {marker} ]] && printf second > {marker}")
        check(first, f"[[ $(< {marker}) == first ]]")
        close(second)
        check(first, f"[[ $(< {marker}) == first ]]")
        close(first)
        assert not post(200, type="visitors")["visitors"]
        print("Interactive LAN processes, live output, resize, isolation and disconnect passed.")


if __name__ == "__main__":
    test_lan_process(Path(sys.argv[1] if len(sys.argv) > 1 else "build/native/bluebookosd").resolve())
