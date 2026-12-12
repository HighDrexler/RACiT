"""AVM1 (SWF ActionScript 2) bytecode: parse, disassemble, reassemble with branch fix-up.
For game/menu_keycaps.actions.bin (scripts/dev/menu_actions_pad.py). Run alone: a listing of a DoAction body."""
import struct, sys

NAMES = {0x00:'End',0x04:'NextFrame',0x06:'Play',0x07:'Stop',0x0A:'Add',0x0B:'Subtract',0x0C:'Multiply',0x0D:'Divide',
 0x0E:'Equals',0x0F:'Less',0x10:'And',0x11:'Or',0x12:'Not',0x13:'StringEquals',0x14:'StringLength',0x17:'Pop',0x18:'ToInteger',
 0x1C:'GetVariable',0x1D:'SetVariable',0x20:'SetTarget2',0x21:'StringAdd',0x22:'GetProperty',0x23:'SetProperty',0x26:'Trace',
 0x3A:'Delete',0x3B:'Delete2',0x3C:'DefineLocal',0x3D:'CallFunction',0x3E:'Return',0x3F:'Modulo',0x40:'NewObject',0x41:'DefineLocal2',
 0x42:'InitArray',0x43:'InitObject',0x44:'TypeOf',0x45:'TargetPath',0x46:'Enumerate',0x47:'Add2',0x48:'Less2',0x49:'Equals2',
 0x4A:'ToNumber',0x4B:'ToString',0x4C:'PushDuplicate',0x4D:'StackSwap',0x4E:'GetMember',0x4F:'SetMember',0x50:'Increment',
 0x51:'Decrement',0x52:'CallMethod',0x53:'NewMethod',0x54:'InstanceOf',0x55:'Enumerate2',0x60:'BitAnd',0x61:'BitOr',0x62:'BitXor',
 0x63:'BitLShift',0x64:'BitRShift',0x65:'BitURShift',0x66:'StrictEquals',0x67:'Greater',0x68:'StringGreater',0x69:'Extends',
 0x87:'StoreRegister',0x88:'ConstantPool',0x8E:'DefineFunction2',0x94:'With',0x96:'Push',0x99:'Jump',0x9B:'DefineFunction',
 0x9D:'If',0x9F:'GotoFrame2'}
CODES = {v: k for k, v in NAMES.items()}

class Act:
    def __init__(self, code, data=b'', label=None):
        self.code, self.data, self.label = code, data, label
        self.target = None      # Jump/If: the Act it goes to
        self.body_end = None    # DefineFunction(2): the Act after its body
    @property
    def name(self): return NAMES.get(self.code, '0x%02X' % self.code)

def parse(buf):
    """Actions from a DoAction body; branch targets and function ends resolved to Act objects."""
    acts, at, pos = [], {}, 0
    while pos < len(buf):
        code = buf[pos]
        if code >= 0x80:
            n = struct.unpack_from('<H', buf, pos + 1)[0]
            a = Act(code, bytes(buf[pos + 3:pos + 3 + n])); size = 3 + n
        else:
            a = Act(code); size = 1
        a.pos = pos; at[pos] = a; acts.append(a); pos += size
    at[pos] = Act(-1); at[pos].pos = pos   # the end
    for a in acts:
        nxt = a.pos + (3 + len(a.data) if a.code >= 0x80 else 1)
        if a.code in (0x99, 0x9D):
            off = struct.unpack('<h', a.data)[0]
            a.target = at[nxt + off]
        elif a.code in (0x8E, 0x9B):
            size = struct.unpack_from('<H', a.data, len(a.data) - 2)[0]
            a.body_end = at[nxt + size]
    return acts, at[pos]

def assemble(acts, end):
    """Bytes for `acts` (Act objects; Jump/If .target, DefineFunction .body_end), offsets recomputed."""
    for _ in range(3):
        pos = 0
        for a in acts:
            a.pos = pos
            pos += 3 + len(a.data) if a.code >= 0x80 else 1
        end.pos = pos
        for a in acts:
            nxt = a.pos + (3 + len(a.data) if a.code >= 0x80 else 1)
            if a.target is not None:
                a.data = struct.pack('<h', a.target.pos - nxt)
            if a.body_end is not None:
                a.data = a.data[:-2] + struct.pack('<H', a.body_end.pos - nxt)
    out = bytearray()
    for a in acts:
        out.append(a.code)
        if a.code >= 0x80: out += struct.pack('<H', len(a.data)) + a.data
    return bytes(out)

def cstr(b, p):
    e = b.index(0, p); return b[p:e].decode('latin1'), e + 1

def push_items(data, pool):
    items, p = [], 0
    while p < len(data):
        t = data[p]; p += 1
        if t == 0: s, p = cstr(data, p); items.append(repr(s))
        elif t == 1: items.append('%gf' % struct.unpack_from('<f', data, p)[0]); p += 4
        elif t == 2: items.append('null')
        elif t == 3: items.append('undefined')
        elif t == 4: items.append('r%d' % data[p]); p += 1
        elif t == 5: items.append('true' if data[p] else 'false'); p += 1
        elif t == 6:
            hi, lo = struct.unpack_from('<II', data, p); items.append('%r' % struct.unpack('<d', struct.pack('<II', lo, hi))[0]); p += 8
        elif t == 7: items.append('%d' % struct.unpack_from('<i', data, p)[0]); p += 4
        elif t == 8: i = data[p]; items.append('c%d:%r' % (i, pool[i] if i < len(pool) else '?')); p += 1
        elif t == 9: i = struct.unpack_from('<H', data, p)[0]; items.append('C%d:%r' % (i, pool[i] if i < len(pool) else '?')); p += 2
        else: items.append('?type%d' % t); break
    return items

def disasm(acts, end, out=sys.stdout):
    pool = []
    for a in acts:
        extra = ''
        if a.code == 0x88:
            n = struct.unpack_from('<H', a.data)[0]; p = 2; pool = []
            for _ in range(n): s, p = cstr(a.data, p); pool.append(s)
            extra = ' ' + repr(pool)
        elif a.code == 0x96: extra = ' ' + ', '.join(push_items(a.data, pool))
        elif a.code in (0x99, 0x9D): extra = ' -> %d' % a.target.pos
        elif a.code == 0x87: extra = ' r%d' % a.data[0]
        elif a.code == 0x8E:
            name, p = cstr(a.data, 0); nparams, nregs, flags = struct.unpack_from('<HBH', a.data, p); p += 5
            params = []
            for _ in range(nparams):
                r = a.data[p]; s, p = cstr(a.data, p + 1); params.append('%s=r%d' % (s, r))
            extra = ' %r regs=%d flags=%04X (%s) body to %d' % (name, nregs, flags, ', '.join(params), a.body_end.pos)
        elif a.code == 0x9B:
            name, p = cstr(a.data, 0); extra = ' %r body to %d' % (name, a.body_end.pos)
        elif a.code >= 0x80: extra = ' ' + a.data.hex()
        print('%5d  %-16s%s' % (a.pos, a.name, extra), file=out)
    print('%5d  <end>' % end.pos, file=out)

if __name__ == '__main__':
    acts, end = parse(open(sys.argv[1], 'rb').read())
    disasm(acts, end)
