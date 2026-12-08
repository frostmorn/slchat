#!/usr/bin/env python3
"""End-to-end test of /script (background jobs, /script list, /script kill) against the real
./slchat binary, using the fake grid from fake_grid_test.py.

  python3 fake_grid_scripts_test.py [-q]"""
import os, re, shutil, subprocess, sys, tempfile, threading, time
import fake_grid_test as fg

SCRIPTS = {
    # talks back through the input pipe; its own stdout/stderr must not show up anywhere
    'noisy': '#!/bin/sh\necho NOISE-STDOUT-MARKER\necho NOISE-STDERR-MARKER >&2\n'
             'echo "hello from script $1" > "$SL_PIPE_IN"\n',
    'sleeper': '#!/bin/sh\nexec sleep 60\n',
}


PIPE_OUT = '/tmp/slpipeout_Tester_Resident'     # every line the client says, verbatim


def said():
    try:
        with open(PIPE_OUT) as f:
            return f.read()
    except OSError:
        return ''


def alive(pid):
    try:
        with open('/proc/%d/stat' % pid) as f:
            return f.read().rsplit(')', 1)[1].split()[0] != 'Z'
    except OSError:
        return False


def main():
    home = tempfile.mkdtemp(prefix='slchat_e2e_home_')
    sdir = os.path.join(home, '.slchat', 'scripts')
    os.makedirs(sdir)
    for name, body in SCRIPTS.items():
        path = os.path.join(sdir, name)
        with open(path, 'w') as f:
            f.write(body)
        os.chmod(path, 0o755)

    g = fg.Grid(); A = fg.Sim('A', g); B = fg.Sim('B', g); A.start(); B.start()
    env = dict(os.environ, SL_PASSWORD='secret', HOME=home)
    p = subprocess.Popen([os.environ.get('SLCHAT', './slchat'), 'Tester Resident', '--login-uri',
                          'http://127.0.0.1:%d/login' % g.hport],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         env=env, text=True, bufsize=1)
    out = []
    ansi_re = re.compile(r'\x1b(?:[@-Z\\-_]|\[[0-?]*[ -/]*[@-~])')
    threading.Thread(target=lambda: [out.append(ansi_re.sub('', l.rstrip('\n'))) for l in p.stdout], daemon=True).start()
    fails = []

    def text():
        return '\n'.join(out)

    def wait(pattern, t=10, n=1):
        end = time.time() + t
        while time.time() < end:
            if len(re.findall(pattern, text())) >= n:
                return True
            time.sleep(0.05)
        fails.append('timeout waiting for: %r' % pattern)
        return False

    def cmd(s):
        p.stdin.write(s + '\n'); p.stdin.flush()

    def check(c, what):
        if not c:
            fails.append('check failed: ' + what)

    wait(r'logged in as Tester Resident')
    wait(r'in world at', 15)

    # a script that talks back through $SL_PIPE_IN; the client reports it finishing
    cmd('/script noisy x')
    wait(r'\* started noisy \[pid \d+\]')
    wait(r'\[chat\] Tester Resident: hello from script x')
    wait(r'script noisy \[\d+\] exited \(0\)')
    check('NOISE-' not in text(), "a script's stdout/stderr must not be displayed")

    # a long-running one: listed as <launch time> <pid> <name> <args>; the finished one is not
    cmd('/script sleeper one two')
    wait(r'\* started sleeper \[pid \d+\]')
    pid = int(re.findall(r'started sleeper \[pid (\d+)\]', text())[-1])
    cmd('/script list')
    wait(r'\* running scripts \(1\):')
    time.sleep(0.2)
    check(re.search(r'^  \d\d:\d\d:\d\d  %d +sleeper one two$' % pid, said(), re.M) is not None,
          'list line is "<time> <pid> <name> <args>"')
    check(re.search(r'^  \d\d:\d\d:\d\d  \d+ +noisy', said(), re.M) is None, 'finished script is not listed')

    # kill it; it disappears from the list
    cmd('/script kill 1')
    wait(r'no running script with pid 1 ')
    check(alive(pid), 'killing a pid that is not one of ours did nothing to ours')
    cmd('/script kill %d' % pid)
    wait(r'sent SIGTERM to sleeper \[%d\]' % pid)
    wait(r'script sleeper \[%d\] killed by signal 15' % pid)
    check(not alive(pid), 'script is dead after /script kill')
    cmd('/script list')
    wait(r'\* no scripts running')

    # quitting the client stops what is still running
    cmd('/script sleeper again')
    wait(r'\* started sleeper \[pid \d+\]', n=2)
    pid2 = int(re.findall(r'started sleeper \[pid (\d+)\]', text())[-1])
    check(alive(pid2), 'second script is running before /quit')
    cmd('/quit'); wait(r'logging out')
    try:
        rc = p.wait(timeout=8)
    except subprocess.TimeoutExpired:
        p.kill(); rc = -1; fails.append('client did not exit after logout')
    check(rc == 0, 'exit code 0 (got %s)' % rc)
    gone = False
    for _ in range(100):
        if not alive(pid2):
            gone = True; break
        time.sleep(0.05)
    check(gone, 'running script is stopped when the client exits')
    if not gone:
        os.system('kill -9 %d 2>/dev/null' % pid2)

    A.stop = B.stop = True
    shutil.rmtree(home, ignore_errors=True)
    if '-q' not in sys.argv:
        print('\n'.join('  | ' + l for l in out))
    print('FAILED:\n  ' + '\n  '.join(fails) if fails else 'SCRIPTS END-TO-END OK')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
