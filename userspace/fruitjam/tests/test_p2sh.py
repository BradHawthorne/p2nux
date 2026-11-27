# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""/init's shell and applets on the host, and stack_bound.py; nothing touches the board.

p2sh.c built with the host's gcc and -DP2SH_HOST is the same shell and applets the board runs, with init's mounts
left out and its decisions reached through test seams (--initctl-host, --shell-end-host, --printk-host,
--runtime-host, --card-check-host): what a host can run of init, run as init runs it. The card's ext2 is checked
against e2fsprogs where the host has them.
"""
import hashlib
import os
from pathlib import Path
import pwd
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import unittest

HERE = Path(__file__).resolve().parents[1]


def setUpModule():
    global TMP, P2SH
    TMP = tempfile.TemporaryDirectory()
    P2SH = Path(TMP.name) / "p2sh"
    subprocess.run(["gcc", "-std=c11", "-Os", "-Wall", "-Wextra", "-Werror", "-DP2SH_HOST", str(HERE / "p2sh.c"),
                    str(HERE / "parser.c"), "-o", str(P2SH)], check=True)


def tearDownModule():
    TMP.cleanup()


def sh(command, cwd=None, args=(), stdin=None):
    return subprocess.run([P2SH, "sh", "-c", command, *args], cwd=cwd, input=stdin, capture_output=True, timeout=20)


def script(text, cwd, *args):
    path = Path(cwd) / "script.sh"
    path.write_text(text)
    return subprocess.run([P2SH, "sh", path, *args], cwd=cwd, capture_output=True, timeout=20)


class Language(unittest.TestCase):
    def check(self, cases, cwd=None):
        for command, want in cases:
            with self.subTest(command=command):
                r = sh(command, cwd)
                self.assertEqual((r.returncode, r.stdout), (0, want), r.stderr)

    def test_words_variables_and_quotes(self):
        self.check([
            ("echo a  b   c", b"a b c\n"),
            ("x=1; y=\"two words\"; echo $x \"$y\" '$y' ${x}z", b"1 two words $y 1z\n"),
            ("echo \"a\\$b\" 'c\\d'", b"a$b c\\d\n"),
            ("x=5; echo $((x * 3 + 1)) $((7 / 2)) $((7 % 3)) $((1 << 4)) $(( (2 + 3) * -2 ))", b"16 3 1 16 -10\n"),
            ("echo $(echo inner) \"$(echo a; echo b)\"", b"inner a\nb\n"),
            ("false; echo $?; true; echo $?", b"1\n0\n"),
        ])

    def test_positional_parameters(self):
        with tempfile.TemporaryDirectory() as d:
            r = script("echo $# $1 $2\necho all=$@ star=$*\necho $0\n", d, "alpha", "beta")
            self.assertEqual((r.returncode, r.stdout),
                             (0, b"2 alpha beta\nall=alpha beta star=alpha beta\n" + str(Path(d) / "script.sh").encode()
                              + b"\n"), r.stderr)
        r = sh("echo $0 $1 $#", args=("named", "one"))
        self.assertEqual((r.returncode, r.stdout), (0, b"named one 1\n"))

    def test_control_flow(self):
        self.check([
            ("if true; then echo yes; else echo no; fi", b"yes\n"),
            ("if false; then echo a; elif true; then echo b; else echo c; fi", b"b\n"),
            ("i=; while test \"$i\" != xxx; do i=${i}x; echo $i; done", b"x\nxx\nxxx\n"),
            ("until test -n \"$j\"; do j=set; echo once; done; echo $j", b"once\nset\n"),
            ("for x in 1 2 3 4; do test $x = 2 && continue; test $x = 4 && break; echo $x; done; echo after",
             b"1\n3\nafter\n"),
            ("for a in 1 2; do for b in x y; do test $b = y && continue 2; echo $a$b; done; done", b"1x\n2x\n"),
            ("{ echo a; echo b; } && echo c", b"a\nb\nc\n"),
            ("case abc in a*) echo star;; *) echo other;; esac", b"star\n"),
            ("false || echo or; true && echo and", b"or\nand\n"),
        ])
        for command in ("if true; then echo x", "while true; do echo x", "if true; then echo x; done"):
            with self.subTest(refused=command):
                self.assertEqual(sh(command).returncode, 2)

    def test_functions(self):
        self.check([
            ("f() { echo f:$1:$2:$#; return 3; }; f one two; echo st=$?", b"f:one:two:2\nst=3\n"),
            ("g() { for w in \"$@\"; do echo w=$w; done; }; g p \"q r\" s", b"w=p\nw=q r\nw=s\n"),
            ("fact() { if test $1 = x; then echo base; else fact x; fi; }; fact y", b"base\n"),
        ])

    def test_pipes_redirections_and_globs(self):
        with tempfile.TemporaryDirectory() as d:
            for name in ("b.txt", "a.txt", "c.log"):
                (Path(d) / name).write_text(name + "\n")
            self.check([
                ("echo *.txt", b"a.txt b.txt\n"),
                ("echo 'q*.txt' *.none", b"q*.txt *.none\n"),
                ("cat a.txt b.txt | grep b", b"b.txt\n"),
                ("echo one > o; echo two >> o; cat < o", b"one\ntwo\n"),
                ("cat missing 2> e; test -s e && echo said", b"said\n"),
                ("echo x | cat | cat | wc -c", b"2\n"),
            ], cwd=d)

    def test_here_documents(self):
        def left():
            return sorted(p.name for p in Path("/tmp").glob(".p2sh-*"))
        before = left()
        with tempfile.TemporaryDirectory() as d:
            for text, want in (("x=world\ncat <<EOF\nhello $x\nsum $((1 + 2))\nEOF\n", b"hello world\nsum 3\n"),
                               ("x=v\ncat <<'EOF'\n$x \\$\nEOF\n", b"$x \\$\n"),
                               ("cat <<-EOF\n\tindented\n\tEOF\necho after\n", b"indented\nafter\n"),
                               ("for i in 1 2\ndo\n  cat <<EOF\nline $i\nEOF\ndone\n", b"line 1\nline 2\n")):
                with self.subTest(text=text):
                    r = script(text, d)
                    self.assertEqual((r.returncode, r.stdout), (0, want), r.stderr)
                    r = sh(text, d)
                    self.assertEqual((r.returncode, r.stdout), (0, want), r.stderr)
            r = sh("cat <<EOF\nno end\n", d)
            self.assertEqual(r.returncode, 2)
            self.assertIn(b"here-document without its delimiter", r.stderr)
        self.assertEqual(left(), before, "the shell leaves no here-document file behind")


class Applets(unittest.TestCase):
    """the commands /init answers to by name, as a /bin link to it runs them"""

    def run_applet(self, *argv, cwd=None, stdin=None):
        return subprocess.run([P2SH, *argv], cwd=cwd, input=stdin, capture_output=True, timeout=120)

    def test_text_tools(self):
        data = b"".join(b"line %d\n" % i for i in range(1, 8))
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / "f"
            f.write_bytes(data)
            for argv, want in ((("head", "-n", "2", str(f)), b"line 1\nline 2\n"),
                               (("tail", "-2", str(f)), b"line 6\nline 7\n"),
                               (("wc", "-l", str(f)), b"7 %s\n" % str(f).encode()),
                               (("grep", "-n", "line 3", str(f)), b"3:line 3\n"),
                               (("cat", str(f)), data)):
                with self.subTest(argv=argv[0]):
                    r = self.run_applet(*argv)
                    self.assertEqual((r.returncode, r.stdout), (0, want), r.stderr)

    def test_files(self):
        with tempfile.TemporaryDirectory() as d:
            r = sh("mkdir sub && echo hi > sub/a && cp sub/a b && mv b c && ln -s c l && cat l && rm c l && ls sub",
                   d)
            self.assertEqual((r.returncode, r.stdout), (0, b"hi\na\n"), r.stderr)
            r = sh("touch t && chmod 640 t && stat t", d)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(stat.S_IMODE(os.stat(Path(d) / "t").st_mode), 0o640)
            r = sh("echo abc > x; echo abd > y; cmp x y", d)
            self.assertEqual(r.returncode, 1)

    def test_test_and_brackets(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "f").write_text("x")
            for expr, status in (("-f f", 0), ("-d f", 1), ("-e none", 1), ("-s f", 0), ("3 -lt 4", 0),
                                 ("abc = abc", 0), ("-z ''", 0), ("-n ''", 1)):
                with self.subTest(expr=expr):
                    self.assertEqual(sh(f"test {expr}", d).returncode, status)
                    self.assertEqual(sh(f"[ {expr} ]", d).returncode, status)

    def test_who(self):
        name = pwd.getpwuid(os.geteuid()).pw_name.encode()
        self.assertEqual(sh("whoami").stdout, name + b"\n")
        self.assertTrue(sh("id").stdout.startswith(b"uid=%d(" % os.getuid()))

    def test_issue_expands_gettys_escapes(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / "issue"
            f.write_text("p2nux: \\s \\r (\\l) \\n \\m \\\\ \\q\n")
            u = os.uname()
            self.assertEqual(sh(f"issue {f}").stdout.decode(),
                             f"p2nux: {u.sysname} {u.release} (console) {u.nodename} {u.machine} \\ \\q\n")
            self.assertNotEqual(sh(f"issue {d}/none").returncode, 0)

    @unittest.skipUnless(shutil.which("e2fsck"), "needs e2fsprogs' e2fsck")
    def test_mkfs_ext2_makes_what_e2fsck_accepts(self):
        """mkfs.ext2 on a 64 MiB image; e2fsck, the reference checker, finds nothing to fix, and fsck.ext2 agrees"""
        with tempfile.TemporaryDirectory() as d:
            image = Path(d) / "card.img"
            with image.open("wb") as fh:
                fh.truncate(64 * 1024 * 1024)
            r = self.run_applet("mkfs.ext2", "card.img", cwd=d)
            self.assertEqual(r.returncode, 0, r.stderr)
            made = hashlib.sha256(image.read_bytes()).hexdigest()
            r = subprocess.run([shutil.which("e2fsck"), "-fn", str(image)], capture_output=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = self.run_applet("fsck.ext2", "card.img", cwd=d)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(hashlib.sha256(image.read_bytes()).hexdigest(), made, "a clean card is not written")


class Jobs(unittest.TestCase):
    """kill %n signals and returns: a job that catches the signal runs on, a stopped one is continued to act on it"""

    def test_kill_a_job_that_catches_the_signal(self):
        catcher = ("python3 -c 'import signal, time; signal.signal(signal.SIGUSR1, "
                   "lambda *a: print(\"caught\", flush=True)); time.sleep(60)'")
        r = sh(f"{catcher} & sleep 1; kill -10 %1; echo after; sleep 1; jobs; kill %1; sleep 1; jobs; echo end")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.count(b"caught"), 1, r.stdout)
        self.assertIn(b"after\n", r.stdout)
        self.assertRegex(r.stdout, rb"\[1\] Running [^\n]*\n")
        self.assertTrue(r.stdout.endswith(b"end\n"), r.stdout)

    def test_kill_a_stopped_job(self):
        r = sh("sleep 60 & kill -19 %1; jobs; kill %1; sleep 1; jobs; echo end")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertRegex(r.stdout, rb"^\[1\] [0-9]+\n\[1\] Stopped sleep\n\[1\]\+ Done sleep\nend\n$")


class Init(unittest.TestCase):
    def test_a_console_shell_on_a_named_tty(self):
        """sh --console TTY opens /dev/TTY as its session's terminal: on any tty but the USB serial port it says
        to press Enter, starts at the Enter, runs commands there and ends at exit. A pty stands in for ttyFJ0."""
        import pty, select
        master, slave = pty.openpty()
        name = os.ttyname(slave)[len("/dev/"):]
        os.close(slave)
        proc = subprocess.Popen([P2SH, "sh", "--console", name], stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        seen = b""

        def until(text, timeout=10):
            nonlocal seen
            end = time.monotonic() + timeout
            while text not in seen and time.monotonic() < end:
                if select.select([master], [], [], 0.2)[0]:
                    try:
                        seen += os.read(master, 4096)
                    except OSError:         # EIO until the shell has opened its end
                        time.sleep(0.05)
            return text in seen

        try:
            self.assertTrue(until(b"Press Enter to start a shell."), seen)
            self.assertNotIn(b"p2sh ready", seen)
            os.write(master, b"\r")
            self.assertTrue(until(b"p2sh ready"), seen)
            os.write(master, b"echo on-the-console\r")
            self.assertTrue(until(b"on-the-console\r\n"), seen)
            os.write(master, b"exit\r")
            self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
            os.close(master)

    def test_a_console_name_that_leaves_dev_is_refused(self):
        r = subprocess.run([P2SH, "sh", "--console", "../etc/passwd"], capture_output=True, timeout=5)
        self.assertEqual(r.returncode, 1)
        self.assertIn(b"console tty", r.stderr)

    def test_initctl_bytes(self):
        """each byte on /dev/initctl as init's handler reads it: `r` the restart, `h` the halt, anything else
        nothing"""
        r = subprocess.run([P2SH, "--initctl-host"], input=b"rxh", capture_output=True, timeout=5)
        self.assertEqual((r.returncode, r.stdout), (0, b"restart\nhalt\n"))

    def test_halt_and_reboot_ask_init(self):
        """halt, poweroff and shutdown -h now write `h` to init's FIFO, shutdown -r now `r`; with nothing reading
        the request fails rather than waits. The host build writes the FIFO P2SH_INITCTL names."""
        with tempfile.TemporaryDirectory() as d:
            fifo = Path(d) / "initctl"
            os.mkfifo(fifo)
            reader = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
            try:
                env = {**os.environ, "P2SH_INITCTL": str(fifo)}
                for command, byte in (("halt", b"h"), ("poweroff", b"h"), ("shutdown -h now", b"h"),
                                      ("shutdown -r now", b"r")):
                    with self.subTest(command=command):
                        r = subprocess.run([P2SH, "sh", "-c", command], env=env, capture_output=True, timeout=5)
                        self.assertEqual(r.returncode, 0, r.stderr)
                        self.assertEqual(os.read(reader, 16), byte)
            finally:
                os.close(reader)
            env = {**os.environ, "P2SH_INITCTL": str(Path(d) / "none")}
            self.assertNotEqual(subprocess.run([P2SH, "sh", "-c", "halt"], env=env, capture_output=True,
                                               timeout=5).returncode, 0)
            self.assertEqual(sh("shutdown now").returncode, 1)

    def test_the_console_shells_end_is_logged(self):
        for how, n, said in (("exit", 0, "status 0"), ("exit", 3, "status 3"), ("signal", 1, "signal 1"),
                             ("signal", 9, "signal 9")):
            with self.subTest(how=how, n=n):
                r = subprocess.run([P2SH, "--shell-end-host", how, str(n)], capture_output=True, timeout=5)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertRegex(r.stdout.decode(), rf"\Ap2nux: console shell [1-9][0-9]* ended: {said}\n\Z")

    def test_the_console_loglevel(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "printk"
            path.write_bytes(b"7\n")
            r = subprocess.run([P2SH, "--printk-host", str(path)], capture_output=True, timeout=5)
            self.assertEqual((r.returncode, path.read_bytes()), (0, b"4\n"))
            self.assertEqual(subprocess.run([P2SH, "--printk-host", str(Path(d) / "none" / "printk")],
                                            capture_output=True, timeout=5).returncode, 1)

    def test_runtime_directories_and_protected_tmp(self):
        knobs = ("protected_symlinks", "protected_hardlinks", "protected_fifos", "protected_regular")
        env = {k: v for k, v in os.environ.items() if k != "XDG_RUNTIME_DIR"}
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(Path(d) / "fs")
            for k in knobs:
                (Path(d) / "fs" / k).write_text("0\n")
            r = subprocess.run([P2SH, "--runtime-host", d], capture_output=True, timeout=5, env=env)
            user = Path(d) / "run" / str(os.getuid())
            self.assertEqual((r.returncode, r.stdout), (0, f"{user}\n".encode()))
            self.assertEqual(stat.S_IMODE(os.stat(Path(d) / "run").st_mode), 0o755)
            self.assertEqual(stat.S_IMODE(os.stat(user).st_mode), 0o700)
            self.assertEqual([(Path(d) / "fs" / k).read_text() for k in knobs], ["1\n"] * 4)

    def test_a_missing_card_is_not_a_check(self):
        """init checks the card only once its node exists; the seam's missing path is exit 8, a read-only mount"""
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([P2SH, "--card-check-host", "missing.img"], cwd=d, capture_output=True, timeout=20)
            self.assertEqual((r.returncode, r.stdout), (8, b"ro 8\n"))


