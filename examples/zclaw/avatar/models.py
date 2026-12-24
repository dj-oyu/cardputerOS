"""Prepare verified speech assets under build/voice. Never run package scripts."""
from pathlib import Path
import hashlib
import json
import subprocess
import tarfile

root = Path("build/voice")
root.mkdir(parents=True, exist_ok=True)


def fetch(url, path, digest):
    path.parent.mkdir(exist_ok=True, parents=True)
    if not path.exists() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        subprocess.run(["curl","-fsSL","--retry","2","--max-time","120",url,"-o",path],check=True)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Bad digest for {path}")
    print("OK", path, flush=True)


archive = root/"chibi.tgz"
fetch("https://registry.npmjs.org/chibi-runtime/-/chibi-runtime-0.4.0.tgz", archive,
      "d39b1d90da62be2758ad262d095db26f05b0bda6ee5a9a08460fbe96a56c8a53")
with tarfile.open(archive) as package:
    package.extractall(root, filter="data")
catalog = (root/"package/js/catalog.mjs").read_text()
entries = json.JSONDecoder().raw_decode(catalog.split("export default ")[1])[0]["models"]
for model in entries:
    if model["name"] not in ("chibi-yomi", "chibi-asr", "chibi-tts"):
        continue
    for data in model["files"]:
        if data["type"] in ("int4", "words"):
            fetch(f"https://huggingface.co/{model['repository']}/resolve/{model['revision']}/{data['file']}",
                  root/model["name"]/data["file"],data["sha256"])
