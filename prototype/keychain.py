"""The keychain (SecItemAdd, SecItemCopyMatching, SecItemUpdate, SecItemDelete), kept per app.

On a device these are clients of securityd, which is not here, so every call fails with
errSecNotAvailable (-25291). Many games of the time store a login token in the keychain at
start-up and treat a failure as fatal: OpenFeint's MPOAuthAPI throws, and Putt-Putt Golf HD
aborts five seconds in. These stand-ins keep each app's items in a JSON file in its own data
folder (Library/Keychains/pocketpear-keychain.json), with the attributes and values the app gave,
and answer queries the way securityd does for the common cases: generic and internet passwords,
matching on any attribute, one or all results, returning data, attributes, both, or a persistent
reference. Certificates and keys are stored and found the same way but cannot be used for
cryptography. PP_NO_KEYCHAIN=1 turns it off.
"""
import base64
import json
import os
import struct

from unicorn.arm_const import *

from guestcall import InlineCalls

UTF8 = 0x08000100
NUMBER_SINT64, NUMBER_FLOAT64 = 4, 6

SUCCESS, PARAM, DUPLICATE, NOT_FOUND = 0, -50, -25299, -25300

# Attributes that identify an item: adding a second item that agrees on all of these is a
# duplicate (securityd's primary keys for each class).
PRIMARY = {
    'genp': ('agrp', 'svce', 'acct'),
    'inet': ('agrp', 'acct', 'sdmn', 'srvr', 'ptcl', 'atyp', 'port', 'path'),
}


KEY_CLASSES = ('keys', 'cert', 'idnt')    # kSecClassKey, kSecClassCertificate, kSecClassIdentity


def is_control(key):
    """Keys of a query that are not item attributes: return types, match options, use options
    and the value keys."""
    return key.startswith(('r_', 'm_', 'u_', 'v_'))


