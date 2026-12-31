"""Sign real MCUboot-shaped fixtures; no fake signature validator in tests."""
import hashlib
import pathlib
import struct
import sys
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

PROT, SEC_CNT, DEPENDENCY = 0x6908, 0x50, 0x40
key = serialization.load_pem_private_key(pathlib.Path(sys.argv[1]).read_bytes(), None)
stranger = ec.generate_private_key(ec.SECP256R1())


def key_hash(signer):
    public = signer.public_key().public_bytes(serialization.Encoding.DER,
                                              serialization.PublicFormat.SubjectPublicKeyInfo)
    return hashlib.sha256(public).digest()


def tlv(kind, value):
    return struct.pack('<BBH', kind, 0, len(value)) + value


def protect(records, magic=PROT):
    return struct.pack('<HH', magic, len(records) + 4) + records


def negative_number(signed):
    """A good signature, without the zero that keeps a number positive."""
    while True:
        numbers = decode_dss_signature(key.sign(signed, ec.ECDSA(hashes.SHA256())))
        octets = [number.to_bytes((number.bit_length() + 7) // 8, 'big') for number in numbers]
        if any(number[0] & 0x80 for number in octets):
            encoded = b''.join(bytes([2, len(number)]) + number for number in octets)
            return bytes([0x30, len(encoded)]) + encoded


def image(vector=0x180021, *, load=0, flags=0, protected=b'', protected_size=None, signer=key,
          claimed=key, digest=None, order='hks', edit=lambda signature, _: signature, extra=b''):
    """order: which unsigned records follow, h(ash), k(ey) and s(ignature)."""
    body = struct.pack('<II', 0x20010000, vector) + bytes(range(248))
    size = len(protected) if protected_size is None else protected_size
    header = struct.pack('<IIHHIIBBHII', 0x96f3b83d, load, 32, size, len(body), flags,
                         1, 0, 0, 1, 0)
    signed = header + body + protected
    signature = edit(signer.sign(signed, ec.ECDSA(hashes.SHA256())), signed)
    records = {'h': tlv(0x10, digest or hashlib.sha256(signed).digest()),
               'k': tlv(1, key_hash(claimed)),
               's': tlv(0x22, signature)}
    tlvs = b''.join(records[name] for name in order)
    return signed + struct.pack('<HH', 0x6907, len(tlvs) + 4) + tlvs + extra


counter = tlv(SEC_CNT, bytes(4))
# Simulator flash base is zero; Golden begins at 0x180000.
images = {
    'valid': image(), 'flight_link': image(0x10021), 'tail_vector': image(0x180121),
    'arm_vector': image(0x180020), 'protected_counter': image(protected=protect(counter)),
}
# Every one is signed for what it is, so only the named defect can refuse it.
EBADMSG, EACCES, EILSEQ = 'EBADMSG', 'EACCES', 'EILSEQ'
refused = {
    'non-bootable flag': (image(flags=0x10), EBADMSG),
    'encrypted flag': (image(flags=0x4), EBADMSG),
    'load address': (image(load=0x20000000), EBADMSG),
    'protected size past the image': (image(protected_size=0xfff0), EBADMSG),
    'protected size without records': (image(protected_size=2, protected=b'xx'), EBADMSG),
    'protected magic': (image(protected=protect(counter, 0x6907)), EBADMSG),
    'protected dependency': (image(protected=protect(tlv(DEPENDENCY, bytes(4)))), EBADMSG),
    'protected counter length': (image(protected=protect(tlv(SEC_CNT, bytes(8)))), EBADMSG),
    'protected record cut short': (image(protected=protect(counter + b'xx')), EBADMSG),
    'another key': (image(signer=stranger, claimed=stranger), EACCES),
    'another key under our name': (image(signer=stranger), EACCES),
    'our key under another name': (image(claimed=stranger), EACCES),
    'hash of something else': (image(digest=bytes(32)), EILSEQ),
    'no hash': (image(order='ks'), EBADMSG),
    'no key': (image(order='hs'), EBADMSG),
    'no signature': (image(order='hk'), EBADMSG),
    'two hashes': (image(order='hhks'), EBADMSG),
    'two signatures': (image(order='hkss'), EBADMSG),
    'bytes after the records': (image(extra=bytes(8)), EBADMSG),
    'signature cut short': (image(edit=lambda signature, _: signature[:-1]), EBADMSG),
    'negative number in the signature': (image(edit=lambda _, signed: negative_number(signed)),
                                         EBADMSG),
    'signature with a tail': (image(edit=lambda signature, _: (signature + b'\1')[:72]
                                    if len(signature) < 72 else signature[:-1]), EBADMSG),
}
text = ''
for name, data in images.items():
    text += 'static const unsigned char ' + name + '[] = {' + ','.join(map(str, data)) + '};\n'
text += 'static const struct {const char *name; int error; size_t size;\n'
text += 'unsigned char data[640];} refused[] = {\n'
for name, (data, error) in refused.items():
    text += '{"' + name + '", -' + error + ', ' + str(len(data)) + ', {' + \
        ','.join(map(str, data)) + '}},\n'
text += '};\n'
pathlib.Path(sys.argv[2]).write_text(text)
