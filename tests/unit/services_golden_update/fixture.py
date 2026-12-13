"""Sign real MCUboot-shaped fixtures; no fake signature validator in tests."""
import hashlib
import pathlib
import struct
import sys
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
key = serialization.load_pem_private_key(pathlib.Path(sys.argv[1]).read_bytes(), None)
public = key.public_key().public_bytes(serialization.Encoding.DER,
                                     serialization.PublicFormat.SubjectPublicKeyInfo)
def image(vector):
    body = struct.pack('<II', 0x20010000, vector) + bytes(range(248))
    header = struct.pack('<IIHHIIBBHII', 0x96f3b83d, 0, 32, 0, len(body), 0,
                         1, 0, 0, 1, 0)
    signed = header + body
    digest = hashlib.sha256(signed).digest()
    sig = key.sign(signed, ec.ECDSA(hashes.SHA256()))
    tlvs = b''.join(struct.pack('<BBH', t, 0, len(v)) + v for t, v in
                    [(0x10, digest), (1, hashlib.sha256(public).digest()), (0x22, sig)])
    return signed + struct.pack('<HH', 0x6907, len(tlvs) + 4) + tlvs
# Simulator flash base is zero; Golden begins at 0x180000.
text = ''
for name, vector in [('valid', 0x180021), ('flight_link', 0x10021),
                     ('tail_vector', 0x180121), ('arm_vector', 0x180020)]:
    data = image(vector)
    text += 'static const unsigned char ' + name + '[] = {' + ','.join(map(str, data)) + '};\n'
pathlib.Path(sys.argv[2]).write_text(text)
