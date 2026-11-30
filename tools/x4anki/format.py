"""Portable v1: LE headers, fixed index, five length-prefixed UTF-8 fields."""
import hashlib
import json
import pathlib
import struct

HEADER = struct.Struct('<8sII')
INDEX = struct.Struct('<QII')  # original card id, byte offset, record length
LENGTH = struct.Struct('<H')
MAGIC = b'X4ANKI1\0'
FIELDS = ('word', 'reading', 'meaning', 'example', 'translation')
LANGUAGES = ('ja', 'en')
# English cards have no reading; their example translation is optional.
OPTIONAL = {'ja': (), 'en': ('reading', 'translation')}
MAX_RECORD = 8192


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(65536), b''):
            h.update(block)
    return h.hexdigest()


def encode(card, language='ja'):
    result = bytearray()
    for name in FIELDS:
        data = card[name].encode('utf-8')
        if (not data and name not in OPTIONAL[language]) or len(data) > 65535:
            raise ValueError(f'invalid length: {name}')
        result.extend(LENGTH.pack(len(data)))
        result.extend(data)
    if len(result) > MAX_RECORD:
        raise ValueError('card exceeds 8192 bytes')
    return result


def decode(data, language='ja'):
    if len(data) > MAX_RECORD:
        raise ValueError('oversized record')
    result, offset = {}, 0
    for name in FIELDS:
        if offset + 2 > len(data):
            raise ValueError('truncated field length')
        size, = LENGTH.unpack_from(data, offset)
        offset += 2
        if (not size and name not in OPTIONAL[language]) or offset + size > len(data):
            raise ValueError('truncated or empty field')
        result[name] = data[offset:offset + size].decode('utf-8', errors='strict')
        offset += size
    if offset != len(data):
        raise ValueError('trailing record bytes')
    return result


def font_codepoints(path):
    """Read the actual Korean fork's EPDF v1 intervals, not upstream cpfont."""
    with pathlib.Path(path).open('rb') as f:
        header = f.read(32)
        if len(header) != 32:
            raise ValueError('truncated EPDF font')
        magic, version, two_bit, reserved, advance, ascender, descender, reserved2, intervals, glyphs, interval_offset, glyph_offset, bitmap_offset = struct.unpack('<IHBBBbbBIIIII', header)
        if magic != 0x46445045 or version != 1 or not advance or intervals > 10000 or glyphs > 150000:
            raise ValueError('unsupported EPDF font')
        size = pathlib.Path(path).stat().st_size
        if interval_offset < 32 or interval_offset + intervals * 12 > size or glyph_offset + glyphs * 16 > size or bitmap_offset > size:
            raise ValueError('font outside bounds')
        result, previous = set(), -1
        f.seek(interval_offset)
        for _ in range(intervals):
            first, last, offset = struct.unpack('<III', f.read(12))
            if first > last or first <= previous or offset + last - first >= glyphs or last > 0x10ffff:
                raise ValueError('invalid font interval')
            result.update(range(first, last + 1))
            previous = last
        return result


def validate(folder, font=None):
    folder = pathlib.Path(folder)
    m = json.loads((folder / 'manifest.json').read_text(encoding='utf-8'))
    import re
    if not re.fullmatch(r'[a-z0-9][a-z0-9_-]{0,63}', m['deck_id']):
        raise ValueError('unsafe deck_id')
    if m['format_version'] != 1 or m['record_schema'] != 1 or m['encoding'] != 'UTF-8':
        raise ValueError('unsupported format')
    language = m.get('language', 'ja')
    if language not in LANGUAGES:
        raise ValueError('unsupported language')
    if not isinstance(m.get('title'), str) or not 0 < len(m['title'].encode('utf-8')) < 193:
        raise ValueError('invalid title length')
    for name, key in [('cards.idx', 'index_sha256'), ('cards.dat', 'content_sha256')]:
        if sha256(folder / name) != m[key]:
            raise ValueError(f'checksum mismatch: {name}')
    count = m['card_count']
    if not isinstance(count, int) or not 0 < count <= 1000000:
        raise ValueError('invalid card count')
    if (folder / 'cards.idx').stat().st_size != HEADER.size + count * INDEX.size:
        raise ValueError('invalid index size')
    ids, expected_offset, chars, previous_id = set(), 0, set(), 0
    with (folder / 'cards.idx').open('rb') as idx, (folder / 'cards.dat').open('rb') as dat:
        if HEADER.unpack(idx.read(HEADER.size)) != (MAGIC, 1, count):
            raise ValueError('invalid index header')
        for _ in range(count):
            cid, offset, length = INDEX.unpack(idx.read(INDEX.size))
            if cid <= previous_id or cid in ids or offset != expected_offset or not 10 <= length <= MAX_RECORD:
                raise ValueError('invalid index entry')
            previous_id = cid
            ids.add(cid)
            dat.seek(offset)
            data = dat.read(length)
            if len(data) != length:
                raise ValueError('record outside data file')
            card = decode(data, language)
            for value in card.values():
                chars.update(value)
                if any(ord(c) < 32 or ord(c) == 127 for c in value) or any(s in value.lower() for s in ('<script', '<ruby', '[anki:tts', '[sound:')):
                    raise ValueError('unsafe display content')
            expected_offset += length
        if expected_offset != dat.seek(0, 2):
            raise ValueError('unindexed data')
    result = {'deck_id': m['deck_id'], 'language': language, 'card_count': count, 'unique_characters': len(chars)}
    if font:
        available = font_codepoints(font)
        missing = sorted(ord(c) for c in chars if ord(c) not in available)
        result['font_sha256'] = sha256(font)
        result['missing_codepoints'] = [f'U+{cp:04X}' for cp in missing]
        if missing:
            raise ValueError('font missing codepoints: ' + ', '.join(result['missing_codepoints']))
    return result
