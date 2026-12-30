#!/usr/bin/env python3
"""このプラグインが頼っている OBS 側の作りが、指定した版の OBS でも変わっていないかを調べる。

python3 tests/check_obs_compat.py versions        調べる版（最新の正式版と、それより新しいベータ・RC）を JSON で出す
python3 tests/check_obs_compat.py check <OBSのソース> [--report report.md]
                                                  変化があれば終了コード 1、調べる環境の不備なら 2

OBS にはフィルタ画面を拡張する公式の仕組みが無いため、画面の部品名などの非公式な作りに頼っている。
頼る箇所を増やしたら、ここにも確認を足すこと。
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OBS_URL = 'https://github.com/obsproject/obs-studio.git'


def versions():
    out = subprocess.run(['git', 'ls-remote', '--tags', '--refs', OBS_URL], check=True, capture_output=True, text=True)
    stable, pre = [], []
    for name in re.findall(r'refs/tags/(\S+)', out.stdout):
        m = re.fullmatch(r'(\d+)\.(\d+)\.(\d+)(?:-(beta|rc)(\d+))?', name)
        if not m:
            continue
        base = tuple(map(int, m.group(1, 2, 3)))
        if m[4]:
            pre.append((base, m[4], int(m[5]), name))
        else:
            stable.append((base, name))
    latest = max(stable)
    newer = [p for p in pre if p[0] > latest[0]]
    return [latest[1]] + ([max(newer)[3]] if newer else [])


class Checker:
    def __init__(self, source):
        self.source = Path(source).resolve()
        self.results = []  # (結果, 項目, プラグイン側の場所, 説明)

    def read(self, *candidates):
        for name in candidates:
            path = self.source / name
            if path.is_file():
                return path.read_text(encoding='utf-8', errors='replace')
        return None

    def expect(self, ok, title, where, detail):
        self.results.append(('ok' if ok else 'ng', title, where, '' if ok else detail))

    def pattern(self, text, regex, title, where, detail):
        self.expect(text is not None and re.search(regex, text) is not None, title, where,
                    detail if text is not None else 'ファイルが見つからない（移動または改名）')

    def dialog(self):
        where = '`src/crop-bar.cpp` の `CropBar::install`'
        ui = self.read('frontend/forms/OBSBasicFilters.ui')
        names, parents = {}, {}
        if ui is not None:
            def walk(node, parent):
                name = node.get('name') if node.tag in ('widget', 'layout') else None
                if name:
                    names[name] = node.get('class')
                    parents[name] = parent
                for child in node:
                    walk(child, name or parent)
            walk(ET.fromstring(ui), None)
        missing = 'ファイルが見つからない（移動または改名）' if ui is None else None
        self.expect(names.get('OBSBasicFilters') == 'QDialog', 'フィルタ画面 OBSBasicFilters',
                    '`src/plugin-main.cpp` の `DialogWatcher`', missing or f"今は {names.get('OBSBasicFilters')}")
        self.expect(names.get('propertiesLayout') == 'QVBoxLayout', '設定欄のレイアウト propertiesLayout（QVBoxLayout）',
                    where, missing or f"今は {names.get('propertiesLayout')}")
        self.expect(names.get('effectFilters') in ('FocusList', 'QListWidget'), 'フィルタ一覧 effectFilters（QListWidget）',
                    where, missing or f"今は {names.get('effectFilters')}")
        self.pattern(self.read('frontend/dialogs/OBSBasicFilters.hpp'), r'class\s+OBSBasicFilters\s*:\s*public\s+QDialog',
                     'クラス OBSBasicFilters', where, 'クラス名か継承元が変わった')
        if names.get('effectFilters') == 'FocusList':
            self.pattern(self.read('frontend/components/FocusList.hpp'), r'class\s+FocusList\s*:\s*public\s+QListWidget',
                         'FocusList が QListWidget を継承', where, '継承元が変わった')

        code = self.read('frontend/dialogs/OBSBasicFilters.cpp')
        self.pattern(code, r'setData\(\s*Qt::UserRole\s*,\s*QVariant::fromValue\(\s*filter\s*\)\s*\)',
                     '一覧の項目が UserRole に OBSSource を持つ', '`src/crop-bar.cpp` の `sourceOf`', '項目への入れ方が変わった')
        self.pattern(code, r'propertiesLayout->addWidget\(\s*view\s*\)', '数値欄が propertiesLayout に入る', where,
                     '数値欄の置き場所が変わった')
        self.pattern(code, r'"update_properties"', '数値欄が update_properties で作り直される',
                     '`src/crop-bar.cpp` の `writeSettings`', '数値を書き込んでも画面に反映されないおそれがある')

    def crop(self):
        code = self.read('plugins/obs-filters/crop-filter.c')
        self.pattern(code, r'\.id\s*=\s*"crop_filter"', 'クロップのフィルタ ID crop_filter', '`src/crop-bar.cpp` の `isCropFilter`',
                     'ID が変わった')
        for key in ('relative', 'left', 'top', 'right', 'bottom', 'cx', 'cy'):
            self.pattern(code, rf'obs_data_get_\w+\(settings,\s*"{key}"\)', f'クロップの設定項目 {key}',
                         '`src/crop-bar.cpp` の `readSettings` / `writeSettings`', '項目名が変わった')

    def layout(self):
        where = '`cmake/windows/helpers.cmake`'
        code = self.read('frontend/plugin-manager/PluginModuleLoader_Windows.cpp')
        self.pattern(code, r'"obs-studio/plugins/%module%"', 'Windows の置き場所 ProgramData/obs-studio/plugins/<名前>/', where,
                     '置き場所が変わった')
        self.pattern(code, r'default:\s*\{\s*dataPath\.append\("/data"\)', '翻訳の置き場所 data/', where, '置き場所が変わった')

    def compile(self):
        libobs = self.source / 'libobs'
        api = self.source / 'frontend/api'
        if not (libobs / 'obs.h').is_file() or not (api / 'obs-frontend-api.h').is_file():
            self.expect(False, 'OBS のヘッダー', '`src/`', 'libobs/obs.h か frontend/api/obs-frontend-api.h が見つからない')
            return
        qt = subprocess.run(['pkg-config', '--cflags', 'Qt6Widgets'], check=True, capture_output=True, text=True)
        with tempfile.TemporaryDirectory() as work:
            # OBS のビルド時に作られるヘッダーの代わり。値はコンパイルの確認には影響しない
            Path(work, 'obsconfig.h').write_text(
                '#pragma once\n#define OBS_DATA_PATH ""\n#define OBS_PLUGIN_PATH ""\n#define OBS_PLUGIN_DESTINATION ""\n'
                '#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n')
            size = Path(work, 'size.cpp')
            size.write_text('#include <obs.hpp>\nstatic_assert(sizeof(OBSSource) == sizeof(obs_source_t *));\n')
            for path in [*sorted((ROOT / 'src').glob('*.cpp')), size]:
                run = subprocess.run(
                    ['g++', '-std=c++17', '-fsyntax-only', '-fPIC', '-DPLUGIN_VERSION="check"', f'-I{work}', f'-I{libobs}',
                     f'-I{api}', *qt.stdout.split(), str(path)], capture_output=True, text=True)
                deprecated = [l for l in run.stderr.splitlines()
                              if '-Wdeprecated-declarations' in l and str(ROOT / 'src') in l]
                errors = [l for l in run.stderr.splitlines() if 'error:' in l]
                title = 'OBSSource の中身がポインタ 1 つ' if path == size else f'src/{path.name} のコンパイル'
                where = '`src/crop-bar.cpp` の `sourceOf`' if path == size else f'`src/{path.name}`'
                # OBS のヘッダーの中から外部ライブラリが見つからないのは、OBS の変化ではなく調べる環境の不備
                lacking = [e for e in errors if 'No such file or directory' in e and e.startswith(str(self.source))]
                if lacking:
                    print(f'調べる環境に必要なライブラリがありません: {lacking[0]}', file=sys.stderr)
                    sys.exit(2)
                if run.returncode:
                    detail = errors[0] if errors else run.stderr.strip()[-300:]
                elif deprecated:
                    detail = '廃止予定の関数を使っている: ' + deprecated[0]
                else:
                    detail = ''
                self.expect(not detail, title, where, detail.replace(str(ROOT) + '/', '').replace(str(self.source) + '/', ''))

    def report(self):
        def cell(text):
            return text.replace('|', '\\|').replace('\n', ' ')
        bad = [r for r in self.results if r[0] != 'ok']
        lines = []
        if bad:
            lines += ['変わっていた箇所', '', '| 項目 | 直す場所 | 内容 |', '| --- | --- | --- |']
            lines += [f'| {cell(t)} | {cell(w)} | {cell(d)} |' for _, t, w, d in bad]
        else:
            lines.append('頼っている箇所に変化はありません。')
        lines += ['', f'<details><summary>問題の無かった項目（{len(self.results) - len(bad)}）</summary>', '']
        lines += [f'- {t}' for r, t, _, _ in self.results if r == 'ok']
        lines += ['', '</details>', '']
        return '\n'.join(lines), not bad


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('versions')
    check = sub.add_parser('check')
    check.add_argument('source')
    check.add_argument('--report')
    args = parser.parse_args()
    if args.command == 'versions':
        print(json.dumps(versions()))
        return 0
    checker = Checker(args.source)
    if not checker.source.is_dir():
        parser.error(f'{checker.source} がありません')
    checker.dialog()
    checker.crop()
    checker.layout()
    checker.compile()
    text, ok = checker.report()
    print(text)
    if args.report:
        Path(args.report).write_text(text, encoding='utf-8')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
