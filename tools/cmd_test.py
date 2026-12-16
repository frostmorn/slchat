#!/usr/bin/env python3
"""End-to-end check of the command tree (docs/commands.md) and of what /inv rez, attach, give and rm
put on the wire: the real slchat against the fake grid of ipc_test.py, here with an inventory.

Every packet the client sends is decoded field by field against tools/message_template.msg and must
use up exactly the bytes it was sent in, so the layouts are checked against the template, not
against what this script thinks they are.  What it cannot show is what a real sim makes of them.
`make cmd-test` builds and runs it."""
import os, re, struct, sys, tempfile, threading, time, uuid, shutil, glob

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ipc_test as T                                   # the fake grid

ROOT = T.ROOT

# ---------------------------------------------------------------------------------------------
# the message template, parsed

SIZES = {'U8': 1, 'S8': 1, 'BOOL': 1, 'U16': 2, 'S16': 2, 'IPPORT': 2, 'U32': 4, 'S32': 4, 'F32': 4,
         'IPADDR': 4, 'U64': 8, 'F64': 8, 'LLUUID': 16, 'LLVector3': 12, 'LLVector3d': 24,
         'LLVector4': 16, 'LLQuaternion': 12}
UNPACK = {'U8': '<B', 'S8': '<b', 'BOOL': '<B', 'U16': '<H', 'S16': '<h', 'U32': '<I', 'S32': '<i',
          'F32': '<f', 'U64': '<Q', 'F64': '<d', 'LLVector3': '<fff', 'LLVector3d': '<ddd',
          'LLVector4': '<ffff', 'LLQuaternion': '<fff'}


def parse_template():
    text = re.sub(r'//[^\n]*', '', open(os.path.join(ROOT, 'tools/message_template.msg')).read())
    tok = re.findall(r'\{|\}|[^\s{}]+', text)
    msgs, i = {}, 0
    while i < len(tok):
        if tok[i] != '{':
            i += 1
            continue
        i += 1
        name = tok[i]
        i += 5                                         # name freq number trust encoding
        while tok[i] not in '{}':                      # (UDPDeprecated and the like)
            i += 1
        blocks = []
        while tok[i] == '{':
            i += 1
            bname, card = tok[i], tok[i + 1]
            i += 2
            count = 1
            if card == 'Multiple':
                count = int(tok[i])
                i += 1
            fields = []
            while tok[i] == '{':
                fname, ftype = tok[i + 1], tok[i + 2]
                i += 3
                if ftype in ('Variable', 'Fixed'):
                    ftype += ' ' + tok[i]
                    i += 1
                assert tok[i] == '}', (name, bname, fname)
                i += 1
                fields.append((fname, ftype))
            assert tok[i] == '}'
            i += 1
            blocks.append((bname, card, count, fields))
        assert tok[i] == '}', name
        i += 1
        msgs[name] = blocks
    return msgs


TEMPLATE = parse_template()


def decode(name, body):
    """-> ({block: [ {field: value} ]}, bytes left over)"""
    pos, out = 0, {}
    for bname, card, count, fields in TEMPLATE[name]:
        if card == 'Variable':
            count = body[pos]
            pos += 1
        rows = []
        for _ in range(count):
            row = {}
            for fname, ftype in fields:
                kind, _, n = ftype.partition(' ')
                if kind == 'Variable':
                    n = int(n)
                    ln = int.from_bytes(body[pos:pos + n], 'little')
                    pos += n
                    row[fname] = body[pos:pos + ln]
                    pos += ln
                elif kind == 'Fixed':
                    row[fname] = body[pos:pos + int(n)]
                    pos += int(n)
                else:
                    sz = SIZES[kind]
                    chunk = body[pos:pos + sz]
                    assert len(chunk) == sz, '%s.%s.%s runs past the end of the packet' % (name, bname, fname)
                    pos += sz
                    if kind == 'LLUUID':
                        row[fname] = uuid.UUID(bytes=chunk)
                    elif kind in UNPACK:
                        v = struct.unpack(UNPACK[kind], chunk)
                        row[fname] = v if len(v) > 1 else v[0]
                    else:
                        row[fname] = chunk
            rows.append(row)
        out[bname] = rows
    return out, body[pos:]


