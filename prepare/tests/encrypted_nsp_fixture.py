"""Encrypt the unit tests' unsigned NCA3 records using independently generated, synthetic keys."""
import hashlib
import struct
import subprocess


def aes(mode, key, data, iv=None):
    args = ['openssl', 'enc', '-aes-128-' + mode, '-K', key.hex(), '-nopad', '-nosalt']
    if iv is not None:
        args += ['-iv', iv.hex()]
    return subprocess.run(args, input=data, capture_output=True, check=True).stdout


def xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def xts_header(header, key):
    # XTS uses the big-endian sector number and little-endian polynomial coefficients.
    sectors = range(len(header) // 512)
    initial = aes('ecb', key[16:], b''.join(n.to_bytes(16, 'big') for n in sectors))
    masks = bytearray()
    for n in sectors:
        tweak = int.from_bytes(initial[16*n:16*n+16], 'little')
        for _ in range(32):
            masks += tweak.to_bytes(16, 'little')
            carry = tweak >> 127
            tweak = ((tweak << 1) & ((1 << 128) - 1)) ^ (0x87 if carry else 0)
    return xor(aes('ecb', key[:16], xor(header, masks)), masks)


class Fixture:
    header = hashlib.sha256(b'fixture header').digest()
    area, titlekek, section = (hashlib.sha256(label).digest()[:16] for label in (b'fixture area', b'fixture kek', b'fixture section'))

    def keys(self, wrong=False, omit=None):
        keys = {'header_key': bytes(32) if wrong else self.header,
                'key_area_key_application_00': self.area, 'titlekek_00': self.titlekek}
        return ''.join(f'{name} = {value.hex()}\n' for name, value in keys.items() if name != omit)

    @staticmethod
    def rights(tid):
        return tid.to_bytes(8, 'big') + bytes(8)

    def ticket(self, tid):
        ticket = bytearray(0x2c0)
        struct.pack_into('<I', ticket, 0, 0x10004)
        ticket[0x140:0x180] = b'Root-CA00000003-XS00000020'.ljust(64, b'\0')
        ticket[0x180:0x190] = aes('ecb', self.titlekek, self.section)
        ticket[0x2a0:0x2b0] = self.rights(tid)
        return self.rights(tid).hex() + '.tik', bytes(ticket)

    def encrypt(self, plain):
        blob = bytearray(plain)
        if blob[0x205] == 4:  # DLC data uses the ticket; metadata and game use a key area.
            tid, = struct.unpack_from('<Q', blob, 0x210)
            blob[0x230:0x240] = self.rights(tid)
        else:
            blob[0x300:0x340] = aes('ecb', self.area, bytes(32) + self.section + bytes(16))
        for i in range(4):
            start, end = struct.unpack_from('<II', blob, 0x240 + 16*i)
            if start == end:
                continue
            fs = 0x400 + 512*i
            blob[fs+4] = 3
            prefix = bytes.fromhex('0102030405060708')
            blob[fs+0x140:fs+0x148] = prefix[::-1]
            blob[0x280+32*i:0x2a0+32*i] = hashlib.sha256(blob[fs:fs+512]).digest()
            start, end = start*512, end*512
            iv = prefix + (start // 16).to_bytes(8, 'big')
            blob[start:end] = aes('ctr', self.section, blob[start:end], iv)
        blob[:0xc00] = xts_header(blob[:0xc00], self.header)
        return bytes(blob)
