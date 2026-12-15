#!/usr/bin/env python3
"""End-to-end check of the companion channels: the real slchat (built with IPC=1) against a minimal
fake grid on localhost.  `make ipc-test` builds and runs it.

It covers what this script's fake grid can show, not what a real grid does."""
import glob, hashlib, http.server, json, os, pty, re, shutil, signal, socket, stat, struct
import subprocess, sys, tempfile, threading, time, uuid

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SLCHAT = os.path.abspath(os.environ.get('SLCHAT', os.path.join(ROOT, 'slchat')))
AGENT, SESSION, FRIEND, INV_ROOT, INV_OBJECTS = (uuid.uuid4() for _ in range(5))
PASSWORD = 'hunter2'

MSG = {}
for name, freq, num in re.findall(r'MSG_(\w+)\s*=\s*MK_(\w+)\((\w+)\)',
                                  open(os.path.join(ROOT, 'src/proto/message_template.h')).read()):
    n = int(num, 0)
    MSG[name] = {'HIGH': bytes([n & 255]), 'MED': bytes([255, n & 255]),
                 'LOW': b'\xff\xff' + struct.pack('>H', n & 0xffff),
                 'FIXED': b'\xff\xff\xff' + bytes([n & 255])}[freq]


def s1(t):
    b = t.encode() + b'\0'
    return bytes([len(b)]) + b


def s2(t):
    b = t.encode() + b'\0'
    return struct.pack('<H', len(b)) + b


def vec(x, y, z):
    return struct.pack('<fff', x, y, z)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass                                            # a client that quit during a long poll


class Sim(threading.Thread):
    """One region over UDP.  Acknowledges with standalone PacketAck messages."""
    def __init__(self):
        super().__init__(daemon=True)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.port = self.sock.getsockname()[1]
        self.peer, self.seq, self.seen = None, 0, set()
        self.chat, self.ims, self.resent, self.tp_done = [], [], 0, []
        self.parcel_flags = (1 << 29) | (1 << 30)          # voice allowed, estate channel

    def send(self, name, body):
        self.seq += 1
        self.sock.sendto(b'\0' + struct.pack('>I', self.seq) + b'\0' + MSG[name] + body, self.peer)

    def im(self, text, name='Friend Person', dialog=0):
        self.send('ImprovedInstantMessage',
                  FRIEND.bytes + bytes(16) + b'\0' + AGENT.bytes + bytes(4) + bytes(16) + vec(0, 0, 0) +
                  b'\0' + bytes([dialog]) + bytes(16) + bytes(4) + s1(name) + s2(text))

    def parcel(self, seq):
        """ParcelProperties for parcel 7 (UDP form)."""
        self.send('ParcelProperties', struct.pack('<iiBiiii', 0, seq, 0, 0, 0, 0, 7) + bytes(16 + 1 + 4 * 4 + 24) +
                  struct.pack('<H', 0) + bytes(4 + 1 + 8 * 4 + 4 + 4) + struct.pack('<Ii', self.parcel_flags, 0) +
                  s1('Test Parcel') + s1('') + s1('') + s1(''))

    def run(self):
        while True:
            data, addr = self.sock.recvfrom(4096)
            self.peer = addr
            flags, seq = data[0], struct.unpack('>I', data[1:5])[0]
            if flags & 0x20:
                self.resent += 1
            if flags & 0x40:
                self.send('PacketAck', b'\x01' + struct.pack('<I', seq))
            if (addr, seq) in self.seen:
                continue
            self.seen.add((addr, seq))
            body = data[6 + data[5]:]
            for name, number in MSG.items():
                if body.startswith(number):
                    self.handle(name, body[len(number):])
                    break

    def handle(self, name, b):
        if name == 'CompleteAgentMovement':
            self.send('RegionHandshake', bytes(5) + s1('Test Region'))
            self.send('AgentMovementComplete', AGENT.bytes + SESSION.bytes + vec(128, 128, 30) +
                      vec(1, 0, 0) + struct.pack('<QI', (256000 << 32) | 256000, 0))
            self.send('CoarseLocationUpdate', b'\x02' + bytes([128, 128, 7, 130, 130, 7]) +
                      struct.pack('<hh', 0, -1) + b'\x02' + AGENT.bytes + FRIEND.bytes)
        elif name == 'ParcelPropertiesRequest':
            self.parcel(struct.unpack('<i', b[32:36])[0])
        elif name == 'ChatFromViewer':
            n = struct.unpack('<H', b[32:34])[0]
            text = b[34:34 + n - 1].decode()
            self.chat.append((time.monotonic(), text))
            self.send('ChatFromSimulator', s1('Me') + AGENT.bytes + AGENT.bytes + b'\x01\x01\x01' +
                      vec(1, 2, 3) + s2(text))
        elif name == 'ImprovedInstantMessage':
            self.ims.append((b[32 + 1 + 16 + 4 + 16 + 12 + 1], b))       # dialog
        elif name == 'MapNameRequest':
            self.send('MapBlockReply', AGENT.bytes + bytes(4) + b'\x01' + struct.pack('<HH', 1000, 1000) +
                      s1('Test Region') + bytes(1 + 4 + 1 + 1 + 16))
        elif name == 'TeleportLocationRequest':
            def arrive():
                self.tp_done.append(time.monotonic())
                self.send('TeleportLocal', AGENT.bytes + bytes(4) + vec(10, 20, 30) + vec(1, 0, 0) + bytes(4))
            threading.Timer(1.2, arrive).start()
        elif name == 'LogoutRequest':
            self.send('LogoutReply', AGENT.bytes + SESSION.bytes + bytes(16))

    def said(self, text):
        return [t for t, s in self.chat if s == text]