class Keychain:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.items = None
        self.arena = self.arena_end = 0
        self.next_ref = 1

    # ------------------------------------------------------------------ setup
    def install(self, stubs):
        fn = self.emu.syms.fn
        need = ['_CFGetTypeID', '_CFStringGetTypeID', '_CFDataGetTypeID', '_CFNumberGetTypeID',
                '_CFBooleanGetTypeID', '_CFDictionaryGetCount', '_CFDictionaryGetKeysAndValues',
                '_CFStringGetLength', '_CFStringGetMaximumSizeForEncoding', '_CFStringGetCString',
                '_CFDataGetLength', '_CFDataGetBytePtr', '_CFNumberIsFloatType', '_CFNumberGetValue',
                '_CFBooleanGetValue', '_CFStringCreateWithBytes', '_CFDataCreate', '_CFNumberCreate',
                '_CFDictionaryCreateMutable', '_CFDictionarySetValue', '_CFArrayCreateMutable',
                '_CFArrayAppendValue', '_CFRelease', '_kCFBooleanTrue', '_kCFBooleanFalse',
                '_kCFTypeDictionaryKeyCallBacks', '_kCFTypeDictionaryValueCallBacks',
                '_kCFTypeArrayCallBacks']
        missing = [n for n in need if n not in fn]
        if missing:
            print(f'[keychain] not replaced: {", ".join(missing)} missing')
            return
        self.fn = fn
        self.calls = InlineCalls(self.emu, stubs)
        made = 0
        for f in ('SecItemAdd', 'SecItemCopyMatching', 'SecItemUpdate', 'SecItemDelete'):
            a = self.emu_name(f'_{f} (Security)')
            if a is not None:
                stubs.replace(a, getattr(self, f), a in self.emu.syms.thumb)
                made += 1
        if made:
            print(f'[keychain] {made} keychain functions replaced (kept in the app\'s data folder)')

    def emu_name(self, name):
        return self.emu.syms.get(name)

    # ------------------------------------------------------------------ storage
    def path(self):
        return os.path.join(self.emu.container, 'Library', 'Keychains', 'pocketpear-keychain.json')

    # Loads the app's keychain file the first time it is needed.
    def load(self):
        if self.items is not None:
            return
        self.items = []
        try:
            with open(self.path()) as f:
                self.items = [{k: decode(v) for k, v in item.items()} for item in json.load(f)['items']]
        except FileNotFoundError:
            pass
        except Exception as e:
            print(f'[keychain] could not read {self.path()}: {type(e).__name__}: {e}; starting empty')

    def save(self):
        p = self.path()
        os.makedirs(os.path.dirname(p), exist_ok=True)
        tmp = p + '.tmp'
        with open(tmp, 'w') as f:
            json.dump({'items': [{k: encode(v) for k, v in item.items()} for item in self.items]}, f, indent=1)
        os.replace(tmp, p)

    # ------------------------------------------------------------------ plumbing
    def arg(self, n):
        return self.uc.reg_read(UC_ARM_REG_R0 + n)

    # Guest memory for strings, data and scratch buffers handed to CoreFoundation.
    def alloc(self, size):
        size = (size + 15) & ~15
        if self.arena + size > self.arena_end:
            n = max(0x10000, (size + 0xfff) & ~0xfff)
            self.arena = self.emu.find_free(n)
            self.emu.map(self.arena, n)
            self.arena_end = self.arena + n
        a = self.arena
        self.arena += size
        return a

    def put(self, data):
        a = self.alloc(max(1, len(data)))
        if data:
            self.emu.write(a, data)
        return a

    def call(self, name, *args):
        return (self.fn['_' + name], list(args))

    # ------------------------------------------------------------------ reading CF values
    def read_dict(self, d):
        """A CFDictionary as {key: value}; keys are strings, values str/bytes/int/float/bool."""
        out = {}
        if not d:
            return out
        n, _ = yield self.call('CFDictionaryGetCount', d)
        if not n or n > 4096:
            return out
        keys, vals = self.alloc(4 * n), self.alloc(4 * n)
        yield self.call('CFDictionaryGetKeysAndValues', d, keys, vals)
        for i in range(n):
            k = yield from self.read_value(self.emu.r32(keys + 4 * i))
            v = yield from self.read_value(self.emu.r32(vals + 4 * i))
            if isinstance(k, str):
                out[k] = v
        return out

    # A CF object as a Python value: CFString to str, CFData to bytes, CFNumber to int or float,
    # CFBoolean to bool, anything else to Unknown.
    def read_value(self, obj):
        if not obj:
            return None
        if not hasattr(self, 'types'):
            self.types = {}
            for t in ('String', 'Data', 'Number', 'Boolean'):
                tid, _ = yield self.call(f'CF{t}GetTypeID')
                self.types[tid] = t
        tid, _ = yield self.call('CFGetTypeID', obj)
        t = self.types.get(tid)
        if t == 'String':
            n, _ = yield self.call('CFStringGetLength', obj)
            size, _ = yield self.call('CFStringGetMaximumSizeForEncoding', n, UTF8)
            buf = self.alloc(size + 1)
            ok, _ = yield self.call('CFStringGetCString', obj, buf, size + 1, UTF8)
            return self.emu.cstr(buf, size + 1) if ok else ''
        if t == 'Data':
            n, _ = yield self.call('CFDataGetLength', obj)
            p, _ = yield self.call('CFDataGetBytePtr', obj)
            return self.emu.read(p, n) if n and p else b''
        if t == 'Number':
            is_float, _ = yield self.call('CFNumberIsFloatType', obj)
            buf = self.alloc(8)
            yield self.call('CFNumberGetValue', obj, NUMBER_FLOAT64 if is_float & 0xff else NUMBER_SINT64, buf)
            return struct.unpack('<d' if is_float & 0xff else '<q', self.emu.read(buf, 8))[0]
        if t == 'Boolean':
            v, _ = yield self.call('CFBooleanGetValue', obj)
            return bool(v & 0xff)
        return Unknown(obj)

    # ------------------------------------------------------------------ making CF values
    def make_value(self, v):
        """A new CF object (retained, the caller releases it) for a stored value."""
        if isinstance(v, bool):
            return self.emu.r32(self.fn['_kCFBooleanTrue' if v else '_kCFBooleanFalse']), False
        if isinstance(v, str):
            b = v.encode()
            o, _ = yield self.call('CFStringCreateWithBytes', 0, self.put(b), len(b), UTF8, 0)
            return o, True
        if isinstance(v, (bytes, bytearray)):
            o, _ = yield self.call('CFDataCreate', 0, self.put(bytes(v)), len(v))
            return o, True
        if isinstance(v, float):
            o, _ = yield self.call('CFNumberCreate', 0, NUMBER_FLOAT64, self.put(struct.pack('<d', v)))
            return o, True
        if isinstance(v, int):
            o, _ = yield self.call('CFNumberCreate', 0, NUMBER_SINT64, self.put(struct.pack('<q', v)))
            return o, True
        return 0, False

    # A new CFMutableDictionary holding these keys and values.
    def make_dict(self, d):
        out, _ = yield self.call('CFDictionaryCreateMutable', 0, 0, self.fn['_kCFTypeDictionaryKeyCallBacks'],
                                 self.fn['_kCFTypeDictionaryValueCallBacks'])
        for k, v in d.items():
            ko, _ = yield from self.make_value(k)
            vo, made = yield from self.make_value(v)
            if ko and vo:
                yield self.call('CFDictionarySetValue', out, ko, vo)
            if ko:
                yield self.call('CFRelease', ko)
            if vo and made:
                yield self.call('CFRelease', vo)
        return out

    def make_result(self, item, query):
        """What a match returns, by the query's r_ keys (securityd's rules: one kind alone is
        that object, more than one is a dictionary of them)."""
        want = [k for k in ('r_Data', 'r_Attributes', 'r_Ref', 'r_PersistentRef') if query.get(k)]
        ref = item.get('_ref', 0).to_bytes(8, 'little')
        if not want:
            return 0
        if item.get('class') in KEY_CLASSES and 'r_Ref' in want:
            # a key's reference is a SecKeyRef, which is not kept here: the caller gets nothing
            # rather than a data object it would use as a key (Apsalar's SecKeyRawVerify crashed)
            return 0
        if want == ['r_Data'] or want == ['r_Ref']:
            o, _ = yield from self.make_value(item.get('v_Data', b''))
            return o
        if want == ['r_PersistentRef']:
            o, _ = yield from self.make_value(ref)
            return o
        d = {}
        if 'r_Attributes' in want:
            d.update({k: v for k, v in item.items() if not k.startswith(('_', 'v_'))})
        if 'r_Data' in want or 'r_Ref' in want:
            d['v_Data'] = item.get('v_Data', b'')
        if 'r_PersistentRef' in want:
            d['v_PersistentRef'] = ref
        o = yield from self.make_dict(d)
        return o

    # ------------------------------------------------------------------ matching
    def matches(self, query):
        cls = query.get('class')
        out = []
        for item in self.items:
            if cls is not None and item.get('class') != cls:
                continue
            ok = True
            for k, v in query.items():
                if k == 'v_PersistentRef':
                    ok = item.get('_ref', 0).to_bytes(8, 'little') == v
                elif k == 'v_Data':
                    ok = item.get('v_Data') == v
                elif not is_control(k) and not isinstance(v, Unknown):
                    ok = item.get(k) == v
                if not ok:
                    break
            if ok:
                out.append(item)
        return out

    def describe(self, q):
        return ', '.join(f'{k}={v!r}' for k, v in q.items() if k in ('class', 'svce', 'acct', 'srvr', 'labl'))

    # ------------------------------------------------------------------ the functions
    def SecItemAdd(self):
        self.calls.run(self.add(self.arg(0), self.arg(1)))

    # SecItemAdd: stores a new item unless an item with the same primary key exists
    # (errSecDuplicateItem), and returns it if the caller asked.
    def add(self, attrs_p, result_p):
        self.load()
        attrs = yield from self.read_dict(attrs_p)
        if not attrs.get('class'):
            print('[keychain] SecItemAdd without a class: errSecParam')
            return PARAM
        item = {k: v for k, v in attrs.items() if not is_control(k) and not isinstance(v, Unknown)}
        if isinstance(attrs.get('v_Data'), (bytes, str)):
            v = attrs['v_Data']
            item['v_Data'] = v.encode() if isinstance(v, str) else v
        keys = PRIMARY.get(item['class'])
        if keys:
            for other in self.items:
                if other.get('class') == item['class'] and all(other.get(k) == item.get(k) for k in keys):
                    print(f'[keychain] SecItemAdd {self.describe(item)}: duplicate')
                    return DUPLICATE
        item['_ref'] = max([0] + [i.get('_ref', 0) for i in self.items]) + 1
        self.items.append(item)
        self.save()
        print(f'[keychain] SecItemAdd {self.describe(item)}: stored ({len(item.get("v_Data", b""))} bytes)')
        if result_p:
            r = yield from self.make_result(item, attrs)
            self.emu.w32(result_p, r)
        return SUCCESS

    def SecItemCopyMatching(self):
        self.calls.run(self.copy_matching(self.arg(0), self.arg(1)))

    # SecItemCopyMatching: the first matching item, or all of them with kSecMatchLimitAll, in the
    # form the r_ keys ask for.
    def copy_matching(self, query_p, result_p):
        self.load()
        query = yield from self.read_dict(query_p)
        found = self.matches(query)
        if query.get('r_Ref') and query.get('class') in KEY_CLASSES:
            found = []          # no SecKeyRef to hand back (see make_result): as if not stored
        if result_p:
            self.emu.w32(result_p, 0)
        if not found:
            print(f'[keychain] SecItemCopyMatching {self.describe(query)}: not found')
            return NOT_FOUND
        limit = query.get('m_Limit', 'm_LimitOne')
        every = limit == 'm_LimitAll' or (isinstance(limit, int) and not isinstance(limit, bool) and limit > 1)
        if isinstance(limit, int) and not isinstance(limit, bool) and limit > 0:
            found = found[:limit]
        print(f'[keychain] SecItemCopyMatching {self.describe(query)}: {len(found) if every else 1} found')
        if not result_p:
            return SUCCESS
        if not every:
            r = yield from self.make_result(found[0], query)
            self.emu.w32(result_p, r)
            return SUCCESS
        arr, _ = yield self.call('CFArrayCreateMutable', 0, 0, self.fn['_kCFTypeArrayCallBacks'])
        for item in found:
            r = yield from self.make_result(item, query)
            if r:
                yield self.call('CFArrayAppendValue', arr, r)
                yield self.call('CFRelease', r)
        self.emu.w32(result_p, arr)
        return SUCCESS

    def SecItemUpdate(self):
        self.calls.run(self.update(self.arg(0), self.arg(1)))

    # SecItemUpdate: changes the attributes (and value) of every matching item.
    def update(self, query_p, attrs_p):
        self.load()
        query = yield from self.read_dict(query_p)
        attrs = yield from self.read_dict(attrs_p)
        found = self.matches(query)
        if not found:
            print(f'[keychain] SecItemUpdate {self.describe(query)}: not found')
            return NOT_FOUND
        for item in found:
            for k, v in attrs.items():
                if isinstance(v, Unknown) or (is_control(k) and k != 'v_Data'):
                    continue
                item[k] = v.encode() if k == 'v_Data' and isinstance(v, str) else v
        self.save()
        print(f'[keychain] SecItemUpdate {self.describe(query)}: {len(found)} updated')
        return SUCCESS

    def SecItemDelete(self):
        self.calls.run(self.delete(self.arg(0)))

    # SecItemDelete: deletes every matching item.
    def delete(self, query_p):
        self.load()
        query = yield from self.read_dict(query_p)
        found = self.matches(query)
        if not found:
            print(f'[keychain] SecItemDelete {self.describe(query)}: not found')
            return NOT_FOUND
        gone = {id(i) for i in found}
        self.items = [i for i in self.items if id(i) not in gone]
        self.save()
        print(f'[keychain] SecItemDelete {self.describe(query)}: {len(found)} deleted')
        return SUCCESS


class Unknown:
    """A value of a CF type the keychain does not store (a date, an access control object)."""
    def __init__(self, obj):
        self.obj = obj

    def __eq__(self, other):
        return isinstance(other, Unknown) and other.obj == self.obj

    def __repr__(self):
        return f'<CF object {self.obj:#x}>'


# A stored value as JSON: a one-key object saying its type.
def encode(v):
    if isinstance(v, bool):
        return {'b': v}
    if isinstance(v, (bytes, bytearray)):
        return {'d': base64.b64encode(bytes(v)).decode()}
    if isinstance(v, float):
        return {'f': v}
    if isinstance(v, int):
        return {'i': v}
    return {'s': str(v)}


# The reverse of encode.
def decode(v):
    if 'b' in v:
        return bool(v['b'])
    if 'd' in v:
        return base64.b64decode(v['d'])
    if 'f' in v:
        return float(v['f'])
    if 'i' in v:
        return int(v['i'])
    return v['s']
