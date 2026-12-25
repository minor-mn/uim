# Runs uim in a pseudo terminal, types keys and checks the files it leaves.
# The terminal stands in for fm-ee2e when a test wants the shared register
# (OSC 7520).
#
#   python3 test/run.py build/uim [name ...]
import base64
import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import sys
import tempfile
import termios
import time

UP, DOWN, RIGHT, LEFT = '\x1b[A', '\x1b[B', '\x1b[C', '\x1b[D'
ESC, CR, BS, REDO = '\x1b', '\r', '\x7f', '\x12'
OSC = re.compile(rb'\x1b\]7520;([^\x07]*)\x07')

BINARY = os.path.abspath(sys.argv[1])
HOME = tempfile.mkdtemp(prefix='uim-test-')


class Terminal:
    """The register of the terminal. Without `answers`, it is a terminal that
    knows nothing about OSC 7520."""

    def __init__(self, answers, content=None):
        self.answers = answers
        self.content = content
        self.sets = []
        self.gets = 0


def split_keys(text):
    """One piece for each key, so that a lone Esc is not taken for the start
    of a sequence."""
    data = text.encode()
    pieces = []
    i = 0
    while i < len(data):
        j = i + 1
        if data[i] == 0x1b and j < len(data) and data[j] in b'[O':
            j += 1
            while not 0x40 <= data[j] <= 0x7e:
                j += 1
            j += 1
        elif data[i] >= 0xc0:
            j = i + (2 if data[i] < 0xe0 else 3 if data[i] < 0xf0 else 4)
        pieces.append(data[i:j])
        i = j
    return pieces