class Web(http.server.BaseHTTPRequestHandler):
    sim = None
    voice_bodies = []

    def log_message(self, *a):
        pass

    def reply(self, text, status=200):
        data = text.encode()
        self.send_response(status)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', 0))).decode()
        base = 'http://127.0.0.1:%d' % self.server.server_address[1]
        if self.path == '/login':
            first = re.search(r'<name>first</name><value><string>(.*?)</string>', body).group(1)
            last = re.search(r'<name>last</name><value><string>(.*?)</string>', body).group(1)

            def m(k, v, t='string'):
                return '<member><name>%s</name><value><%s>%s</%s></value></member>' % (k, t, v, t)
            self.reply('<?xml version="1.0"?><methodResponse><params><param><value><struct>' +
                       m('login', 'true') + m('first_name', first) + m('last_name', last) +
                       m('agent_id', AGENT) + m('session_id', SESSION) + m('circuit_code', 5, 'int') +
                       m('sim_ip', '127.0.0.1') + m('sim_port', self.sim.port, 'int') +
                       m('mfa_hash', 'SECRETHASH') + m('seed_capability', base + '/seed') +
                       m('region_x', 256000, 'int') + m('region_y', 256000, 'int') +
                       '<member><name>inventory-root</name><value><array><data><value><struct>' +
                       m('folder_id', INV_ROOT) + '</struct></value></data></array></value></member>' +
                       '</struct></value></param></params></methodResponse>')
        elif self.path == '/seed':
            caps = {'EventQueueGet': '/eq', 'ProvisionVoiceAccountRequest': '/voice',
                    'ParcelVoiceInfoRequest': '/voice', 'VoiceSignalingRequest': '/voice',
                    'FetchInventoryDescendents2': '/inv'}
            self.reply('<llsd><map>' + ''.join('<key>%s</key><string>%s%s</string>' % (k, base, v)
                                               for k, v in caps.items()) + '</map></llsd>')
        elif self.path == '/eq':
            time.sleep(1)
            self.reply('', 502)
        elif self.path == '/voice':
            self.voice_bodies.append(body)
            self.reply('<llsd><map><key>viewer_session</key><uuid>%s</uuid><key>n</key>'
                       '<integer>3</integer></map></llsd>' % INV_OBJECTS)
        elif self.path == '/inv':
            out = ''
            for fid in re.findall(r'<key>folder_id</key><uuid>(.*?)</uuid>', body):
                cats = ''
                if fid == str(INV_ROOT):
                    cats = ('<map><key>category_id</key><uuid>%s</uuid><key>name</key><string>Objects'
                            '</string></map>' % INV_OBJECTS)
                out += ('<map><key>folder_id</key><uuid>%s</uuid><key>categories</key><array>%s</array>'
                        '<key>items</key><array></array></map>' % (fid, cats))
            self.reply('<llsd><map><key>folders</key><array>%s</array></map></llsd>' % out)
        else:
            self.reply('', 404)


