"""Prepare private inputs and stage the tag workflow's downloadable files."""

import argparse
from collections import defaultdict
import hashlib
from importlib.metadata import version
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from zipfile import ZipFile
import zlib

from packages.packager.build_contracts import load_font_build_config
from packages.packager.font_converter.profile_config import _load_profile
from packages.packager.incremental_tasks import developer_workspace_root
from packages.packager.apply import read_obb_index_bytes
from packages.packager.release_lock import verify_external_attestation
from packages.packager.release_verify import LOCALIZATION_FILES, UPDATE_ARCHIVE


def git(root, *args):
    return subprocess.check_output(['git', *args], cwd=root, encoding='utf-8').strip()


def checkout_identity(root, *, prepared=False):
    tag = os.environ['GITHUB_REF_NAME']
    if not tag.startswith(('v', 'sorceryfonthook-final-')) or re.search(r'[<>:"/\\|?*]', tag) or tag.endswith('.'):
        raise ValueError(f'标签无法用作发布版本文件名：{tag}')
    if os.environ['GITHUB_REF'] != 'refs/tags/' + tag:
        raise ValueError('需要版本标签推送')
    if not (root / '.git').is_dir() or Path(git(root, 'rev-parse', '--show-toplevel')).resolve() != root:
        raise ValueError('请从独立 Git checkout 根目录运行')
    commit = git(root, 'rev-parse', 'HEAD')
    for ref in [os.environ['GITHUB_REF'], os.environ['GITHUB_SHA']]:
        if git(root, 'rev-parse', '--verify', ref + '^{commit}') != commit:
            raise ValueError(f'checkout 与推送的标签提交不一致：{ref}')
    if git(root, 'status', '--porcelain', '--untracked-files=no' if prepared else '--untracked-files=all'):
        raise ValueError('标签 checkout 中存在源码改动或额外文件')
    return tag, commit


def prepare(root, tag):
    game = developer_workspace_root(root)
    if game != root.parent or set(game.iterdir()) != {root}:
        raise ValueError('game_root 应为本次作业的空目录，仅包含标签 checkout')
    if sys.version_info[:2] != (3, 11):
        raise ValueError('SFH_RELEASE_PYTHON 需要 Python 3.11')
    for requirement in (root / 'requirements-font-converter.txt').read_text().splitlines():
        name, expected = requirement.split('==')
        if version(name) != expected:
            raise ValueError(f'字体依赖版本应为 {requirement}')
    inputs = Path(os.environ['SFH_RELEASE_INPUTS']).resolve(strict=True) / tag
    generator = Path(os.environ['SFH_MSDF_ATLAS_GEN']).resolve(strict=True)
    tool = root / '.generated/tools/msdf-atlas-gen/msdf-atlas-gen.exe'
    tool.parent.mkdir(parents=True)
    shutil.copyfile(generator, tool)
    subprocess.run([tool, '-version'], check=True)
    original = inputs / 'game'
    for name in ('Sorcery!.exe', 'zlib1.dll', 'objc2.dll', 'pthreadVC2.dll'):
        shutil.copyfile(original / name, game / name)
    fights = Path('Localization/Sorcery1/FightScenes')
    (game / fights).mkdir(parents=True)
    for name in ('elvin_extract.csv.json', 'assassin_extract.csv.json'):
        shutil.copyfile(original / fights / name, game / fights / name)
    container_count, member_count = _prepare_obbs(root, original, game)
    config = load_font_build_config(root / 'config/font-build.toml')
    profiles = root / config.profile_root
    shared = profiles.parent / 'font-shared'
    shared.mkdir(parents=True, exist_ok=True)
    shared_names = set()
    font_count = 0
    for name in (
        'characters.txt', '7000+symbols.txt', 'template-characters.txt',
        '京華老宋体GB.ttf', 'FrexSansGB-Bold.ttf', 'ChillDuanHeiSongPro_Regular.otf',
        'SorceryFallbackSymbols.ttf',
    ):
        shared_names.add(name)
        dest = shared / name
        if dest.is_file():
            continue
        candidates = (inputs / 'font-shared' / name, *(
            inputs / 'font-profiles' / profile / name for profile in config.release_profiles
        ))
        source = next((path for path in candidates if path.is_file()), None)
        if source is not None:
            shutil.copyfile(source, dest)
            font_count += 1
    for profile in config.release_profiles:
        target = profiles / profile
        target.mkdir(parents=True, exist_ok=True)
        for file in (inputs / 'font-profiles' / profile).glob('*'):
            dest = target / file.name
            if (file.name in shared_names or dest.exists() or not file.is_file()
                or (file.name != 'font-converter.ini' and file.suffix.lower() not in ('.font', '.ttf', '.otf'))):
                continue
            shutil.copyfile(file, dest)
            font_count += 1
        _load_profile(target)
    print(f'已准备 {container_count} 个 OBB、{member_count} 份原文和 {font_count} 份字体输入。')