def text_of(b):
    return b.rstrip(b'\0').decode()


# ---------------------------------------------------------------------------------------------
# the fake grid, with an inventory

AGENT, SESSION, FRIEND = T.AGENT, T.SESSION, T.FRIEND
ROOT_ID, OBJECTS, CLOTHING, TRASH = T.INV_ROOT, T.INV_OBJECTS, uuid.uuid4(), uuid.uuid4()
CUBE, LAMP, SWORD1, SWORD2, HAT, NOTE, LOCKED = (uuid.uuid4() for _ in range(7))
ALL = 0x7fffffff
PERM_COPY, PERM_TRANSFER = 0x8000, 0x2000


def llsd_item(iid, folder, name, atype=6, owner=ALL, desc=''):
    return ('<map><key>item_id</key><uuid>%s</uuid><key>name</key><string>%s</string><key>desc</key><string>%s</string>'
            '<key>type</key><integer>%d</integer><key>inv_type</key><integer>%d</integer><key>flags</key><integer>0</integer>'
            '<key>asset_id</key><uuid>%s</uuid><key>created_at</key><integer>1700000000</integer>'
            '<key>permissions</key><map><key>base_mask</key><integer>%d</integer><key>owner_mask</key><integer>%d</integer>'
            '<key>group_mask</key><integer>0</integer><key>everyone_mask</key><integer>0</integer>'
            '<key>next_owner_mask</key><integer>%d</integer><key>creator_id</key><uuid>%s</uuid>'
            '<key>owner_id</key><uuid>%s</uuid><key>group_id</key><uuid>%s</uuid></map>'
            '<key>sale_info</key><map><key>sale_type</key><string>not</string><key>sale_price</key><integer>10</integer></map>'
            '</map>' % (iid, name, desc, atype, atype, uuid.uuid4(), ALL, owner, ALL, FRIEND, AGENT, uuid.UUID(int=0)))


ITEMS = {                                              # folder -> items
    OBJECTS: [llsd_item(CUBE, OBJECTS, 'Red Cube', desc='a cube'),
              llsd_item(LAMP, OBJECTS, 'Lamp', owner=ALL & ~PERM_COPY),
              llsd_item(SWORD1, OBJECTS, 'Sword'),
              llsd_item(NOTE, OBJECTS, 'Note', atype=7),
              llsd_item(LOCKED, OBJECTS, 'Locked Box', owner=ALL & ~PERM_TRANSFER)],
    CLOTHING: [llsd_item(SWORD2, CLOTHING, 'Sword'), llsd_item(HAT, CLOTHING, 'Hat', desc='a hat')],
}
FOLDERS = {ROOT_ID: [(OBJECTS, 'Objects'), (CLOTHING, 'Clothing'), (TRASH, 'Trash')]}


class Sim(T.Sim):
    def __init__(self):
        super().__init__()
        self.got = []                                  # (name, decoded, leftover) of what we are interested in

    def handle(self, name, b):
        if name in ('RezObject', 'ObjectAdd', 'RezSingleAttachmentFromInv', 'DetachAttachmentIntoInv',
                    'MoveInventoryItem', 'RemoveInventoryItem') or \
                (name == 'ImprovedInstantMessage'):
            d, left = decode(name, b)
            self.got.append((name, d, left))
        super().handle(name, b)

    def of(self, name, since=0):
        return [(d, left) for n, d, left in self.got[since:] if n == name]

    def alert(self, text):
        self.send('AlertMessage', s1(text) + b'\0' + b'\0')            # no AlertInfo, no AgentInfo

    def agent_alert(self, text):
        self.send('AgentAlertMessage', AGENT.bytes + b'\0' + s1(text))


s1 = T.s1


class Web(T.Web):
    def do_POST(self):
        if self.path != '/inv':
            return super().do_POST()
        body = self.rfile.read(int(self.headers.get('Content-Length', 0))).decode()
        out = ''
        for fid in re.findall(r'<key>folder_id</key><uuid>(.*?)</uuid>', body):
            f = uuid.UUID(fid)
            cats = ''.join('<map><key>category_id</key><uuid>%s</uuid><key>name</key><string>%s</string></map>' % c
                           for c in FOLDERS.get(f, []))
            out += ('<map><key>folder_id</key><uuid>%s</uuid><key>categories</key><array>%s</array>'
                    '<key>items</key><array>%s</array></map>' % (f, cats, ''.join(ITEMS.get(f, []))))
        self.reply('<llsd><map><key>folders</key><array>%s</array></map></llsd>' % out)