def run(arg, steps, terminal=None, rows=24, cols=80):
    """Types `steps` (a string of keys, or a list of byte strings written as
    they are, numbers of seconds to wait and ('resize', rows, cols)) and
    returns what uim wrote."""
    terminal = terminal or Terminal(True)
    if isinstance(steps, str):
        steps = split_keys(steps)
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(HOME)
        env = {'HOME': HOME, 'TERM': 'xterm-256color', 'PATH': os.environ['PATH']}
        os.execve(BINARY, [BINARY] + ([arg] if arg else []), env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
    out = bytearray()
    scanned = 0

    def pump(quiet):
        nonlocal scanned
        deadline = time.time() + quiet
        while True:
            left = deadline - time.time()
            if left <= 0 or not select.select([fd], [], [], left)[0]:
                return
            try:
                data = os.read(fd, 65536)
            except OSError:
                return
            if not data:
                return
            out.extend(data)
            deadline = time.time() + quiet
            for m in OSC.finditer(out, scanned):
                scanned = m.end()
                body = m.group(1)
                if body.startswith(b'set;'):
                    terminal.sets.append(body[4:])
                    if terminal.answers:
                        terminal.content = body[4:]
                elif body == b'get':
                    terminal.gets += 1
                    if terminal.answers:
                        os.write(fd, b'\x1b]7520;' + (terminal.content or b'empty') + b'\x07')

    pump(0.3)
    for step in steps:
        if isinstance(step, (int, float)):
            pump(step)
        elif isinstance(step, tuple):
            fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', step[1], step[2], 0, 0))
            pump(0.2)
        else:
            os.write(fd, step)
            pump(0.05)
    exited = False
    for _ in range(40):
        if os.waitpid(pid, os.WNOHANG)[0]:
            exited = True
            break
        pump(0.05)
    if not exited:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
    os.close(fd)
    return bytes(out), exited


def write(name, content):
    path = os.path.join(HOME, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(content.encode() if isinstance(content, str) else content)


def read(name):
    with open(os.path.join(HOME, name), 'rb') as f:
        return f.read()


def forget_position():
    """Makes the next uim start at the first character of its file."""
    positions = os.path.join(HOME, '.local/state/uim/positions')
    if os.path.exists(positions):
        os.remove(positions)


def edit(content, keys, name='a.txt', **kw):
    """The file after typing `keys` in it, starting at its first character."""
    write(name, content)
    forget_position()
    out, exited = run(name, keys, **kw)
    assert exited, 'uim did not quit: %r' % out[-300:]
    return read(name)


def b64(text):
    return base64.b64encode(text.encode())


TESTS = []


def test(f):
    TESTS.append(f)
    return f


def eq(actual, expected):
    if isinstance(expected, str):
        expected = expected.encode()
    assert actual == expected, '\n  got      %r\n  expected %r' % (actual, expected)


@test
def insert():
    eq(edit('one\ntwo\n', 'iX' + ESC + 'aYZ' + ESC + ':wq' + CR), 'XYZone\ntwo\n')
    eq(edit('  a\n', RIGHT * 2 + 'a' + CR + 'b' + CR + ESC + ':wq' + CR), '  a\n  b\n\n')
    eq(edit('a\n', 'i\t\tx' + BS + BS + ESC + ':wq' + CR), '  a\n')
    write('new.txt', '')
    os.remove(os.path.join(HOME, 'new.txt'))
    run('new.txt', 'ihello' + ESC + ':wq' + CR)
    eq(read('new.txt'), 'hello\n')


@test
def lines():
    eq(edit('1\n2\n3\n4\n', 'yyp2ddp:wq' + CR), '1\n3\n1\n2\n4\n')
    eq(edit('1\n2\n3\n', 'dd9ddu:wq' + CR), '2\n3\n')
    eq(edit('1\n2\n3\n', 'dduu' + REDO + ':wq' + CR), '2\n3\n')
    eq(edit('abc\n', 'xxp:wq' + CR), 'cb\n')


@test
def visual():
    eq(edit('abcdef\n', RIGHT + 'v' + RIGHT * 2 + 'd:wq' + CR), 'aef\n')
    eq(edit('abc\ndef\nghi\n', RIGHT + 'v' + DOWN + 'y' + DOWN * 2 + 'p:wq' + CR),
       'abc\ndef\nghbc\ndei\n')
    eq(edit('a\n\nb\n', DOWN + 'vd:wq' + CR), 'a\nb\n')


@test
def search_and_substitute():
    eq(edit('foo bar\nbar foo\n', '/bar' + CR + 'x' + 'n' + 'x:wq' + CR),
       'foo ar\nar foo\n')
    eq(edit('a b a b a\n', '/a' + CR + 'n' + 'N' + 'N' + 'x:wq' + CR), ' b a b a\n')
    eq(edit('a1 b22\nc333\n', ':%s/(\\w)(\\d+)/$2$1[$&]$$/g' + CR + ':wq' + CR),
       '1a[a1]$ 22b[b22]$\n333c[c333]$\n')
    eq(edit('aaa\n', ':s/a/b/' + CR + 'yny:wq' + CR), 'bab\n')
    eq(edit('Aa\n', ':s/a/x/gi' + CR + ':wq' + CR), 'xx\n')
    eq(edit('x y\n', ':s/(?<a>x) (?<b>y)/$<b> $<a>/g' + CR + ':wq' + CR), 'y x\n')
    eq(edit('/usr/bin\n', ':s#/usr#/opt#g' + CR + ':wq' + CR), '/opt/bin\n')
    eq(edit('1\n2\n3\n', ':2,$s/$/!/g' + CR + ':1' + CR + 'u:wq' + CR), '1\n2\n3\n')
    eq(edit('a😀b\n', ':s/\\u{1F600}|./-/g' + CR + ':wq' + CR), '---\n')
    # `#` searches backward for the word under (or after) the cursor, with word boundaries.
    eq(edit('foo foobar\nbar foo\nfoo\n', DOWN + RIGHT * 5 + '#' + 'x' + 'n' + 'x:wq' + CR),
       'oo foobar\nbar foo\noo\n')
    eq(edit('foo bar\nfoo\n', DOWN + '#' + 'N' + 'x:wq' + CR), 'foo bar\noo\n')
    # Cursor on whitespace before a word picks the next word on the line.
    eq(edit('abc\n  abc\n', DOWN + '#' + 'x:wq' + CR), 'bc\n  abc\n')
    write('a.txt', '   \n')
    forget_position()
    out, _ = run('a.txt', '#:q' + CR)
    assert b'E348' in out


@test
def encodings():
    cp932 = 'こんにちは\r\n世界\r\n'.encode('cp932')
    eq(edit(cp932, 'x:wq' + CR), 'んにちは\r\n世界\r\n'.encode('cp932'))
    utf16 = '\ufeffa😀b\n'.encode('utf-16-le')
    eq(edit(utf16, RIGHT + 'x:wq' + CR), '\ufeffab\n'.encode('utf-16-le'))
    eq(edit(b'\xef\xbb\xbfab\rcd\r', 'x:wq' + CR), b'\xef\xbb\xbfb\rcd\r')
    # A character CP932 does not have: the file stays as it was.
    write('a.txt', cp932)
    out, _ = run('a.txt', 'i😀' + ESC + ':w' + CR + ':q!' + CR)
    assert b'E513' in out
    eq(read('a.txt'), cp932)


@test
def cursor_position_is_kept():
    write('a.txt', ''.join('line %d\n' % i for i in range(100)))
    run('a.txt', DOWN * 60 + RIGHT * 3 + ':q' + CR)
    eq(read('.local/state/uim/positions').split(b'\t')[:2], [b'60', b'3'])
    run('a.txt', 'x:wq' + CR)
    eq(read('a.txt').split(b'\n')[60], 'lin 60')


@test
def history_is_shared():
    write('a.txt', 'abc\n')
    run('a.txt', '/b' + CR + ':%s/a/x/g' + CR + ':w' + CR + ':q!' + CR)
    eq(read('.local/state/uim/history'), '/b\n:%s/a/x/g\n')
    eq(edit('abc\n', ':' + UP + CR + ':wq' + CR), 'xbc\n')
    # `/` history with Up/Down (including `#` search entries).
    # After searching `/beta` then `/gamma`, `/` + UP + UP picks `/beta` (and moves it to newest).
    eq(edit('alpha beta gamma\n', '/beta' + CR + '/gamma' + CR + '/' + UP + UP + CR + 'x:wq' + CR),
       'alpha eta gamma\n')
    # Now history ends with `/gamma`, `/beta`: UP -> `/beta`, UP -> `/gamma`, DOWN -> `/beta`.
    eq(edit('alpha beta gamma\n', '/' + UP + UP + CR + 'x:wq' + CR),
       'alpha beta amma\n')
    eq(edit('alpha beta gamma\n', '/' + UP + UP + DOWN + CR + 'x:wq' + CR),
       'alpha beta amma\n')
    eq(edit('foo bar\nfoo\n', DOWN + '#' + '/' + UP + CR + 'x:wq' + CR),
       'foo bar\noo\n')
    # Cross-file search: `n` and `N` in a newly opened file use the last `/` history entry.
    edit('first target\n', '/target' + CR + ':q' + CR, name='first.txt')
    eq(edit('xx target yy target\n', 'nx:wq' + CR, name='second.txt'),
       'xx arget yy target\n')
    eq(edit('xx target yy target\n', 'Nx:wq' + CR, name='third.txt'),
       'xx target yy arget\n')


@test
def register_in_the_terminal():
    """In fm-ee2e: every yank is sent to the terminal, and `p` pastes what
    the terminal holds, whichever uim put it there."""
    terminal = Terminal(True)
    edit('one\ntwo\n', '2yy:q' + CR, terminal=terminal)
    eq(terminal.sets, [b'line;' + b64('one\ntwo\n')])
    eq(edit('x\n', 'p:wq' + CR, terminal=terminal), 'x\none\ntwo\n')

    edit('日本語 text\n', 'v' + RIGHT * 3 + 'y:q' + CR, terminal=terminal)
    eq(terminal.sets[-1], b'char;' + b64('日本語 '))
    eq(edit('ab\n', 'p:wq' + CR, terminal=terminal), 'a日本語 b\n')

    edit('a\nb\n', 'v' + DOWN + 'd:q!' + CR, terminal=terminal)
    eq(terminal.sets[-1], b'char;' + b64('a\nb'))
    edit('q\n', 'x:q!' + CR, terminal=terminal)
    eq(terminal.sets[-1], b'char;' + b64('q'))
    edit('q\n\n', 'dd:q!' + CR, terminal=terminal)
    eq(terminal.sets[-1], b'line;' + b64('q\n'))

    # The file is not used once the terminal answered.
    assert not os.path.exists(os.path.join(HOME, '.local/state/uim/register'))


@test
def register_reply_forms():
    # Another program's yank, ended by ST and in several pieces.
    reply = b'\x1b]7520;line;' + b64('from\nelsewhere\n') + b'\x1b\\'
    silent = Terminal(False)
    write('a.txt', 'x\n')
    run('a.txt', [b'p', reply[:9], reply[9:20], reply[20:], b':wq\r'], terminal=silent)
    eq(read('a.txt'), 'x\nfrom\nelsewhere\n')
    # Nothing in the terminal yet: this uim's own yank is pasted.
    eq(edit('own\n', 'yyp:wq' + CR, terminal=Terminal(True)), 'own\nown\n')
    empty = Terminal(True)
    write('a.txt', 'x\n')
    out, _ = run('a.txt', 'p:q' + CR, terminal=empty)
    assert b'E353' in out
    # A reply that is not a register is ignored.
    eq(edit('own\n', 'yyp:wq' + CR, terminal=Terminal(True, b'word;' + b64('no'))),
       'own\nown\n')
    eq(edit('own\n', 'yyp:wq' + CR, terminal=Terminal(True, b'line;!!!')), 'own\nown\n')


@test
def keys_wait_for_the_register():
    """Keys typed before the terminal answers are handled after the paste."""
    terminal = Terminal(True, b'line;' + b64('pasted\n'))
    write('a.txt', 'x\n')
    run('a.txt', [b'p:wq\r'], terminal=terminal)
    eq(read('a.txt'), 'x\npasted\n')
    write('a.txt', 'x\n')
    run('a.txt', [b'pp', b'ppiz\x1b:wq\r'], terminal=terminal)
    eq(read('a.txt'), 'x\npasted\npasted\npasted\nzpasted\n')


@test
def register_in_the_file():
    """Outside fm-ee2e: after two seconds without an answer, the yanks go
    through ~/.local/state/uim/register, which ciphr-sshc shares too."""
    path = os.path.join(HOME, '.local/state/uim/register')
    silent = Terminal(False)
    edit('one\ntwo\n', 'yy:q' + CR, terminal=silent)
    eq(read('.local/state/uim/register'), b'line;' + b64('one\n'))
    assert os.stat(path).st_mode & 0o777 == 0o600
    # Until it is known that nothing answers, both are used.
    eq(silent.sets, [b'line;' + b64('one\n')])

    silent = Terminal(False)
    write('a.txt', 'x\n')
    out, _ = run('a.txt', [2.3, b'p', b'v', b'y', b':', b'w', b'q', b'\r'], terminal=silent)
    eq(read('a.txt'), 'x\none\n')
    eq(read('.local/state/uim/register'), b'char;' + b64('o'))
    # Once nothing answered, the terminal is not asked or told again.
    eq((silent.gets, silent.sets), (1, []))

    # `p` before that waits for the answer, then takes the file.
    write('a.txt', 'x\n')
    start = time.time()
    run('a.txt', [b'p:wq\r', 2.5], terminal=Terminal(False))
    assert time.time() - start > 1.5
    eq(read('a.txt'), 'xo\n')

    # What another program (ciphr-sshc) wrote there.
    write('.local/state/uim/register', b'line;' + b64('remote\n'))
    eq(edit('x\n', [2.3, b'p', b':wq\r'], terminal=Terminal(False)), 'x\nremote\n')
    # A file that is not a register leaves this uim's own yank.
    write('.local/state/uim/register', b'garbage')
    out, _ = run('a.txt', [2.3, b'p', b':q\r'], terminal=Terminal(False))
    assert b'E353' in out
    os.remove(path)


@test
def only_changed_rows_are_sent():
    write('a.txt', ''.join('line %d of the file\n' % i for i in range(30)))
    quit = ':q!' + CR
    base, _ = run('a.txt', quit)
    moved, _ = run('a.txt', DOWN * 5 + quit)
    # Untouched rows are not sent again while moving the cursor.
    assert moved.count(b'line 10 of') == 1
    assert len(moved) - len(base) < 5 * 160, len(moved) - len(base)
    forget_position()
    typed, _ = run('a.txt', DOWN * 5 + 'ix' + ESC + quit)
    assert b'xline 5 of' in typed
    assert typed.count(b'line 10 of') == 1 and typed.count(b'line 6 of') == 1
    # After the terminal was resized, everything is sent again.
    forget_position()
    out, _ = run('a.txt', [b'x', ('resize', 20, 60), b':q!\r'])
    assert out.count(b'line 7 of') == 2, out.count(b'line 7 of')


SAMPLES = {
    'c': 'int main(void) { return 0; } // c\n',
    'cc': 'class A { int f() const { return 1; } };\n',
    'cr': 'def f(x : Int32)\n  "a"\nend\n',
    'css': 'a { color: #fff; }\n',
    'dart': "void main() { print('a'); }\n",
    'ex': 'defmodule A do\n  def f, do: "a"\nend\n',
    'erl': '-module(a).\nf(X) -> "a". % c\n',
    'groovy': 'def f(x) { return "a" }\n',
    'hcl': 'a "b" {\n  c = 1\n}\n',
    'html': '<p class="a">x</p>\n',
    'ini': '[a]\nb=c\n',
    'java': 'class A { int f() { return 1; } }\n',
    'js': 'function f(x) { return "a"; }\n',
    'json': '{"a": [1, true, null]}\n',
    'json5': "{a: 'x'}\n",
    'kt': 'fun f(): String = "a"\n',
    'mk': 'all: a\n\techo $(X)\n',
    'conf': 'server {\n  listen 80;\n}\n',
    'properties': 'a=b\n# c\n',
    'rb': 'def f(a)\n  puts "x"\nend\n',
    'sh': 'for f in *; do echo "$f"; done\n',
    'swift': 'func f() -> String { return "a" }\n',
    'tf': 'resource "a" "b" {\n  c = "d"\n}\n',
    'toml': '[a]\nb = "c"\n',
    'ts': 'const f = (a: string): number => 1;\n',
    'tsx': 'const x = <div className="a">{1}</div>;\n',
    'xml': '<a b="c"><!-- d --></a>\n',
    'yaml': 'a: "b"\n',
}


@test
def every_language_is_highlighted():
    for extension, sample in SAMPLES.items():
        name = 'sample.' + extension
        write(name, sample)
        out, _ = run(name, ':q' + CR)
        assert b'\x1b[38;2;' in out, 'no colors for .' + extension
    for name in ['Dockerfile', '.ssh/config']:
        write(name, 'FROM a\nHost b\n')
        out, _ = run(name, ':q' + CR)
        assert b'\x1b[38;2;' in out, 'no colors for ' + name
    write('plain.txt', 'int main(void) { return 0; }\n')
    out, _ = run('plain.txt', ':q' + CR)
    # Only the cursor character gets the default black cursor foreground.
    assert b'\x1b[38;2;0;0;0mi\x1b[0mnt main' in out
    assert b'\x1b[38;2;' not in out.replace(b'\x1b[38;2;0;0;0m', b'')


@test
def colors_file():
    write('.config/uim/color.json5',
          "// mine\n{\n  keyword: '1;31', /* bold red */\n  \"comment\": \"#010203\",\n}\n")
    write('sample.c', 'return 0; // c\n')
    out, _ = run('sample.c', ':q' + CR)
    assert b'\x1b[1;31;38;2;0;0;0mr\x1b[0m\x1b[1;31meturn' in out and b'\x1b[38;2;1;2;3m// c' in out
    write('.config/uim/color.json5', '{"cursor.foreground": ""}')
    out, _ = run('sample.c', ':q' + CR)
    assert b'\x1b[38;2;0;0;0m' not in out
    write('.config/uim/color.json5', '{"keyword": "#12"}')
    out, _ = run('sample.c', ':q' + CR)
    assert b'is not a #rrggbb color' in out
    os.remove(os.path.join(HOME, '.config/uim/color.json5'))


@test
def readonly_and_directory():
    write('ro.txt', 'hello\n')
    path = os.path.join(HOME, 'ro.txt')
    os.chmod(path, 0o444)
    try:
        out, exited = run('ro.txt', 'x:w' + CR + ':q!' + CR)
        assert exited and b'E45' in out
        eq(read('ro.txt'), 'hello\n')

        out, exited = run('ro.txt', 'x:w!' + CR + ':q' + CR)
        assert exited
        eq(read('ro.txt'), 'ello\n')
        assert os.stat(path).st_mode & 0o777 == 0o444
        assert not [f for f in os.listdir(HOME) if '.uim-tmp' in f]
    finally:
        if os.path.exists(path):
            os.chmod(path, 0o644)

    subdir = os.path.join(HOME, 'adir')
    os.makedirs(subdir, exist_ok=True)
    out, exited = run('adir', '')
    assert exited and b'Is a directory' in out


def main():
    names = sys.argv[2:]
    failed = 0
    try:
        for f in TESTS:
            if names and f.__name__ not in names:
                continue
            for name in ['.local', '.config']:
                shutil.rmtree(os.path.join(HOME, name), ignore_errors=True)
            try:
                f()
                print('ok    ' + f.__name__)
            except AssertionError as e:
                failed += 1
                print('FAIL  %s: %s' % (f.__name__, e))
    finally:
        shutil.rmtree(HOME, ignore_errors=True)
    sys.exit(1 if failed else 0)


main()
