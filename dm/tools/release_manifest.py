#!/usr/bin/env python3
"""release_manifest.py: writes a release's manifest from the unsigned APK, the source archive and the NPU support APK. The signed APK's hash and the signing
certificate are added after signing (.github/workflows/release.yml): signing leaves every entry as it is."""
import argparse
import hashlib
import json
import re
import subprocess
import tarfile
import zipfile


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def badging(text):
    """Package, version code and SDK levels from `aapt2 dump badging`"""
    def find(pattern):
        match = re.search(pattern, text, re.MULTILINE)
        if not match:
            raise ValueError(f'aapt2 badging has no {pattern}')
        return match.group(1)
    return {'package': find(r"^package: name='([^']+)'"), 'version_code': int(find(r"versionCode='(\d+)'")),
            'min_sdk': int(find(r"^(?:minSdkVersion|sdkVersion):'(\d+)'")), 'target_sdk': int(find(r"^targetSdkVersion:'(\d+)'"))}


def packaged(apk):
    """The hash of every asset and native library, and the games the APK has a host for"""
    with zipfile.ZipFile(apk) as z:
        hashes = {n: sha256(z.read(n)) for n in sorted(z.namelist()) if n.startswith(('assets/', 'lib/'))}
    hosts = sorted(m.group(1) for n in hashes if (m := re.fullmatch(r'lib/arm64-v8a/libnxhost_(\w+)\.so', n)))
    return hashes, hosts


def manifest(args, app, support):
    hashes, hosts = packaged(args.apk)
    with open(args.source, 'rb') as f:
        source = sha256(f.read())
    with tarfile.open(args.source) as tar:
        entries = sum(not m.isdir() for m in tar.getmembers())
    with open(args.npu, 'rb') as f:
        npu = f.read()
    return {'tag': args.tag,
            'optional_npu': {'package': support['package'], 'version_code': support['version_code'], 'url': args.npu_url, 'size': len(npu), 'apk_sha256': sha256(npu)},
            'snapshot_commit': args.commit, 'source_tree': args.tree, 'release_package': app['package'], 'version': args.tag[1:],
            'version_code': app['version_code'], 'source_archive_sha256': source, 'archived_source_entries': entries, 'min_sdk': app['min_sdk'],
            'target_sdk': app['target_sdk'], 'lsfg': True, 'hosts': hosts, 'packaged_input_hashes': hashes}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('apk', 'source', 'npu', 'npu-url', 'tag', 'commit', 'tree', 'aapt2', 'out'):
        parser.add_argument('--' + name, required=True)
    args = parser.parse_args(argv)
    dump = lambda apk: badging(subprocess.run([args.aapt2, 'dump', 'badging', apk], check=True, capture_output=True, text=True).stdout)
    with open(args.out, 'w') as f:
        json.dump(manifest(args, dump(args.apk), dump(args.npu)), f, indent=2)
        f.write('\n')


if __name__ == '__main__':
    main()