# ---------------------------------------------------------------------------------------------

counter = [0]


def run(c, line):
    """Type a command, return what it printed (a second command, whose output is unique, marks the end)."""
    counter[0] += 1
    mark = 'mk%d' % counter[0]
    start = len(c.log())
    c.type(line)
    c.type('/help ' + mark)
    T.wait(lambda: 'no command /%s' % mark in c.log()[start:], 'the end of ' + line)
    return c.log()[start:]


def expect_one(sim, name, since, what):
    T.wait(lambda: len(sim.of(name, since)) >= 1, what)
    time.sleep(0.15)
    found = sim.of(name, since)
    assert len(found) == 1, '%s: %d packets, not 1' % (what, len(found))
    d, left = found[0]
    ack = left and left[-1] * 4 + 1 == len(left)       # appended acks are all that may follow
    assert not left or ack, '%s: %d unread bytes after the message' % (what, len(left))
    return d


def expect_none(sim, since, what, names=('RezObject', 'ObjectAdd', 'RezSingleAttachmentFromInv',
                                         'MoveInventoryItem', 'RemoveInventoryItem')):
    time.sleep(0.3)
    sent = [n for n, _, _ in sim.got[since:] if n in names]
    assert not sent, '%s: sent %s' % (what, sent)


def near(a, b, eps=1e-4):
    return all(abs(x - y) < eps for x, y in zip(a, b))


def ok(text):
    print('ok  ', text)