# a call graph as gcc's -fcallgraph-info=su writes it (labels hold a literal \n) and its objdump listing: main calls
# an operation GCC cloned (a.c:op.isra.0) that calls through a pointer, and a walk it split (a.c:walk.part.0) that
# calls itself; f has two clones, so its bare name names neither
BOUND_CI = r'''graph: { title: "a.c"
node: { title: "main" label: "main\na.c:1:5\n16 bytes (static)" }
node: { title: "a.c:op.isra.0" label: "op.isra.0\na.c:2:13\n8 bytes (static)" }
node: { title: "sect" label: "sect\na.c:3:5\n4 bytes (static)" }
node: { title: "a.c:walk.part.0" label: "walk.part.0\na.c:4:13\n12 bytes (static)" }
node: { title: "a.c:f.isra.0" label: "f.isra.0\na.c:5:13\n4 bytes (static)" }
node: { title: "a.c:f.constprop.0" label: "f.constprop.0\na.c:5:13\n4 bytes (static)" }
edge: { sourcename: "main" targetname: "a.c:op.isra.0" }
edge: { sourcename: "a.c:op.isra.0" targetname: "__indirect_call" }
edge: { sourcename: "main" targetname: "a.c:walk.part.0" }
edge: { sourcename: "a.c:walk.part.0" targetname: "a.c:walk.part.0" }
}
'''
BOUND_DUMP = "".join(f"0000{a:x} <{n}>:\n    {a:x}:\tpush\t{{r4, lr}}\n\n" for a, n in (
    (0x1000, "main"), (0x1010, "op.isra.0"), (0x1020, "sect"), (0x1030, "walk.part.0"), (0x1040, "f.isra.0"),
    (0x1050, "f.constprop.0")))