def wait(cond, what, timeout=8.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        v = cond()
        if v:
            return v
        time.sleep(0.02)
    raise AssertionError('timed out waiting for ' + what)


def read(path):
    try:
        with open(path, errors='replace') as f:
            return f.read()
    except OSError:
        return ''


def write(path, text):
    with open(path, 'a') as f:
        f.write(text)


BOT = r'''#!/usr/bin/env bash
d="$HOME/out/$1"
mkdir -p "$d"
ls -l /proc/self/fd > "$d/fds"
echo $$ > "$d/pid"
cat "$SL_PIPE_OUT" >> "$d/out" &
trap 'echo term > "$d/term"; exit 0' TERM
env | grep '^SL_' > "$d/env.tmp"
mv "$d/env.tmp" "$d/env"
while :; do sleep 0.1; done
'''
ONESHOT = r'''#!/usr/bin/env bash
mkdir -p "$HOME/out/one"
env | grep '^SL_' > "$HOME/out/one/env"
printf 'last words\n/where\nno newline' > "$SL_PIPE_IN"
'''
SOCKSHOT = r'''#!/usr/bin/env python3
import os, socket
s = socket.socket(socket.AF_UNIX)
s.connect(os.environ['SL_SOCKET'])
s.sendall(b'{"type":"command","text":"from a one-shot socket"}\n')
'''


class Companion:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)
        self.s.settimeout(0.02)
        self.buf, self.frames, self.eof = b'', [], False

    def pump(self):
        try:
            data = self.s.recv(65536)
            self.eof = self.eof or not data
            self.buf += data
        except socket.timeout:
            pass
        while b'\n' in self.buf:
            line, self.buf = self.buf.split(b'\n', 1)
            self.frames.append(json.loads(line))

    def send(self, obj):
        self.s.sendall((obj if isinstance(obj, str) else json.dumps(obj)).encode() + b'\n')

    def wait(self, what, **match):
        def find():
            self.pump()
            for f in self.frames:
                if all(f.get(k) == v for k, v in match.items()):
                    return f
        return wait(find, what)


class Client:
    def __init__(self, home, last, url, *args):
        self.home = home
        self.log_path = '/tmp/slpipeout_Ipc_' + last
        self.in_path = '/tmp/slpipein_Ipc_' + last
        for p in (self.log_path, self.in_path):         # or we would see the previous run's
            if os.path.exists(p):
                os.unlink(p)
        master, slave = pty.openpty()
        env = dict(os.environ, HOME=home, TERM='xterm', SL_PASSWORD=PASSWORD)
        self.p = subprocess.Popen([SLCHAT, 'Ipc ' + last, '--login-uri', url] + list(args),
                                  stdin=slave, stdout=slave, stderr=slave, env=env, start_new_session=True)
        os.close(slave)
        self.screen = bytearray()

        def drain():
            try:
                while True:
                    chunk = os.read(master, 65536)
                    if not chunk:
                        break
                    self.screen.extend(chunk)
            except OSError:
                pass
        threading.Thread(target=drain, daemon=True).start()

    def log(self):
        return read(self.log_path)

    def type(self, line):
        write(self.in_path, line + '\n')

    def env_of(self, who):
        path = os.path.join(self.home, 'out', who, 'env')
        wait(lambda: os.path.exists(path), 'environment of ' + who)
        return dict(l.split('=', 1) for l in read(path).splitlines())

    def out_of(self, who):
        return read(os.path.join(self.home, 'out', who, 'out'))


