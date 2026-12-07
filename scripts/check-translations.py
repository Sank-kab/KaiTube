#!/usr/bin/env python3
"""Validate full menu coverage, C++ ui()/tr() keys, XML @i18n references, and format placeholders for all locales."""
from pathlib import Path
import json
import re
import string
import sys
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
locales = ['en-US', 'it', 'fr', 'de', 'es', 'pt', 'ko']

# Matches newpipe::ui("...") or newpipe::tr("...") including adjacent concatenated string literals.
UI_CALL_RE = re.compile(
    r'newpipe::ui\s*\(\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\)'
)
TR_CALL_RE = re.compile(
    r'newpipe::tr\s*\(\s*((?:"(?:[^"\\]|\\.)*"\s*)+)(?:,|\))'
)
STR_LIT_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
FORBIDDEN_TOFU_CHARS = set('▶◀●✓✔✕★↑↓→←•—–−…·')


def find_tofu_chars(text):
    return sorted({ch for ch in text if ch in FORBIDDEN_TOFU_CHARS})


def flatten(value, prefix=''):
    result = {}
    for key, item in value.items():
        if isinstance(item, dict):
            result.update(flatten(item, prefix + key + '/'))
        else:
            result[prefix + key] = item
    return result


def fields(text):
    return [name for _, name, _, _ in string.Formatter().parse(text) if name is not None]


def decode_cpp_string_literals(expr):
    parts = []
    for m in STR_LIT_RE.finditer(expr):
        raw = m.group(1)
        parts.append(json.loads('"' + raw + '"'))
    return ''.join(parts)


def scan_cpp_keys():
    ui_keys = {}
    tr_keys = {}
    for folder in ('src', 'include'):
        base_dir = root / folder
        if not base_dir.exists():
            continue
        for path in sorted(base_dir.rglob('*')):
            if path.suffix not in ('.cpp', '.hpp', '.h', '.cc', '.cxx'):
                continue
            text = path.read_text(encoding='utf-8')
            rel = path.relative_to(root).as_posix()
            for m in UI_CALL_RE.finditer(text):
                key = decode_cpp_string_literals(m.group(1))
                ui_keys.setdefault(key, set()).add(rel)
            for m in TR_CALL_RE.finditer(text):
                key = decode_cpp_string_literals(m.group(1))
                tr_keys.setdefault(key, set()).add(rel)
    return ui_keys, tr_keys


def main():
    errors = []
    base = flatten(json.loads((root / 'resources/i18n/en-US/strings.json').read_text(encoding='utf-8')))
    extra = json.loads((root / 'resources/i18n/en-US/extra.json').read_text(encoding='utf-8'))

    for locale in locales:
        data = flatten(json.loads((root / f'resources/i18n/{locale}/strings.json').read_text(encoding='utf-8')))
        missing_str = sorted(base.keys() - data.keys())
        extra_str = sorted(data.keys() - base.keys())
        if missing_str:
            errors.append(f'{locale}/strings.json missing keys: {missing_str}')
        if extra_str:
            errors.append(f'{locale}/strings.json unexpected keys: {extra_str}')
        for key in sorted(base.keys() & data.keys()):
            value = data[key]
            if not isinstance(value, str) or not value:
                errors.append(f'{locale}/strings.json empty/non-string value for {key}')
            elif fields(value) != fields(base[key]):
                errors.append(
                    f'{locale}/strings.json placeholder mismatch for {key}: {fields(value)} != {fields(base[key])}'
                )
            elif find_tofu_chars(value):
                errors.append(
                    f'{locale}/strings.json contains tofu-prone symbol(s) {find_tofu_chars(value)} in {key}'
                )

        added = json.loads((root / f'resources/i18n/{locale}/extra.json').read_text(encoding='utf-8'))
        missing_ex = sorted(extra.keys() - added.keys())
        extra_ex = sorted(added.keys() - extra.keys())
        if missing_ex:
            errors.append(f'{locale}/extra.json missing keys: {missing_ex}')
        if extra_ex:
            errors.append(f'{locale}/extra.json unexpected keys: {extra_ex}')
        for key, value in added.items():
            if not isinstance(value, str) or not value:
                errors.append(f'{locale}/extra.json empty/non-string value for {key!r}')
            elif find_tofu_chars(value):
                errors.append(
                    f'{locale}/extra.json contains tofu-prone symbol(s) {find_tofu_chars(value)} in {key!r}'
                )

    for file in sorted((root / 'resources/xml').rglob('*.xml')):
        xml_text = file.read_text(encoding='utf-8')
        try:
            ET.fromstring(xml_text.replace('brls:', 'brls_'))
        except ET.ParseError as exc:
            errors.append(f'{file.relative_to(root).as_posix()}: invalid XML: {exc}')
        if find_tofu_chars(xml_text):
            errors.append(
                f'{file.relative_to(root).as_posix()}: contains tofu-prone symbol(s) {find_tofu_chars(xml_text)}'
            )
        for key in re.findall(r'@i18n/([^"\s]+)', xml_text):
            if key not in base:
                errors.append(f'{file.relative_to(root).as_posix()}: missing @i18n key {key!r}')

    ui_keys, tr_keys = scan_cpp_keys()
    for key in sorted(ui_keys):
        if key not in extra:
            files = ', '.join(sorted(ui_keys[key]))
            errors.append(f'Missing extra.json translation for newpipe::ui({key!r}) used in [{files}]')
    for key in sorted(tr_keys):
        if key not in base:
            files = ', '.join(sorted(tr_keys[key]))
            errors.append(f'Missing strings.json translation for newpipe::tr({key!r}) used in [{files}]')

    if errors:
        for err in errors:
            print('ERROR:', err, file=sys.stderr)
        print(f'Translation check FAILED with {len(errors)} error(s).', file=sys.stderr)
        sys.exit(1)

    print(
        f'Translations verified: {len(locales)} languages, '
        f'{len(base)} menu keys + {len(extra)} additional messages each '
        f'({len(ui_keys)} ui() keys & {len(tr_keys)} tr() keys checked in C++)'
    )


if __name__ == '__main__':
    main()