class StackBound(unittest.TestCase):
    """stack_bound.py: every indirect call named, every recursion bounded, the deepest stack held to the limit; a
    function GCC cloned is named by its source name when it has one clone"""

    def run_bound(self, *args, limit="4096"):
        with tempfile.TemporaryDirectory() as d:
            ci, dump = Path(d) / "a.ci", Path(d) / "a.objdump"
            ci.write_text(BOUND_CI)
            dump.write_text(BOUND_DUMP)
            return subprocess.run([sys.executable, "-B", HERE / "stack_bound.py", "--limit", limit, *args, ci, dump],
                                  capture_output=True, text=True, timeout=30)

    def test_indirect_calls_and_recursion_must_be_named(self):
        r = self.run_bound()
        self.assertEqual(r.returncode, 2, r.stdout)
        self.assertIn("indirect calls in the program's own code: a.c:op.isra.0", r.stdout)
        r = self.run_bound("--indirect", "a.c:op=sect")
        self.assertEqual(r.returncode, 2, r.stdout)
        self.assertIn("recursion with no --bound: a.c:walk.part.0 -> a.c:walk.part.0", r.stdout)
        r = self.run_bound("--indirect", "a.c:op=sect", "--bound", "a.c:walk=3")
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("walk.part.0 x3", r.stdout)
        r = self.run_bound("--indirect", "a.c:op.isra.0=sect", "--bound", "a.c:walk.part.0=3")
        self.assertEqual(r.returncode, 0, r.stdout)

    def test_the_limit(self):
        # main 16 + walk 12 x 3 = 52 bytes, its deepest path
        r = self.run_bound("--indirect", "a.c:op=sect", "--bound", "a.c:walk=3", limit="52")
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("deepest stack: 52 bytes", r.stdout)
        r = self.run_bound("--indirect", "a.c:op=sect", "--bound", "a.c:walk=3", limit="51")
        self.assertEqual(r.returncode, 1, r.stdout)

    def test_an_unassigned_field_and_an_ambiguous_name(self):
        self.assertEqual(self.run_bound("--unassigned", "a.c:op", "--bound", "a.c:walk=3").returncode, 0)
        r = self.run_bound("--unassigned", "sect", "--indirect", "a.c:op=sect", "--bound", "a.c:walk=3")
        self.assertEqual(r.returncode, 2, r.stdout)
        self.assertIn("--unassigned sect: sect makes no indirect call", r.stdout)
        r = self.run_bound("--indirect", "a.c:op=sect", "--bound", "a.c:walk=3", "--bound", "a.c:f=2")
        self.assertEqual(r.returncode, 2, r.stdout)
        self.assertIn("--bound a.c:f: not one function of the program", r.stdout)


if __name__ == "__main__":
    unittest.main()
