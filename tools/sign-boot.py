#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Sign this port's two UEFI programs with the owner's own key, for a start with Secure Boot on (no red bar).

    sign-boot.py key  PRIVATE_DIRECTORY                 make the key once: mok.key (the secret), mok.crt and mok.cer (public)
    sign-boot.py sign PRIVATE_DIRECTORY IN.efi OUT.efi  OUT.efi = IN.efi with an .sbat section and the key's signature

With Secure Boot on, the firmware starts a Microsoft-signed shim; shim starts the loader when it carries a signature of a key
the owner enrolled in shim once, by hand, at the machine (MokManager, from mok.cer), and an .sbat section, which shim asks of
every program it starts. The loader then has the firmware ask shim about DarwinBoot.efi (patches/loader/Shim.c), so that
program is signed the same way. The kernel is no UEFI program and is checked by nobody: whoever has mok.key can start any
kernel on a machine that has enrolled mok.cer. The key therefore stays in PRIVATE_DIRECTORY on the owner's Mac, readable by
him alone; nothing here uploads it, and it is never written to the bundle or the disk. mok.cer is public.

Only `openssl` as macOS has it is used (to make the key and to sign a digest). The signed-data structure of a UEFI
signature (Authenticode, a PKCS #7 SignedData) is put together here, so that no other program has to be installed.
"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SBAT = ('sbat,1,SBAT Version,sbat,1,https://github.com/rhboot/shim/blob/main/SBAT.md\n'
        '{name},1,UniXNU for the Surface Pro 12-inch,{name},1,https://github.com/olunx/UniXNU-surface-pro-12in-2nd\n')
SUBJECT = '/CN=Surface Pro 12-inch macOS boot (machine owner key)'


# ---- DER, as much as a signature needs

