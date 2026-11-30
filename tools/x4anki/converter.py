import collections
import hashlib
from html.parser import HTMLParser
import json
import pathlib
import re
import sqlite3
import tempfile
import zipfile

from .format import FIELDS, HEADER, INDEX, LANGUAGES, MAGIC, OPTIONAL, encode, sha256, validate


class Node:
    def __init__(self, tag='', attrs=()):
        self.tag, self.attrs, self.children = tag, dict(attrs), []

    def find(self, cls):
        found = []
        for child in self.children:
            if isinstance(child, Node):
                if cls in child.attrs.get('class', '').split():
                    found.append(child)
                found.extend(child.find(cls))
        return found

    def text(self):
        if self.tag in ('rt', 'rp', 'script', 'style', 'audio', 'video'):
            return ''
        return ''.join(c.text() if isinstance(c, Node) else c for c in self.children)


class Parser(HTMLParser):
    def __init__(self, text):
        super().__init__(convert_charrefs=True)
        self.root = Node()
        self.stack = [self.root]
        # TTS blocks often duplicate the visible Japanese sentence.
        text = re.sub(r'\[anki:tts\b[^\]]*\].*?\[/anki:tts\]', '', text, flags=re.S | re.I)
        text = re.sub(r'\[sound:[^\]]*\]', '', text, flags=re.I)
        self.feed(text)
        self.close()

    def handle_starttag(self, tag, attrs):
        if tag in ('br', 'hr'):
            self.stack[-1].children.append('\n')
            return
        node = Node(tag, attrs)
        self.stack[-1].children.append(node)
        if tag not in ('img', 'input', 'meta', 'link', 'wbr', 'source'):
            self.stack.append(node)

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        self.handle_endtag(tag)

    def handle_endtag(self, tag):
        for i in range(len(self.stack) - 1, 0, -1):
            if self.stack[i].tag == tag:
                if tag in ('p', 'div', 'li'):
                    self.stack[i].children.append('\n')
                del self.stack[i:]
                return

    def handle_data(self, data):
        self.stack[-1].children.append(data)


def clean(text):
    result = ' '.join(Parser(text).root.text().split())
    if any(ord(c) < 32 for c in result):
        raise ValueError('control character')
    return result


def example_pair(html):
    pairs = []
    for item in Parser(html).root.find('example_item'):
        jp, ko = item.find('origin'), item.find('translate')
        if len(jp) == 1 and len(ko) == 1:
            a, b = ' '.join(jp[0].text().split()), ' '.join(ko[0].text().split())
            if a and b:
                pairs.append((a, b))
    if not pairs:
        raise ValueError('no complete example_item origin/translate pair')
    return pairs[0], len(pairs)


def kana_only(word):
    return bool(word) and all('\u3041' <= c <= '\u3096' or '\u30a1' <= c <= '\u30fa' or c in 'ー・ 〜～()（）' for c in word)


class Collection:
    def __init__(self, path):
        self.path = pathlib.Path(path)

    def __enter__(self):
        self.temp = tempfile.TemporaryDirectory(prefix='x4anki-')
        try:
            with zipfile.ZipFile(self.path) as z:
                if sum(i.file_size for i in z.infolist()) > 512 * 1024 * 1024:
                    raise ValueError('archive too large')
                for i in z.infolist():
                    if '\\' in i.filename or pathlib.PurePosixPath(i.filename).is_absolute() or '..' in pathlib.PurePosixPath(i.filename).parts:
                        raise ValueError('unsafe archive path')
                entries = [i for i in z.infolist() if i.filename == 'collection.anki2']
                if len(entries) != 1:
                    raise ValueError('unsupported APKG: expected one legacy collection.anki2')
                dest = pathlib.Path(self.temp.name) / 'collection.sqlite'
                dest.write_bytes(z.read(entries[0]))
            self.db = sqlite3.connect(dest.as_uri() + '?mode=ro', uri=True)
            if self.db.execute('pragma quick_check').fetchone()[0] != 'ok':
                raise ValueError('corrupt collection')
            self.models = json.loads(self.db.execute('select models from col').fetchone()[0])
            return self
        except BaseException:
            self.temp.cleanup()
            raise

    def __exit__(self, *args):
        self.db.close()
        self.temp.cleanup()

    def inspect(self):
        return {'file': self.path.name, 'sha256': sha256(self.path),
                'cards': self.db.execute('select count(*) from cards').fetchone()[0],
                'notes': self.db.execute('select count(*) from notes').fetchone()[0],
                'models': [{'id': k, 'name': v['name'], 'fields': [f['name'] for f in v['flds']]} for k, v in self.models.items()]}


def next_revision(output, deck_id, language, id_scheme, previous):
    if pathlib.Path(output).exists():
        raise ValueError('output exists; use a fresh staging directory')
    if not previous:
        return 1
    old = json.loads(pathlib.Path(previous).read_text(encoding='utf-8'))
    if old['deck_id'] != deck_id:
        raise ValueError('previous deck_id mismatch')
    if old.get('language', 'ja') != language:
        raise ValueError('previous deck language mismatch')
    # APKG card IDs and word-derived IDs never match; switching would orphan all progress.
    if old.get('id_scheme', 'anki') != id_scheme:
        raise ValueError('previous deck uses a different card ID source (APKG vs word list)')
    return old['revision'] + 1


