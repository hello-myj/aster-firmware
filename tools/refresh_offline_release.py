"""Replace only offline SD assets on an existing firmware release.

Run after publish_release.py. The old assets remain available until every new
file has been staged and its GitHub digest verified. Never move the tag.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import zipfile


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return 'sha256:' + hashlib.sha256(data).hexdigest()


def api(method, endpoint, **fields):
    cmd = ['gh', 'api', '--method', method, 'repos/{owner}/{repo}/releases/' + endpoint]
    if fields:
        cmd += ['--input', '-']
    raw = subprocess.check_output(cmd, input=json.dumps(fields).encode() if fields else None)
    return json.loads(raw) if raw else None


def inspect_zip(path, arch, record):
    folder = 'aster/apps/aster.store/.v0/'
    with zipfile.ZipFile(path) as z:
        require(z.testzip() is None, 'Corrupt SD archive')
        require(z.read('SD-OFFLINE.md') == (path.parent / 'SD-OFFLINE.md').read_bytes(),
                'Packaged instructions differ')
        for font in Path('resources/fonts').glob('ui_*.cpfont'):
            require(z.read('aster/fonts/' + font.name) == font.read_bytes(), 'Font mismatch')
        installed = json.loads(z.read(folder + 'manifest.json'))
        data = z.read(folder + 'package.ast')
        off, size = struct.unpack_from('<II', data, 12)
        app = json.loads(data[off:off + size])
        require(app['id'] == installed['id'] == 'aster.store' and app['target_id'] == arch
                and app['version'] == installed['version'] == record['store_version']
                and installed['aot'] == 1 and not installed.get('aot_skip')
                and z.read('aster/apps/aster.store/.active0'), 'Wrong Store or inactive slot')
        for offset, name in [(20, 'app.wasm'), (28, 'app.aot'), (40, 'icon.bin')]:
            i, n = struct.unpack_from('<II', data, offset)
            require(n and z.read(folder + name) == data[i:i+n], 'Store payload mismatch')


def refresh():
    out = Path('release-output')
    manifest = json.loads((out / 'release-manifest.json').read_bytes())
    tag = manifest['tag']
    require(re.fullmatch(r'firmware-v[0-9]+\.[0-9]+\.[0-9]+', tag), 'Unexpected tag')
    old = subprocess.check_output(['git', 'show', os.environ['PREVIOUS_COMMIT'] + ':release/manifest.json'])
    before = json.loads(old)
    for key in ('tag', 'abi', 'source_revision', 'boards'):
        require(manifest[key] == before[key], 'Only offline assets may change')
    require(set(manifest['offline_sd']) == {'riscv', 'xtensa'}, 'Expected both architectures')
    names = []
    for arch, record in manifest['offline_sd'].items():
        name = record['file']
        require(name == before['offline_sd'][arch]['file'] == f'aster-sd-{tag[10:]}-{arch}.zip',
                'Unexpected SD filename')
        path = out / name
        require(sha(path.read_bytes()) == 'sha256:' + record['sha256']
                and path.stat().st_size == record['bytes'], 'SD metadata mismatch')
        inspect_zip(path, arch, record)
        names.append(name)
    names += ['SD-OFFLINE.md', 'release-manifest.json', 'SHA256SUMS.txt']
    release = api('GET', 'tags/' + tag)
    require(not release.get('immutable') and not release['draft'] and not release['prerelease'],
            'Expected an editable, published release')
    original = {a['name']: a for a in release['assets']}
    for board in manifest['boards'].values():
        require(original[board['file']]['digest'] == 'sha256:' + board['sha256'],
                'Published firmware differs')
    expected = {name: sha((out / name).read_bytes()) for name in names}
    if all(original[n]['digest'] == expected[n] for n in names):
        print('Already current')
        return
    require(original['release-manifest.json']['digest'] == sha(old), 'Release changed since checkout')
    for item in before['assets']:
        require(original[item['file']]['digest'] == 'sha256:' + item['sha256'],
                'An existing asset changed unexpectedly')
    notes = Path('release/NOTES.md').read_text(encoding='utf8')
    prefix = 'sd-' + os.environ['GITHUB_RUN_ID'] + '-' + os.environ['GITHUB_RUN_ATTEMPT'] + '-'
    def assets():
        return {a['name']: a for a in api('GET', str(release['id']))['assets']}
    def rename(asset, new):
        api('PATCH', 'assets/' + str(asset['id']), name=new)
    def remove(asset):
        api('DELETE', 'assets/' + str(asset['id']))
    renamed = []
    try:
        with tempfile.TemporaryDirectory() as tmp:
            for name in names:
                file = Path(tmp) / (prefix + name)
                shutil.copyfile(out / name, file)
                subprocess.run(['gh', 'release', 'upload', tag, str(file)], check=True)
        staged = assets()
        for name in names:
            require(staged[name]['id'] == original[name]['id'] and
                    staged[prefix + name]['digest'] == expected[name], 'Staging verification failed')
        for name in names:
            rename(original[name], prefix + 'old-' + name)
            renamed.append(name)
            rename(staged[prefix + name], name)
        current = assets()
        require(all(current[n]['digest'] == expected[n] for n in names), 'Digest mismatch')
        api('PATCH', str(release['id']), body=notes)
    except Exception:
        current = assets()
        for name in reversed(renamed):
            if name in current and current[name]['id'] == staged[prefix + name]['id']:
                rename(current[name], prefix + name)
            rename(original[name], name)
        for name in names:
            extra = assets().get(prefix + name)
            if extra:
                remove(extra)
        raise
    for name in names:
        remove(original[name])
        print('Verified:', name, expected[name])


if __name__ == '__main__':
    refresh()
