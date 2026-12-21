"""Stage the public CA bundle outside the repository. Requires cryptography."""
import argparse
import hashlib
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives.serialization import Encoding

# https://curl.se/ca/cacert-2026-12-03.pem.sha256
digest = "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12"
parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("dest", type=Path)
parser.add_argument("--sha256", default=digest, help="published digest for an updated bundle")
args = parser.parse_args()
data = args.source.read_bytes()
if hashlib.sha256(data).hexdigest() != args.sha256.lower():
    parser.error("CA bundle SHA-256 mismatch")
certs = x509.load_pem_x509_certificates(data)
# The embedded TLS configuration omits SHA-1. Drop incompatible legacy
# self-signatures here so guest parsing can require a fully valid bundle.
selected = [c for c in certs if c.signature_hash_algorithm and
            c.signature_hash_algorithm.name in ("sha256", "sha384", "sha512")]
if not selected:
    parser.error("No compatible CA certificates")
args.dest.parent.mkdir(parents=True, exist_ok=True)
tmp = args.dest.with_suffix(".new")
tmp.write_bytes(b"".join(c.public_bytes(Encoding.PEM) for c in selected))
tmp.replace(args.dest)
print(f"Staged {len(selected)}/{len(certs)} CA certificates in {args.dest}")