def paths(env):
    return [env[k] for k in ('SL_PIPE_IN', 'SL_PIPE_OUT', 'SL_SOCKET')]


def all_gone(ps):
    return not any(os.path.exists(p) for p in ps)


def ok(text):
    print('ok  ', text)


def main():
    home = tempfile.mkdtemp(prefix='slchat-ipc-')
    sim = Sim()
    sim.start()
    Web.sim = sim
    web = Server(('127.0.0.1', 0), Web)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    url = 'http://127.0.0.1:%d/login' % web.server_address[1]

    os.makedirs(home + '/.slchat/scripts')
    write(home + '/.slchat/onload', '/alias hi hello from alias\n# a comment\n/hi\nonload line\n')
    for name, text in (('bot', BOT), ('oneshot', ONESHOT), ('sockshot', SOCKSHOT)):
        write(home + '/.slchat/scripts/' + name, text)
        os.chmod(home + '/.slchat/scripts/' + name, 0o755)

    last = 'T%d' % os.getpid()
    clients = []
    try:
        c = Client(home, last, url)
        clients.append(c)
        general = wait(lambda: re.search(r'\* ipc socket: (\S+)', c.log()), 'the general socket').group(1)
        gp = re.search(r'\* ipc pipes: (\S+) (\S+)', c.log()).groups()
        assert re.fullmatch(r'/tmp/slsocket_Ipc_%s_[0-9a-f]{12}' % last, general), general
        assert stat.S_ISSOCK(os.stat(general).st_mode) and all(stat.S_ISFIFO(os.stat(p).st_mode) for p in gp)
        assert all(stat.S_IMODE(os.stat(p).st_mode) == 0o600 for p in (general,) + gp + (c.in_path, c.log_path))
        ok('general channel: socket and FIFOs, all 0600')

        wait(lambda: sim.said('onload line'), 'onload')
        assert sim.said('hello from alias')
        assert stat.S_IMODE(os.stat(home + '/.slchat').st_mode) == 0o700
        assert stat.S_IMODE(os.stat(home + '/.slchat/slchat_aliases.txt').st_mode) == 0o600
        ok('onload and /alias; data directory 0700, files 0600')

        c.type('/script bot a\n/script bot b')
        a, b = c.env_of('a'), c.env_of('b')
        assert not set(paths(a)) & set(paths(b)), 'shared paths'
        assert re.fullmatch(r'/tmp/slpipein_bot_Ipc_%s_[0-9a-f]{12}' % last, a['SL_PIPE_IN'])
        assert a['SL_AVATAR_NAME'] == 'Ipc ' + last and a['SL_AGENT_ID'] == str(AGENT)
        assert a['SL_SESSION_ID'] == str(SESSION) and a['SL_CAPABILITIES_URI'].endswith('/seed')
        assert 'SL_PASSWORD' not in a
        for who in ('a', 'b'):
            fds = read(os.path.join(home, 'out', who, 'fds'))
            assert 'socket:' not in fds and '/tmp/slpipe' not in fds, fds
        ok('two launches of one script: separate pipes and sockets, no inherited descriptors')

        write(a['SL_PIPE_IN'], 'from A\n')
        write(b['SL_PIPE_IN'], 'from B\n')
        wait(lambda: sim.said('from A') and sim.said('from B'), 'chat from both')
        write(a['SL_PIPE_IN'], 'first half, ')
        write(b['SL_PIPE_IN'], 'whole line of B\n')
        write(a['SL_PIPE_IN'], 'second half\n')
        wait(lambda: sim.said('first half, second half') and sim.said('whole line of B'), 'split line')
        ok('input pipes do not mix')

        write(a['SL_PIPE_IN'], '/where\n')
        wait(lambda: '* Test Region <' in c.out_of('a'), "A's /where")
        time.sleep(0.3)
        assert '* Test Region <' not in c.out_of('b') and '* Test Region <' in c.log()
        sim.im('psst')
        wait(lambda: all('[IM] Friend Person: psst' in c.out_of(w) for w in 'ab'), 'the IM on both')
        ok('command output goes to its issuer, events to everybody')

        time.sleep(0.5)                                 # the inventory crawl
        write(a['SL_PIPE_IN'], '/cd Objects\n')
        wait(lambda: '* current inventory path: /Objects' in c.out_of('a'), "A's /cd")
        write(b['SL_PIPE_IN'], '/ls\n')
        wait(lambda: '* contents of /:' in c.out_of('b'), "B's /ls of the root")
        write(a['SL_PIPE_IN'], '/ls\n')
        wait(lambda: '* contents of /Objects:' in c.out_of('a'), "A's /ls")
        ok('each channel has its own inventory folder')

        ca = Companion(a['SL_SOCKET'])
        hello = ca.wait('hello', type='hello')
        assert hello['protocol'] == 1 and hello['channel'] == 'bot'
        state = ca.wait('state', type='state')
        assert state['region'] == 'Test Region' and 'ProvisionVoiceAccountRequest' in state['capabilities']
        assert state['origin'] == [256000, 256000]
        parcel = wait(lambda: next((f['parcel'] for f in ca.frames if f['type'] == 'state' and 'parcel' in f), None),
                      'parcel in state')
        assert parcel == {'local_id': 7, 'voice': True, 'estate_voice': True}, parcel
        assert [x['id'] for x in ca.wait('avatars', type='avatars')['avatars']] == [str(FRIEND)]
        ca.send({'type': 'command', 'text': '/where', 'id': 'w1'})
        ca.wait('done', type='done', id='w1')
        assert any(f['type'] == 'output' and f['text'].startswith('* Test Region <') for f in ca.frames)
        sim.im('caf\u00e9 "quoted" \\ back')
        ca.wait('im event', type='im', kind='message', text='caf\u00e9 "quoted" \\ back', from_id=str(FRIEND))
        ok('socket: hello, state, avatars, command/output/done, events')

        sdp = 'v=0\r\no=- <&> 1\r\n'
        ca.send({'type': 'cap', 'id': 7, 'cap': 'ProvisionVoiceAccountRequest',
                 'body': {'voice_server_type': 'webrtc', 'jsep': {'type': 'offer', 'sdp': sdp}, 'parcel_local_id': -1}})
        r = ca.wait('cap result', type='cap_result', id=7)
        assert r['status'] == 200 and r['body'] == {'viewer_session': str(INV_OBJECTS), 'n': 3}, r
        sent = Web.voice_bodies[-1]
        assert '<key>parcel_local_id</key><integer>-1</integer>' in sent and '&lt;&amp;&gt;' in sent, sent
        ca.send({'type': 'cap', 'id': 8, 'cap': 'EventQueueGet'})
        assert 'error' in ca.wait('refusal', type='cap_result', id=8)
        ca.send('this is not json')
        ca.wait('error frame', type='error', error='not a JSON object')
        ca.send('[' * 2000)
        ca.send({'type': 'nonsense', 'id': 9})
        ca.wait('unknown type', type='error', id=9)
        ok('socket: voice capability proxy; other capabilities and bad frames refused')

        ca.send({'type': 'status', 'state': 'ready', 'text': 'voice\x1b[2J\nup'})
        ca.send({'type': 'peers', 'peers': [{'id': str(FRIEND), 'name': 'Friend Person', 'state': 'talking'}]})
        wait(lambda: '1 peer(s)' in c.out_of('a'), 'peer notice')
        assert 'ready: voice?[2J up' in c.log() and 'peer(s)' not in c.out_of('b')
        c.type('/ipc')
        wait(lambda: 'peer Friend Person talking' in c.log(), '/ipc listing')
        pid_a = read(home + '/out/a/pid').strip()
        c.type('/ipc send %s mute on' % pid_a)
        ca.wait('control command', type='command', text='mute on')
        ok('status and peers from a companion; /ipc and /ipc send')

        write(a['SL_PIPE_IN'], '/tp Test Region 10 20 30\nafter the teleport\n')
        t = wait(lambda: sim.said('after the teleport'), 'chat held for the teleport', 10)
        assert sim.tp_done and t[0] >= sim.tp_done[0], 'sent during the teleport'
        ok('teleport holds queued input back')

        c.type('/tprequest %s' % FRIEND)
        wait(lambda: any(d == 26 for d, _ in sim.ims), 'teleport request dialog')
        sim.im('come get me', dialog=26)
        wait(lambda: '[teleport request] Friend Person: come get me' in c.log(), 'incoming request')
        ok('/tprequest uses the teleport request dialog')

        c.type('/script oneshot')
        one = c.env_of('one')
        wait(lambda: sim.said('last words') and sim.said('no newline'), "a finished script's last words")
        wait(lambda: all_gone(paths(one)), 'its channel to be removed')
        c.type('/script sockshot')
        wait(lambda: sim.said('from a one-shot socket'), 'socket data of a finished script')
        ok('what a script sends just before exiting is run, then its channel is removed')

        c.type('/script kill %s' % pid_a)
        wait(lambda: all_gone(paths(a)), "A's channel to be removed")
        assert all(os.path.exists(p) for p in paths(b))
        write(b['SL_PIPE_IN'], 'B is still here\n')
        wait(lambda: sim.said('B is still here'), 'B after A ended')
        ok('ending one script leaves the other alone')

        assert sim.resent == 0, '%d retransmissions despite PacketAck' % sim.resent
        ok('standalone PacketAck stops retransmission')

        cb = Companion(b['SL_SOCKET'])
        cb.wait('hello', type='hello')
        c.type('/quit')
        cb.wait('teardown notice', type='shutdown')
        c.p.wait(10)
        wait(lambda: all_gone(paths(b) + [general] + list(gp)), 'unlinking')
        wait(lambda: os.path.exists(home + '/out/b/term'), 'B to be terminated')
        ok('/quit: shutdown notice, scripts stopped, everything unlinked')

        for sig in (signal.SIGTERM, signal.SIGKILL):
            shutil.rmtree(home + '/out', ignore_errors=True)
            c = Client(home, last, url)
            clients.append(c)
            wait(lambda: '* ipc socket:' in c.log(), 'start')
            c.type('/script bot k')
            k = c.env_of('k')
            time.sleep(0.2)
            c.p.send_signal(sig)
            c.p.wait(10)
            wait(lambda: os.path.exists(home + '/out/k/term'), 'the script to be terminated')
            if sig == signal.SIGTERM:
                wait(lambda: all_gone(paths(k)), 'unlinking on SIGTERM')
                ok('SIGTERM: logs out and unlinks')
            else:
                ok('slchat killed: the script gets SIGTERM from the kernel')
                for p in paths(k) + glob.glob('/tmp/sl*_Ipc_%s_*' % last):
                    if os.path.exists(p):
                        os.unlink(p)

        c = Client(home, last, url, '-v')
        clients.append(c)
        wait(lambda: b'HTTP IN [login]' in c.screen and b'ipc socket' in c.screen, 'verbose login')
        time.sleep(0.3)
        screen = bytes(c.screen)
        assert hashlib.md5(PASSWORD.encode()).hexdigest().encode() not in screen
        assert b'SECRETHASH</string>' not in screen.split(b'HTTP IN [login]')[1].split(b'logged in')[0]
        assert b'(redacted)' in screen
        c.type('/quit')
        c.p.wait(10)
        ok('-v does not log the password hash')
        print('all passed')
    except BaseException:
        if clients:
            print('---- last lines of the client log ----')
            print('\n'.join(clients[-1].log().splitlines()[-30:]))
        raise
    finally:
        for c in clients:
            if c.p.poll() is None:
                c.p.kill()
        for p in glob.glob('/tmp/sl*_Ipc_T%d*' % os.getpid()):
            os.unlink(p)
        shutil.rmtree(home, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