def der(tag, body):
    n = len(body)
    if n < 0x80:
        return bytes([tag, n]) + body
    size = n.to_bytes((n.bit_length() + 7) // 8, 'big')
    return bytes([tag, 0x80 | len(size)]) + size + body


def oid(text):
    parts = [int(p) for p in text.split('.')]
    body = bytes([parts[0] * 40 + parts[1]])
    for part in parts[2:]:
        chunk = [part & 0x7f]
        while part > 0x7f:
            part >>= 7
            chunk.append(0x80 | (part & 0x7f))
        body += bytes(reversed(chunk))
    return der(0x06, body)


def take(data, at):
    """(tag, where the body begins, where the element ends) of the element at `at`."""
    tag, first = data[at], data[at + 1]
    if first < 0x80:
        return tag, at + 2, at + 2 + first
    count = first & 0x7f
    if not 1 <= count <= 4:
        raise SystemExit('a length this script does not read')
    return tag, at + 2 + count, at + 2 + count + int.from_bytes(data[at + 2:at + 2 + count], 'big')


def issuer_and_serial(certificate):
    """The certificate's issuer and serial number, each as it is encoded there."""
    tag, body, _ = take(certificate, 0)
    tag2, at, _ = take(certificate, body)                      # tbsCertificate
    if tag != 0x30 or tag2 != 0x30:
        raise SystemExit('mok.cer is not a certificate')
    tag, _, end = take(certificate, at)
    if tag == 0xa0:                                            # version
        at = end
    tag, _, end = take(certificate, at)
    if tag != 0x02:
        raise SystemExit('mok.cer: no serial number where one belongs')
    serial, at = certificate[at:end], end
    _, _, at = take(certificate, at)                           # the signature's algorithm
    tag, _, end = take(certificate, at)
    if tag != 0x30:
        raise SystemExit('mok.cer: no issuer where one belongs')
    return certificate[at:end], serial


SHA256 = der(0x30, oid('2.16.840.1.101.3.4.2.1') + der(0x05, b''))
RSA = der(0x30, oid('1.2.840.113549.1.1.1') + der(0x05, b''))
INDIRECT_DATA, PE_IMAGE_DATA = '1.3.6.1.4.1.311.2.1.4', '1.3.6.1.4.1.311.2.1.15'


# ---- the UEFI program (a PE32+ file)

class Program:
    def __init__(self, data):
        self.data = bytearray(data)
        if self.data[:2] != b'MZ':
            raise SystemExit('not a UEFI program')
        self.pe = struct.unpack_from('<I', self.data, 0x3c)[0]
        if self.data[self.pe:self.pe + 4] != b'PE\0\0':
            raise SystemExit('not a UEFI program')
        self.count, = struct.unpack_from('<H', self.data, self.pe + 6)
        self.optional_size, = struct.unpack_from('<H', self.data, self.pe + 20)
        self.optional = self.pe + 24
        if struct.unpack_from('<H', self.data, self.optional)[0] != 0x20b:
            raise SystemExit('not a 64-bit UEFI program')
        self.table = self.optional + self.optional_size
        self.directory = self.optional + 112 + 8 * 4             # the certificate table's entry
        if struct.unpack_from('<I', self.data, self.optional + 108)[0] <= 4:
            raise SystemExit('the program has no room for a certificate table entry')

    def section_alignment(self):
        return struct.unpack_from('<II', self.data, self.optional + 32)

    def headers_size(self):
        return struct.unpack_from('<I', self.data, self.optional + 60)[0]

    def sections(self):
        """(name, virtual size, virtual address, raw size, raw offset) of each."""
        return [struct.unpack_from('<8sIIII', self.data, self.table + 40 * i) for i in range(self.count)]

    def certificates(self):
        return struct.unpack_from('<II', self.data, self.directory)

    def add_section(self, name, content):
        if any(s[0].rstrip(b'\0') == name for s in self.sections()):
            raise SystemExit(f'the program already has a {name.decode()} section')
        if self.certificates() != (0, 0):
            raise SystemExit('the program is signed already: a section cannot be added behind a signature')
        if self.table + 40 * (self.count + 1) > min([self.headers_size()] + [s[4] for s in self.sections() if s[4]]):
            raise SystemExit('no room for another section header')
        memory, file = self.section_alignment()
        up = lambda n, a: (n + a - 1) // a * a
        address = max(up(s[2] + max(s[1], s[3]), memory) for s in self.sections())
        offset = up(len(self.data), file)
        self.data += bytes(offset - len(self.data))
        raw = up(len(content), file)
        self.data += content + bytes(raw - len(content))
        struct.pack_into('<8sIIIIIIHHI', self.data, self.table + 40 * self.count, name, len(content), address, raw, offset,
                         0, 0, 0, 0, 0x40000040)                 # initialised data, readable
        self.count += 1
        struct.pack_into('<H', self.data, self.pe + 6, self.count)
        struct.pack_into('<I', self.data, self.optional + 56, address + up(raw, memory))   # the image's size in memory

    def digest(self):
        """SHA-256 of the program as a signature covers it: everything but the checksum, the certificate table's entry and
        the certificates (Microsoft's "Windows Authenticode Portable Executable Signature Format")."""
        where, size = self.certificates()
        if (where or size) and where + size != len(self.data):
            raise SystemExit('the certificates are not at the end of the file')
        end = where if where else len(self.data)
        checksum = self.optional + 64
        h = hashlib.sha256()
        h.update(self.data[:checksum])
        h.update(self.data[checksum + 4:self.directory])
        h.update(self.data[self.directory + 8:self.headers_size()])
        done = self.headers_size()
        for _, _, _, raw, offset in sorted(self.sections(), key=lambda s: s[4]):
            if raw == 0:
                continue
            if offset < done or offset + raw > end:
                raise SystemExit('the program\'s sections overlap or leave the file')
            h.update(self.data[offset:offset + raw])
            done = offset + raw
        h.update(self.data[done:end])
        return h.digest()

    def set_checksum(self):
        struct.pack_into('<I', self.data, self.optional + 64, 0)
        total = 0
        padded = bytes(self.data) + bytes(-len(self.data) % 2)
        for (word,) in struct.iter_unpack('<H', padded):
            total += word
            total = (total & 0xffff) + (total >> 16)
        total = (total & 0xffff) + (total >> 16)
        struct.pack_into('<I', self.data, self.optional + 64, (total + len(self.data)) & 0xffffffff)

    def attach(self, signed_data):
        if self.certificates() != (0, 0):
            raise SystemExit('the program is signed already')
        self.data += bytes(-len(self.data) % 8)
        where = len(self.data)
        body = signed_data + bytes(-len(signed_data) % 8)
        self.data += struct.pack('<IHH', 8 + len(signed_data), 0x0200, 0x0002) + body
        struct.pack_into('<II', self.data, self.directory, where, 8 + len(body))
        self.set_checksum()


# ---- the signature

def signed_data(digest, certificate, sign):
    """The PKCS #7 SignedData of an Authenticode signature; sign(bytes) gives the RSA signature of their SHA-256."""
    obsolete = '<<<Obsolete>>>'.encode('utf-16-be')
    image_data = der(0x30, der(0x03, b'\0') + der(0xa0, der(0xa2, der(0x80, obsolete))))
    content = (der(0x30, oid(PE_IMAGE_DATA) + image_data) +
               der(0x30, SHA256 + der(0x04, digest)))                                   # the body of SpcIndirectDataContent
    issuer, serial = issuer_and_serial(certificate)
    attributes = (der(0x30, oid('1.2.840.113549.1.9.3') + der(0x31, oid(INDIRECT_DATA))) +
                  der(0x30, oid('1.2.840.113549.1.9.4') + der(0x31, der(0x04, hashlib.sha256(content).digest()))))
    # The signature is over the attributes as a SET; in the structure they carry the tag [0].
    signature = sign(der(0x31, attributes))
    signer = der(0x30, der(0x02, b'\x01') + der(0x30, issuer + serial) + SHA256 + der(0xa0, attributes) + RSA + der(0x04, signature))
    data = der(0x30, der(0x02, b'\x01') + der(0x31, SHA256) +
               der(0x30, oid(INDIRECT_DATA) + der(0xa0, der(0x30, content))) +
               der(0xa0, certificate) + der(0x31, signer))
    return der(0x30, oid('1.2.840.113549.1.7.2') + der(0xa0, data))


def openssl(*arguments, **kwargs):
    return subprocess.run(['openssl', *[str(a) for a in arguments]], check=True, **kwargs)


def make_key(private):
    private.mkdir(parents=True, exist_ok=True)
    private.chmod(0o700)
    key, certificate, plain = private / 'mok.key', private / 'mok.crt', private / 'mok.cer'
    if key.exists() != certificate.exists():
        raise SystemExit(f'{private} has one of mok.key and mok.crt without the other: nothing is changed')
    if not key.exists():
        old = os.umask(0o077)
        try:
            openssl('req', '-new', '-x509', '-newkey', 'rsa:2048', '-nodes', '-sha256', '-days', '7300', '-subj', SUBJECT,
                    '-keyout', key, '-out', certificate, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        finally:
            os.umask(old)
        print(f'A new key: {key} (the secret: it stays on this Mac) and {certificate}')
    key.chmod(0o600)
    openssl('x509', '-in', certificate, '-outform', 'DER', '-out', plain)
    print(f'To enrol at the machine, once: {plain}, SHA-256 {hashlib.sha256(plain.read_bytes()).hexdigest()}')
    return key, plain


def sign_program(private, source, target, name):
    key, plain = private / 'mok.key', private / 'mok.cer'
    if not key.is_file() or not plain.is_file():
        raise SystemExit(f'{private} has no key yet: run `sign-boot.py key {private}` first')
    program = Program(source.read_bytes())
    program.add_section(b'.sbat', SBAT.format(name=name).encode())

    def sign(message):
        with tempfile.TemporaryDirectory() as work:
            (Path(work) / 'message').write_bytes(message)
            openssl('dgst', '-sha256', '-sign', key, '-out', Path(work) / 'signature', Path(work) / 'message')
            return (Path(work) / 'signature').read_bytes()

    before = program.digest()
    program.attach(signed_data(before, plain.read_bytes(), sign))
    if Program(program.data).digest() != before:
        raise SystemExit('the signature changed what it covers')
    target.write_bytes(program.data)
    print(f'Signed: {target} ({len(program.data)} bytes, covers SHA-256 {before.hex()})')


def main():
    if len(sys.argv) == 3 and sys.argv[1] == 'key':
        make_key(Path(sys.argv[2]).expanduser())
    elif len(sys.argv) in (5, 6) and sys.argv[1] == 'sign':
        source = Path(sys.argv[3])
        sign_program(Path(sys.argv[2]).expanduser(), source, Path(sys.argv[4]),
                     sys.argv[5] if len(sys.argv) == 6 else source.stem.lower() + '-surface')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