def _prepare_obbs(root, original, game):
    registry = json.loads((root / 'config/paratranz-registry.json').read_bytes())
    documents = defaultdict(set)
    for document in registry['documents']:
        if 'derived_main' in document:
            documents[document['container']].update((document['derived_main'], document['derived_inkcontent']))
        else:
            documents[document['container']].add(document['relative_path'])
    member_count = 0
    for container in registry['containers']:
        name = container['source_obb']
        archive = game / name
        shutil.copyfile(original / name, archive)
        data = archive.read_bytes()
        if hashlib.sha256(data).hexdigest() != container['source_obb_sha256']:
            raise ValueError(f'原版 OBB 与标签 registry 不符：{name}')
        index = {entry.name: entry for entry in read_obb_index_bytes(data)}
        for member in sorted(documents[container['id']]):
            entry = index[member]
            content = data[entry.data_offset:entry.data_offset + entry.packed_size]
            if entry.packed_size != entry.original_size:
                content = zlib.decompress(content)
            target = root / 'localization/source' / container['source_tree'] / member
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open('xb') as output:
                output.write(content)
            member_count += 1
    return len(registry['containers']), member_count


def prepare_locale(root):
    game = root.parent
    if set(game.iterdir()) != {root}:
        raise ValueError('请在独立的空作业目录下检出项目，再运行 prepare-locale')
    inputs = Path(os.environ['SFH_RELEASE_INPUTS']).resolve(strict=True)
    tag = os.environ.get('SFH_LOCALE_INPUTS_TAG')
    if tag:
        inputs = inputs / tag
    elif (inputs / 'latest').is_dir():
        inputs = inputs / 'latest'
    else:
        candidates = [p for p in inputs.iterdir() if (p / 'game').is_dir()]
        if not candidates:
            raise ValueError('未找到含 game 子目录的发布输入')
        inputs = max(candidates, key=lambda p: (p.stat().st_mtime_ns, p.name))
    for name in ('Sorcery!.exe', 'zlib1.dll'):
        shutil.copyfile(inputs / 'game' / name, game / name)
    containers, members = _prepare_obbs(root, inputs / 'game', game)
    print(f'已准备 {containers} 个 OBB 和 {members} 份原文。')


def stage(root, tag, commit):
    package = root / '.generated/release-package'
    delivery = root.parent / 'delivery'
    delivery.mkdir()
    prefix = 'SorceryFontHook-' + tag
    archive = delivery / (prefix + '.zip')
    update = delivery / (prefix + '-LocaleUpdate.zip')
    evidence = delivery / (prefix + '.attestation.json')
    shutil.copyfile(package / 'SorceryFontHook.zip', archive)
    shutil.copyfile(package / UPDATE_ARCHIVE, update)
    shutil.copyfile(package / 'SorceryFontHook.attestation.json', evidence)
    verified = verify_external_attestation(archive, package / 'SorceryFontHook/release.lock.json', evidence)
    fonts = load_font_build_config(root / 'config/font-build.toml')
    with ZipFile(archive) as player_zip:
        for profile in fonts.release_profiles:
            name = _load_profile(root / fonts.profile_root / profile).output_name
            for extension in ('.font', '.ktx'):
                player_zip.getinfo(f'SorceryFontHook/mods/fonts/distance/{name}{extension}')
    with ZipFile(update) as locale_zip:
        locale_zip.getinfo('update.manifest.json')
        for name in LOCALIZATION_FILES:
            locale_zip.getinfo(f'localization/{name}')
    (delivery / 'SHA256SUMS.txt').write_bytes(f'{verified["zip"]["sha256"]}  {archive.name}\n'.encode())
    (delivery / 'version.json').write_text(json.dumps({
        'tag': tag, 'commit': commit, 'zip': archive.name, 'sha256': verified['zip']['sha256'],
        'locale_update': update.name,
    }, indent=2) + '\n', encoding='utf-8')
    with Path(os.environ['GITHUB_OUTPUT']).open('a', encoding='utf-8') as output:
        print(f'directory={delivery.as_posix()}', file=output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('prepare', 'prepare-locale', 'stage'))
    command = parser.parse_args().command
    root = Path.cwd().resolve()
    if command == 'prepare-locale':
        prepare_locale(root)
        return
    tag, commit = checkout_identity(root, prepared=command == 'stage')
    if command == 'prepare':
        prepare(root, tag)
    else:
        stage(root, tag, commit)


if __name__ == '__main__':
    main()