def convert(source, mapping, output, previous=None):
    output = pathlib.Path(output)
    revision = next_revision(output, mapping['deck_id'], 'ja', 'anki', previous)
    records, errors, chars, warnings = [], [], set(), []
    counts = collections.Counter()
    with Collection(source) as collection:
        report = collection.inspect()
        for cid, nid, mid, flds in collection.db.execute('select c.id,n.id,n.mid,n.flds from cards c join notes n on n.id=c.nid order by c.id'):
            try:
                model = collection.models[str(mid)]
                fields = dict(zip([f['name'] for f in model['flds']], flds.split('\x1f')))
                card = {name: clean(fields[mapping['fields'][name]]) for name in ('word', 'reading', 'meaning')}
                if not card['reading'] and mapping.get('kana_reading_fallback') and kana_only(card['word']):
                    card['reading'] = card['word']
                    warnings.append({'card_id': str(cid), 'reason': 'kana word used as reading'})
                pair, pair_count = example_pair(fields[mapping['fields']['examples']])
                card['example'], card['translation'] = pair
                data = encode(card, 'ja')
                for text in card.values():
                    chars.update(text)
                counts[card['word']] += 1
                records.append((cid, data))
            except (ValueError, KeyError) as e:
                errors.append({'card_id': str(cid), 'note_id': str(nid), 'error': str(e)})
    report.update({'output_cards': len(records), 'errors': errors, 'warnings': warnings,
                   'duplicate_word_cards_preserved': sum(n - 1 for n in counts.values()),
                   'example_policy': 'first complete origin/translate pair in source order'})
    if errors or len(records) != report['cards']:
        raise ConversionError(report)
    publish(records, chars, report, output, {'deck_id': mapping['deck_id'], 'title': mapping['title'],
                                             'revision': revision, 'language': 'ja', 'id_scheme': 'anki'})
    return report


def publish(records, chars, report, output, meta, font=None):
    output = pathlib.Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.x4anki-', dir=output.parent) as temp:
        staging = pathlib.Path(temp) / 'deck'
        staging.mkdir()
        with (staging / 'cards.idx').open('wb') as idx, (staging / 'cards.dat').open('wb') as dat:
            idx.write(HEADER.pack(MAGIC, 1, len(records)))
            for cid, data in records:
                idx.write(INDEX.pack(cid, dat.tell(), len(data)))
                dat.write(data)
        manifest = {'format_version': 1, 'record_schema': 1, 'deck_id': meta['deck_id'],
                    'title': meta['title'], 'revision': meta['revision'], 'language': meta['language'],
                    'id_scheme': meta['id_scheme'],
                    'card_count': len(records), 'encoding': 'UTF-8', 'source_sha256': report['sha256'],
                    'index_sha256': sha256(staging / 'cards.idx'), 'content_sha256': sha256(staging / 'cards.dat'),
                    'font_requirements': 'external-cjk' if meta['language'] == 'ja' else 'external-english',
                    'converter_version': '0.2.0'}
        (staging / 'manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
        (staging / 'codepoints.txt').write_text('\n'.join(f'U+{ord(c):04X}' for c in sorted(chars)), encoding='ascii')
        (staging / 'conversion-report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
        validate(staging, font)
        staging.rename(output)


# Word-list columns per language. The header row is required; AI output is checked, not trusted.
TSV_COLUMNS = {'ja': ('word', 'reading', 'meaning', 'example', 'translation'),
               'en': ('word', 'meaning', 'example', 'translation')}


def word_id(language, word, reading):
    # Stable when meanings/examples are regenerated, so saved progress follows the word.
    digest = hashlib.sha256(f'{language}\t{word}\t{reading}'.encode('utf-8')).digest()
    return int.from_bytes(digest[:8], 'little') & ((1 << 63) - 1) or 1


def convert_tsv(source, language, deck_id, title, output, previous=None, font=None):
    if language not in LANGUAGES:
        raise ValueError('language must be ja or en')
    output = pathlib.Path(output)
    revision = next_revision(output, deck_id, language, 'word-sha256', previous)
    columns = TSV_COLUMNS[language]
    lines = pathlib.Path(source).read_text(encoding='utf-8-sig').splitlines()
    # Skip blank lines and code fences pasted from a chat answer.
    rows = [(n, line) for n, line in enumerate(lines, 1) if line.strip() and not line.strip().startswith('```')]
    if not rows or tuple(c.strip().lower() for c in rows[0][1].split('\t')) != columns:
        raise ValueError('first line must be the header: ' + ' <TAB> '.join(columns))
    records, errors, chars, seen = {}, [], set(), {}
    for n, line in rows[1:]:
        try:
            values = [' '.join(v.split()) for v in line.split('\t')]
            if len(values) == len(columns) - 1 and 'translation' in OPTIONAL[language]:
                values.append('')
            if len(values) != len(columns):
                raise ValueError(f'expected {len(columns)} tab-separated columns, got {len(values)}')
            if any(s in v.lower() for v in values for s in ('<', '[sound:', '[anki:')):
                raise ValueError('markup is not allowed')
            card = dict.fromkeys(FIELDS, '')
            card.update(zip(columns, values))
            key = (card['word'], card['reading'])
            if key in seen:
                raise ValueError(f'duplicate word (first on line {seen[key]})')
            seen[key] = n
            cid = word_id(language, *key)
            if cid in records:
                raise ValueError('card id collision; change the word text')
            records[cid] = encode(card, language)
            for text in card.values():
                chars.update(text)
        except ValueError as e:
            errors.append({'line': n, 'error': str(e)})
    report = {'file': pathlib.Path(source).name, 'sha256': sha256(source), 'language': language,
              'cards': len(rows) - 1, 'output_cards': len(records), 'errors': errors}
    if errors or not records:
        raise ConversionError(report)
    publish(sorted(records.items()), chars, report, output,
            {'deck_id': deck_id, 'title': title, 'revision': revision, 'language': language,
             'id_scheme': 'word-sha256'}, font)
    return report


class ConversionError(ValueError):
    def __init__(self, report):
        super().__init__(f"{len(report['errors'])} cards failed; no deck published")
        self.report = report