def main():
    home = tempfile.mkdtemp(prefix='slchat-cmd-')
    sim = Sim()
    sim.start()
    Web.sim = sim
    web = T.Server(('127.0.0.1', 0), Web)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    url = 'http://127.0.0.1:%d/login' % web.server_address[1]
    last = 'C%d' % os.getpid()
    clients = []
    try:
        c = T.Client(home, last, url)
        clients.append(c)
        T.wait(lambda: 'in world' in c.log(), 'the login', 15)            # the input pipe exists by then
        T.wait(lambda: 'Red Cube' in run(c, '/inv ls /Objects'), 'the inventory to arrive', 15)

        # ---- help, the command tree, older names ----
        out = run(c, '/help')
        for cmd in ('/chat', '/im', '/re', '/tp', '/crowd', '/fr', '/mark', '/inv', '/obj', '/loc', '/near',
                    '/land', '/alias', '/scr', '/help', '/quit'):
            assert re.search(r'^%s[ |]' % cmd, out, re.M), cmd + ' is not in /help'
        assert not re.search(r'^/(lsinv|tpto|where|friend|attach|script)\b', out, re.M), 'older names must not be listed'
        out = run(c, '/help inv')
        for sub in ('ls', 'cd', 'find', 'rez', 'attach', 'detach', 'give', 'rm'):
            assert '/inv %s' % sub in out, 'no /inv ' + sub
        out = run(c, '/inv')
        assert '/inv rez ITEM [POSITION]' in out
        assert '/tp to WHO' in run(c, '/help tpto'), 'old spelling must say what replaced it'
        assert 'not implemented' in run(c, '/obj ls')
        assert 'unknown /fr command' in run(c, '/fr frobnicate')
        loc, where = run(c, '/loc'), run(c, '/where')
        assert re.search(r'Test Region <\d+, \d+, \d+>', loc) and loc.strip().splitlines()[0] == where.strip().splitlines()[0]
        assert 'no friends' in run(c, '/fr') or 'friends (' in run(c, '/fr')
        assert 'no saved landmarks' in run(c, '/mark')
        assert 'landmark saved' in run(c, '/mark add spot Test Region/1/2/3')
        assert 'spot -> Test Region/1/2/3' in run(c, '/mark ls') and 'spot -> ' in run(c, '/lmark list')
        assert 'removed landmark' in run(c, '/mark rm spot')
        assert 'landmark not found' in run(c, '/mark go nowhere')
        ok('help is generated from the tables; /obj reserved; older names work, unlisted')

        # ---- the inventory ----
        out = run(c, '/inv ls /')
        assert '[dir]  Objects/' in out and '[dir]  Trash/' in out, 'the root can be listed:\n' + out
        assert 'Red Cube' in run(c, '/inv cd Objects') + run(c, '/inv ls')
        assert 'Red Cube' in run(c, '/inv find cube') and 'Red Cube' in run(c, '/lsinv /Objects')
        ok('/inv ls (root too), cd, find')

        # ---- rez an object ----
        n = len(sim.got)
        run(c, '/inv rez Red Cube 100 110 30')
        d = expect_one(sim, 'RezObject', n, 'RezObject')
        a, r, i = d['AgentData'][0], d['RezData'][0], d['InventoryData'][0]
        assert a['AgentID'] == AGENT and a['SessionID'] == SESSION
        assert r['BypassRaycast'] == 1 and r['RezSelected'] == 0 and r['RemoveItem'] == 0
        assert near(r['RayStart'], (100, 110, 30)) and near(r['RayEnd'], (100, 110, 30)), r
        assert i['ItemID'] == CUBE and i['FolderID'] == OBJECTS and i['OwnerID'] == AGENT
        assert text_of(i['Name']) == 'Red Cube' and text_of(i['Description']) == 'a cube'
        assert i['Type'] == 6 and i['InvType'] == 6 and i['OwnerMask'] == ALL and i['CreationDate'] == 1700000000
        assert i['SalePrice'] == 10 and i['SaleType'] == 0
        ok('/inv rez ITEM POSITION: RezObject laid out as the template says, item data repeated')

        for form in ('<100, 110, 30>', '100,110,30', '100/110/30'):
            n = len(sim.got)
            run(c, '/inv rez Red Cube ' + form)
            d = expect_one(sim, 'RezObject', n, 'position as ' + form)
            assert near(d['RezData'][0]['RayEnd'], (100, 110, 30)), form
        n = len(sim.got)
        run(c, '/inv rez Objects/Red Cube')
        d = expect_one(sim, 'RezObject', n, 'RezObject by path')
        x, y, z = re.search(r'<([\d.]+), ([\d.]+), ([\d.]+)>', loc).groups()
        assert near(d['RezData'][0]['RayEnd'][:2], (float(x) + 2, float(y)), 0.51), 'default is 2 m ahead'
        ok('positions as "x y z", "<x, y, z>", "x,y,z", "x/y/z"; no position: 2 m ahead')

        n = len(sim.got)
        out = run(c, '/inv rez Lamp 5 5 5')
        d = expect_one(sim, 'RezObject', n, 'no-copy rez')
        assert d['RezData'][0]['RemoveItem'] == 1 and 'no copy' in out
        ok('a no-copy object is rezzed with RemoveItem, and the user is told')

        run(c, '/inv cd /')
        n = len(sim.got)
        out = run(c, '/inv rez Sword')
        assert 'names 2 items' in out and '/Objects/Sword' in out and '/Clothing/Sword' in out, out
        expect_none(sim, n, 'ambiguous name')
        assert 'only objects' in run(c, '/inv rez Note')
        assert 'not found' in run(c, '/inv rez Nonesuch 1 2 3')
        assert 'not inside a region' in run(c, '/inv rez Red Cube -5 2 3')
        expect_none(sim, n, 'refusals')
        run(c, '/inv rez /Clothing/Sword 1 2 3')
        d = expect_one(sim, 'RezObject', n, 'RezObject by full path')
        assert d['InventoryData'][0]['ItemID'] == SWORD2
        n = len(sim.got)
        run(c, '/inv cd Clothing')
        run(c, '/inv rez Sword 1 2 3')
        d = expect_one(sim, 'RezObject', n, 'a name is looked up in the current folder first')
        assert d['InventoryData'][0]['ItemID'] == SWORD2
        run(c, '/inv cd /')
        ok('ambiguous names, non-objects, unknown items and bad positions send nothing')

        # ---- rez a prim ----
        n = len(sim.got)
        run(c, '/inv rez prim')
        d = expect_one(sim, 'ObjectAdd', n, 'default prim')
        o = d['ObjectData'][0]
        assert d['AgentData'][0]['AgentID'] == AGENT
        assert (o['PCode'], o['Material'], o['AddFlags']) == (9, 3, 0), o
        assert (o['PathCurve'], o['ProfileCurve'], o['PathScaleX'], o['PathScaleY']) == (0x10, 1, 100, 100), o
        assert all(o[k] == 0 for k in ('PathBegin', 'PathEnd', 'ProfileBegin', 'ProfileEnd', 'ProfileHollow', 'PathTwist',
                                       'PathRevolutions', 'PathSkew', 'State')), o
        assert near(o['Scale'], (0.5, 0.5, 0.5)) and near(o['Rotation'], (0, 0, 0))
        assert o['BypassRaycast'] == 1 and o['RayEndIsIntersection'] == 0 and near(o['RayStart'], o['RayEnd'])
        ok('/inv rez prim: a 0.5 m wooden box, as ObjectAdd')

        for shape, path, prof, psy in (('sphere', 0x20, 5, 100), ('cylinder', 0x10, 0, 100), ('prism', 0x10, 3, 100),
                                       ('torus', 0x20, 0, 175), ('tube', 0x20, 1, 175), ('ring', 0x20, 3, 175)):
            n = len(sim.got)
            run(c, '/inv rez prim %s' % shape)
            o = expect_one(sim, 'ObjectAdd', n, shape)['ObjectData'][0]
            assert (o['PathCurve'], o['ProfileCurve'], o['PathScaleY']) == (path, prof, psy), (shape, o)
        n = len(sim.got)
        out = run(c, '/inv rez prim SPHERE scale=2,2,1 material=stone 10 20 30')
        o = expect_one(sim, 'ObjectAdd', n, 'prim with options')['ObjectData'][0]
        assert o['PathCurve'] == 0x20 and o['Material'] == 0 and near(o['Scale'], (2, 2, 1))
        assert near(o['RayEnd'], (10, 20, 30)) and 'stone sphere' in out, out
        n = len(sim.got)
        run(c, '/inv rez prim scale=1.5 material=Glass <1, 2, 3>')
        o = expect_one(sim, 'ObjectAdd', n, 'prim, one scale')['ObjectData'][0]
        assert near(o['Scale'], (1.5, 1.5, 1.5)) and o['Material'] == 2 and near(o['RayEnd'], (1, 2, 3))
        n = len(sim.got)
        for bad in ('prim blob', 'prim scale=0', 'prim scale=1,2', 'prim scale=100', 'prim material=cheese',
                    'prim sphere box', 'prim sphere 1 2 -3000'):
            out = run(c, '/inv rez ' + bad)
            assert out.strip().startswith('*'), (bad, out)
        expect_none(sim, n, 'bad prim arguments')
        ok('prim shapes, scale=, material=, positions; bad arguments send nothing')

        # ---- attach, detach ----
        n = len(sim.got)
        run(c, '/inv attach Hat chest')
        d = expect_one(sim, 'RezSingleAttachmentFromInv', n, 'attach')
        o = d['ObjectData'][0]
        assert d['AgentData'][0]['AgentID'] == AGENT
        assert o['ItemID'] == HAT and o['OwnerID'] == AGENT and o['AttachmentPt'] == 1
        assert text_of(o['Name']) == 'Hat' and text_of(o['Description']) == 'a hat', 'Name and Description are part of the message'
        n = len(sim.got)
        run(c, '/inv attach Hat')
        assert expect_one(sim, 'RezSingleAttachmentFromInv', n, 'attach, no point')['ObjectData'][0]['AttachmentPt'] == 0
        n = len(sim.got)
        run(c, '/inv attach Red Cube right hand')
        o = expect_one(sim, 'RezSingleAttachmentFromInv', n, 'attach, two words each')['ObjectData'][0]
        assert o['ItemID'] == CUBE and o['AttachmentPt'] == 6
        n = len(sim.got)
        run(c, '/inv attach Red Cube hud_top_left')
        assert expect_one(sim, 'RezSingleAttachmentFromInv', n, 'hud point')['ObjectData'][0]['AttachmentPt'] == 34
        n = len(sim.got)
        run(c, '/attach /Clothing/Hat 2')
        assert expect_one(sim, 'RezSingleAttachmentFromInv', n, 'old spelling, numeric point')['ObjectData'][0]['AttachmentPt'] == 2
        n = len(sim.got)
        run(c, '/inv detach Hat')
        d = expect_one(sim, 'DetachAttachmentIntoInv', n, 'detach')
        assert d['ObjectData'][0]['ItemID'] == HAT
        n = len(sim.got)
        assert 'only objects' in run(c, '/inv attach Note chest')
        expect_none(sim, n, 'attach a notecard')
        ok('/inv attach ITEM [POINT] (names with blanks, multi-word and numeric points), detach')

        # ---- give ----
        n = len(sim.got)
        run(c, '/inv give %s Red Cube' % FRIEND)
        d = expect_one(sim, 'ImprovedInstantMessage', n, 'give')
        m = d['MessageBlock'][0]
        assert m['ToAgentID'] == FRIEND and m['Dialog'] == 4 and text_of(m['Message']) == 'Red Cube'
        assert m['ID'].int != 0 and m['ID'] != uuid.UUID(bytes=bytes(a ^ b for a, b in zip(AGENT.bytes, FRIEND.bytes)))
        assert m['BinaryBucket'] == bytes([6]) + CUBE.bytes, 'bucket: asset type, then the item id'
        n = len(sim.got)
        assert 'no transfer' in run(c, '/inv give %s Locked Box' % FRIEND)
        assert 'usage' in run(c, '/inv give')
        time.sleep(0.3)
        assert not [1 for nm, dd, _ in sim.got[n:] if nm == 'ImprovedInstantMessage']
        n = len(sim.got)
        run(c, '/im %s hello' % FRIEND)
        d = expect_one(sim, 'ImprovedInstantMessage', n, 'a plain IM is unchanged')
        m = d['MessageBlock'][0]
        assert m['Dialog'] == 0 and text_of(m['Message']) == 'hello' and m['BinaryBucket'] == b'\0'
        assert m['ID'] == uuid.UUID(bytes=bytes(a ^ b for a, b in zip(AGENT.bytes, FRIEND.bytes))), 'p2p session id'
        ok('/inv give: an inventory offer as the viewer makes one; plain IMs unchanged')

        # ---- rm ----
        n = len(sim.got)
        out = run(c, '/inv rm Sword')
        assert 'names 2 items' in out
        expect_none(sim, n, 'ambiguous rm')
        run(c, '/inv rm Hat')
        d = expect_one(sim, 'MoveInventoryItem', n, 'rm to Trash')
        row = d['InventoryData'][0]
        assert row['ItemID'] == HAT and row['FolderID'] == TRASH and d['AgentData'][0]['Stamp'] == 0
        assert 'Hat' in run(c, '/inv ls Trash'), 'our copy follows'
        n = len(sim.got)
        out = run(c, '/inv rm Hat')
        d = expect_one(sim, 'RemoveInventoryItem', n, 'rm from Trash')
        assert d['InventoryData'][0]['ItemID'] == HAT and 'for good' in out
        assert 'Hat' not in run(c, '/inv ls Trash')
        assert 'not found' in run(c, '/inv rm Hat')
        ok('/inv rm: to the Trash first, for good from there; ambiguous names refused')

        # ---- what the sim says ----
        before = len(c.log())
        sim.alert('Cannot rez here: no permission')
        sim.agent_alert('A modal notice')
        T.wait(lambda: '[alert] Cannot rez here' in c.log()[before:] and '[alert] A modal notice' in c.log()[before:],
               'the alerts')
        ok('sim alerts are shown, so a refused rez is not silent')

        c.type('/quit')
        c.p.wait(10)
        print('all passed')
    except BaseException:
        if clients:
            print('---- last lines of the client log ----')
            print('\n'.join(clients[-1].log().splitlines()[-40:]))
        raise
    finally:
        for c in clients:
            if c.p.poll() is None:
                c.p.kill()
        for p in glob.glob('/tmp/sl*_Ipc_C%d*' % os.getpid()):
            os.unlink(p)
        shutil.rmtree(home, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
