#!/usr/bin/env python3
"""Apply the local product strings and their GRIT translations."""

import json
import sys
import xml.etree.ElementTree as xml
from collections import Counter
from pathlib import Path
from xml.sax.saxutils import escape

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'helium-chromium' / 'utils'))
from i18n_apply import get_parent_grd, parse_xtb_paths
from name_substitution_utils import add_grit_to_path, compute_fp, get_parser


def replace_content(node, markup, expected_placeholders):
    content = xml.fromstring(f'<content>{markup}</content>')
    placeholders = Counter(child.get('name') for child in content)
    if any(child.tag != 'ph' for child in content) or placeholders != expected_placeholders:
        raise ValueError(f"incorrect GRIT placeholders for {node.get('name') or node.get('id')}")
    node.text = content.text
    node[:] = list(content)


def apply_strings(custom_dir, chromium_dir):
    name = (custom_dir / 'product_name.txt').read_text(encoding='utf-8').strip()
    if not name or '\n' in name:
        raise ValueError('product_name.txt must contain one product name')
    entries = json.loads((custom_dir / 'strings.json').read_text(encoding='utf-8'))
    add_grit_to_path(chromium_dir)

    catalogs = {}
    originals = {}
    locales = {}

    def load(path):
        if path not in catalogs:
            catalogs[path] = xml.parse(path, get_parser()).getroot()
            originals[path] = xml.tostring(catalogs[path], encoding='utf-8', xml_declaration=True)
        return catalogs[path]

    for entry in entries:
        path = chromium_dir / entry['file']
        message_id = entry['id']
        section = f"{entry['section']}/" if 'section' in entry else ''
        matches = load(path).findall(f".//{section}message[@name='{message_id}']")
        if len(matches) != 1:
            raise ValueError(f'{path}: expected one {message_id}, found {len(matches)}')
        message, = matches
        placeholders = Counter(child.get('name') for child in message.findall('ph'))
        replace_content(message, entry['en'].replace('{name}', escape(name)), placeholders)

        if 'fr' not in entry:
            continue
        translation_id = compute_fp(message)
        parent = get_parent_grd(chromium_dir, entry['file'])
        if parent not in locales:
            locales[parent] = parse_xtb_paths(parent)
        for language in ('fr', 'fr-CA'):
            root = load(locales[parent][language])
            translation = root.find(f"./translation[@id='{translation_id}']")
            if translation is None:
                translation = xml.SubElement(root, 'translation', id=translation_id)
                translation.tail = '\n'
            replace_content(translation, entry.get(language, entry['fr']).replace('{name}', escape(name)),
                            placeholders)

    for path, catalog in catalogs.items():
        content = xml.tostring(catalog, encoding='utf-8', xml_declaration=True)
        if content != originals[path]:
            path.write_bytes(content)


def apply_webui_links(chromium_dir):
    """Move localized internal links and their resource IDs to ph://."""
    old_scheme, new_scheme = 'helium://', 'ph://'
    catalogs = ('chrome/app', 'components', 'ui/strings')
    translation_sets = (
        'chrome/app/resources/generated_resources_*.xtb',
        'components/strings/components_*strings_*.xtb',
        'ui/strings/translations/ui_strings_*.xtb',
    )
    updates = {}
    ids = {}
    for directory in catalogs:
        for path in (chromium_dir / directory).glob('*.grd*'):
            original = path.read_text(encoding='utf-8')
            updated = original.replace(old_scheme, new_scheme)
            if new_scheme not in updated:
                continue
            if updated != original:
                updates[path] = updated
            for message in xml.fromstring(updated, get_parser()).iter('message'):
                markup = xml.tostring(message, encoding='unicode')
                if new_scheme in markup:
                    previous = xml.fromstring(markup.replace(new_scheme, old_scheme))
                    old_id, new_id = compute_fp(previous), compute_fp(message)
                    if old_id != new_id:
                        ids[old_id] = new_id

    for pattern in translation_sets:
        for path in chromium_dir.glob(pattern):
            original = path.read_text(encoding='utf-8')
            updated = original.replace(old_scheme, new_scheme)
            for old_id, new_id in ids.items():
                old_attribute = f'<translation id="{old_id}"'
                new_attribute = f'<translation id="{new_id}"'
                if old_attribute in updated and new_attribute in updated:
                    raise ValueError(f'{path}: duplicate WebUI translation ID {new_id}')
                updated = updated.replace(old_attribute, new_attribute)
            if updated != original:
                updates[path] = updated

    for path, content in updates.items():
        path.write_text(content, encoding='utf-8')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('Usage: apply_custom_strings.py CUSTOM_DIR CHROMIUM_DIR')
    try:
        custom_dir, chromium_dir = (Path(arg).resolve() for arg in sys.argv[1:])
        apply_strings(custom_dir, chromium_dir)
        apply_webui_links(chromium_dir)
    except (OSError, ValueError, KeyError, xml.ParseError) as error:
        sys.exit(f'Custom branding: {error}')
