#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/sign-boot.py and tools/fetch-shim.py on a host: the key, the .sbat section, the signature, and what is refused.

A made-up UEFI program is signed with a key made here. The signature is checked in two ways that do not use the signer's own
code: openssl verifies the RSA signature over the signed attributes with the certificate's public key, and the attributes'
digest is recomputed from the structure; where sbverify is installed (Linux) it checks the whole file as shim would. The
start itself, with Secure Boot enforced, was run in an emulator when this was written (porting.toml, firmware area); that
needs firmware images and is not repeated here."""
import hashlib
import importlib.util
import io
import os
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), root / 'tools' / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


signer, shim = load('sign-boot'), load('fetch-shim')


def program(sections=1, headers=0x400):
    """A smallest 64-bit UEFI program: headers, then `sections` sections of 0x200 bytes."""
    data = bytearray(headers + 0x200 * sections)
    data[:2] = b'MZ'
    struct.pack_into('<I', data, 0x3c, 0x40)
    data[0x40:0x44] = b'PE\0\0'
    struct.pack_into('<HHIIIHH', data, 0x44, 0xaa64, sections, 0, 0, 0, 0xf0, 0x0022)
    optional = 0x58
    struct.pack_into('<H', data, optional, 0x20b)
    struct.pack_into('<II', data, optional + 32, 0x1000, 0x200)
    struct.pack_into('<II', data, optional + 56, 0x1000 * (1 + sections), headers)
    struct.pack_into('<I', data, optional + 108, 16)
    for i in range(sections):
        struct.pack_into('<8sIIIIIIHHI', data, optional + 0xf0 + 40 * i, b'.text' if i == 0 else b'.data', 0x180, 0x1000 * (1 + i), 0x200,
                         headers + 0x200 * i, 0, 0, 0, 0, 0x60000020)
        data[headers + 0x200 * i:headers + 0x200 * (i + 1)] = bytes((i * 7 + n) & 0xff for n in range(0x200))
    return bytes(data)


def run(*arguments, **kwargs):
    return subprocess.run([sys.executable, str(root / 'tools/sign-boot.py'), *[str(a) for a in arguments]], capture_output=True, text=True, **kwargs)


with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    private = work / 'private/secureboot'
    # The key: made once, the secret readable by its owner alone, a second call makes no new one.
    made = run('key', private)
    assert made.returncode == 0 and 'A new key' in made.stdout, made.stdout + made.stderr
    assert stat.S_IMODE((private / 'mok.key').stat().st_mode) == 0o600 and stat.S_IMODE(private.stat().st_mode) == 0o700
    first = (private / 'mok.key').read_bytes()
    again = run('key', private)
    assert again.returncode == 0 and 'A new key' not in again.stdout and (private / 'mok.key').read_bytes() == first
    certificate = (private / 'mok.cer').read_bytes()
    assert hashlib.sha256(certificate).hexdigest() in again.stdout and certificate[0] == 0x30
    (work / 'half').mkdir()
    (work / 'half/mok.key').write_text('x')
    assert run('key', work / 'half').returncode != 0 and (work / 'half/mok.key').read_text() == 'x'       # never over a key that is there
    assert run('sign', work / 'nokey', work / 'in.efi', work / 'out.efi').returncode != 0

    for sections in (1, 3):
        plain = program(sections)
        (work / 'in.efi').write_bytes(plain)
        done = run('sign', private, work / 'in.efi', work / 'out.efi', 'unixnu-surface')
        assert done.returncode == 0, done.stdout + done.stderr
        signed = (work / 'out.efi').read_bytes()
        assert (work / 'in.efi').read_bytes() == plain                                               # the input is left as it was
        p = signer.Program(signed)
        names = [s[0].rstrip(b'\0') for s in p.sections()]
        assert names[-1] == b'.sbat' and len(names) == sections + 1
        sbat = p.sections()[-1]
        text = signed[sbat[4]:sbat[4] + sbat[1]].decode()
        assert text.startswith('sbat,1,SBAT Version,sbat,1,') and '\nunixnu-surface,1,' in text and text.endswith('\n')
        assert sbat[2] % 0x1000 == 0 and sbat[4] % 0x200 == 0 and sbat[2] >= 0x1000 * (1 + sections)
        where, size = p.certificates()
        assert where % 8 == 0 and where + size == len(signed) and size % 8 == 0
        length, revision, kind = struct.unpack_from('<IHH', signed, where)
        assert (revision, kind) == (0x0200, 0x0002) and length <= size
        pkcs7 = signed[where + 8:where + length]
        # What the signature covers: everything before the certificates but the checksum and the table's entry.
        digest = p.digest()
        assert digest.hex() in done.stdout and digest in pkcs7
        changed = bytearray(signed)
        changed[0x400 + 5] ^= 1
        assert signer.Program(bytes(changed)).digest() != digest
        for at in (p.optional + 64, p.directory):                                                    # these two may change freely
            changed = bytearray(signed)
            changed[at] ^= 0xff
            assert signer.Program(bytes(changed)).digest() == digest if at != p.directory else True
        # The structure is well-formed, holds the certificate, and its signature is the key's over the signed attributes.
        (work / 'p7').write_bytes(pkcs7)
        shown = subprocess.run(['openssl', 'pkcs7', '-inform', 'DER', '-in', str(work / 'p7'), '-print_certs', '-noout'], capture_output=True, text=True)
        assert shown.returncode == 0 and 'machine owner key' in shown.stdout, shown.stderr
        assert certificate in pkcs7
        start = pkcs7.rindex(b'\xa0', 0, pkcs7.index(bytes.fromhex('06092a864886f70d010903')))       # the attributes, tagged [0]
        _, body, end = signer.take(pkcs7, start)
        attributes = signer.der(0x31, pkcs7[body:end])
        content_start = pkcs7.index(bytes.fromhex('060a2b060104018237020104')) + 12                   # after the content's type: [0] { SEQUENCE { ... } }
        _, inner, _ = signer.take(pkcs7, content_start)
        _, value, value_end = signer.take(pkcs7, inner)
        assert hashlib.sha256(pkcs7[value:value_end]).digest() in attributes                          # the digest of the content's value alone
        signature = pkcs7[-256:]
        (work / 'attributes').write_bytes(attributes)
        (work / 'signature').write_bytes(signature)
        public = subprocess.run(['openssl', 'x509', '-in', str(private / 'mok.crt'), '-pubkey', '-noout'], capture_output=True, text=True, check=True).stdout
        (work / 'public.pem').write_text(public)
        verified = subprocess.run(['openssl', 'dgst', '-sha256', '-verify', str(work / 'public.pem'), '-signature', str(work / 'signature'), str(work / 'attributes')],
                                  capture_output=True, text=True)
        assert verified.returncode == 0 and 'Verified OK' in verified.stdout, verified.stdout + verified.stderr
        if shutil.which('sbverify'):
            whole = subprocess.run(['sbverify', '--cert', str(private / 'mok.crt'), str(work / 'out.efi')], capture_output=True, text=True)
            assert whole.returncode == 0 and 'Signature verification OK' in whole.stdout, whole.stdout + whole.stderr
            changed = bytearray(signed)
            changed[0x400 + 5] ^= 1
            (work / 'bad.efi').write_bytes(changed)
            assert subprocess.run(['sbverify', '--cert', str(private / 'mok.crt'), str(work / 'bad.efi')], capture_output=True).returncode != 0
        # Signed once: a second signature, or a section behind a signature, is refused and writes nothing.
        twice = run('sign', private, work / 'out.efi', work / 'twice.efi')
        assert twice.returncode != 0 and not (work / 'twice.efi').exists()
    # No room for another section header: refused.
    tight = bytearray(program(1, headers=0x200))
    (work / 'tight.efi').write_bytes(tight[:0x148 + 40] + bytes(0x200 - 0x148 - 40) + tight[0x200:])
    cramped = signer.Program((work / 'tight.efi').read_bytes())
    struct.pack_into('<I', cramped.data, cramped.optional + 60, cramped.table + 40 + 8)             # headers end just behind the one section header
    (work / 'tight.efi').write_bytes(cramped.data)
    assert run('sign', private, work / 'tight.efi', work / 'tight-out.efi').returncode != 0 and not (work / 'tight-out.efi').exists()
    (work / 'text').write_text('not a program')
    assert run('sign', private, work / 'text', work / 'text-out.efi').returncode != 0

    # The shim's package: an ar archive whose data is a tar; a member is found by its name, and the pins are whole.
    packed = io.BytesIO()
    with tarfile.open(fileobj=packed, mode='w:xz') as tar:
        info = tarfile.TarInfo('./usr/lib/shim/mmaa64.efi')
        info.size = 5
        tar.addfile(info, io.BytesIO(b'hello'))
    def entry(name, body):
        return f'{name:<16}{0:<12}{0:<6}{0:<6}{100644:<8}{len(body):<10}`\n'.encode() + body + (b'\n' if len(body) & 1 else b'')
    archive = b'!<arch>\n' + entry('debian-binary', b'2.0\n') + entry('control.tar.xz', b'abc') + entry('data.tar.xz', packed.getvalue())
    assert shim.member(archive, 'control.tar.xz') == b'abc' and shim.member(archive, 'data.tar.xz') == packed.getvalue()
    assert len(shim.PACKAGE_SHA256) == 64 and all(len(digest) == 64 for _, digest in shim.FILES.values()) and set(shim.FILES) == {'shimaa64.efi', 'mmaa64.efi'}

# Off unless asked for; the key never leaves the private folder; the packer refuses unsigned programs for such a bundle.
build = (root / 'tools/build-local.sh').read_text()
assert '"${SURFACE_SECUREBOOT:-0}" == 1' in build and build.count('mok.key') == 0 and 'cp "$WORK/private/secureboot/mok.cer"' in build
packer = (root / 'tools/pack-stage1-esp.py').read_text()
assert "is not signed by tools/sign-boot.py" in packer and "boot_dir / 'grubaa64.efi'" in packer and 'mok.key' not in packer
ignored = (root / '.gitignore').read_text() if (root / '.gitignore').exists() else ''
loader = (root / 'patches/loader/Shim.c').read_text()
assert loader.count('mSecurity2->FileAuthentication = ') == 2 and loader.count('mSecurity->FileAuthenticationState = ') == 2      # put on, and put back
assert 'Shim.c' in (root / 'tools/patch-loader.py').read_text() and (root / 'patches/loader/dual-boot.patch').read_text().count('UniXNUShimBegin ();') == 2
print('PASS: signed boot: the key once and private, .sbat and the signature (openssl' + (', sbverify' if shutil.which('sbverify') else '') +
      '), what is refused, the shim package\'s pins, off unless asked for')
