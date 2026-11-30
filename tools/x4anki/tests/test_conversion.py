import json
import pathlib
import shutil
import sqlite3
import tempfile
import unittest
import zipfile

from tools.x4anki.converter import (Collection, ConversionError, clean, convert, convert_tsv, example_pair,
                                    kana_only, word_id)
from tools.x4anki.format import HEADER, INDEX, decode, encode, sha256, validate


EXAMPLE = '<div class="example_item"><p class="origin"><ruby>漢字<rt>かんじ</rt></ruby><!--TTS-->[anki:tts lang=ja]漢字[/anki:tts]だ。</p><p class="translate">한자다.</p></div>'


class ConversionTests(unittest.TestCase):
    def test_plain_and_pair(self):
        self.assertEqual(clean('<script>bad()</script><b>뜻</b> &amp; [sound:a.mp3]'), '뜻 &')
        self.assertEqual(example_pair(EXAMPLE + EXAMPLE), (('漢字だ。', '한자다.'), 2))
        self.assertTrue(kana_only('アポ(イントメント)'))
        self.assertFalse(kana_only('漢字'))
        with self.assertRaises(ValueError):
            example_pair('<p class="origin">犬</p><p class="translate">개</p>')

    def test_record_bounds(self):
        card = dict.fromkeys(('word', 'reading', 'meaning', 'example', 'translation'), '가나漢字')
        data = encode(card)
        self.assertEqual(decode(data), card)
        for length in range(len(data)):
            with self.assertRaises((ValueError, UnicodeError)):
                decode(data[:length])
        with self.assertRaises(ValueError):
            decode(data + b'\0')

    def fixture(self, root):
        db = root / 'db.sqlite'
        c = sqlite3.connect(db)
        c.executescript('create table col(models text); create table notes(id integer,mid integer,flds text); create table cards(id integer,nid integer);')
        model = {'1': {'name': 'test', 'flds': [{'name': s} for s in ('word', 'reading', 'meaning', 'examples')]}}
        c.execute('insert into col values (?)', (json.dumps(model),))
        # Identical headwords and one note with two cards must all survive.
        c.execute('insert into notes values (1,1,?)', ('\x1f'.join(['犬', 'いぬ', '개', EXAMPLE]),))
        c.executemany('insert into cards values (?,1)', [(10,), (11,)])
        c.commit()
        c.close()
        apkg = root / 'test.apkg'
        with zipfile.ZipFile(apkg, 'w') as z:
            z.write(db, 'collection.anki2')
        return apkg, {'deck_id': 'test-deck', 'title': 'test', 'fields': dict(zip(('word', 'reading', 'meaning', 'examples'), ('word', 'reading', 'meaning', 'examples')))}

    def test_conversion_identity_atomicity_and_corruption(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            apkg, mapping = self.fixture(root)
            first, second = root / 'deck1', root / 'deck2'
            report = convert(apkg, mapping, first)
            self.assertEqual(report['output_cards'], 2)
            self.assertEqual(report['duplicate_word_cards_preserved'], 1)
            self.assertEqual(validate(first)['card_count'], 2)
            convert(apkg, mapping, second, first / 'manifest.json')
            self.assertEqual(sha256(first / 'cards.dat'), sha256(second / 'cards.dat'))
            self.assertEqual(sha256(first / 'cards.idx'), sha256(second / 'cards.idx'))
            with self.assertRaises(ValueError):
                convert(apkg, mapping, first)
            with (first / 'cards.dat').open('r+b') as f:
                f.write(b'bad')
            with self.assertRaises(ValueError):
                validate(first)
            mapping['fields']['reading'] = 'missing'
            with self.assertRaises(ConversionError) as error:
                convert(apkg, mapping, root / 'failed')
            self.assertEqual(len(error.exception.report['errors']), 2)
            self.assertFalse((root / 'failed').exists())

    def test_optional_fields_by_language(self):
        card = {'word': 'candid', 'reading': '', 'meaning': '솔직한', 'example': 'Be candid.', 'translation': ''}
        self.assertEqual(decode(encode(card, 'en'), 'en'), card)
        with self.assertRaises(ValueError):
            encode(card, 'ja')
        with self.assertRaises(ValueError):
            decode(encode(card, 'en'), 'ja')
        with self.assertRaises(ValueError):
            encode(dict(card, meaning=''), 'en')

    def words(self, root, name, text):
        path = root / name
        path.write_text(text, encoding='utf-8')
        return path

    def test_word_lists(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            en = self.words(root, 'en.tsv', '```tsv\nword\tmeaning\texample\ttranslation\n'
                            'candid\t솔직한\tShe was candid.\t그녀는 솔직했다.\nabandon\t버리다\tDo not abandon hope.\n```\n')
            report = convert_tsv(en, 'en', 'my-en', '영어', root / 'en')
            self.assertEqual(report['output_cards'], 2)
            self.assertEqual(validate(root / 'en')['language'], 'en')
            manifest = json.loads((root / 'en/manifest.json').read_text(encoding='utf-8'))
            self.assertEqual((manifest['language'], manifest['revision']), ('en', 1))
            # Regenerated meanings keep card IDs, so saved progress follows each word.
            en2 = self.words(root, 'en2.tsv', 'word\tmeaning\texample\ttranslation\n'
                             'abandon\t포기하다\tThey abandoned the plan.\t\ncandid\t솔직한\tA candid talk.\t\n')
            convert_tsv(en2, 'en', 'my-en', '영어', root / 'en2', root / 'en/manifest.json')
            ids = lambda d: sorted(INDEX.unpack_from((d / 'cards.idx').read_bytes(), HEADER.size + i * INDEX.size)[0]
                                   for i in range(2))
            self.assertEqual(ids(root / 'en'), ids(root / 'en2'))
            self.assertEqual(ids(root / 'en'), sorted(word_id('en', w, '') for w in ('candid', 'abandon')))
            with self.assertRaises(ValueError):
                convert_tsv(en2, 'ja', 'my-en', '영어', root / 'mixed', root / 'en/manifest.json')
            self.assertEqual(manifest['id_scheme'], 'word-sha256')
            ja = self.words(root, 'ja.tsv', 'word\treading\tmeaning\texample\ttranslation\n'
                            '顧みる\tかえりみる\t돌아보다\t過去を顧みる。\t과거를 돌아보다.\n')
            convert_tsv(ja, 'ja', 'my-ja', '일본어', root / 'ja')
            self.assertEqual(validate(root / 'ja')['language'], 'ja')
            # An APKG deck (no id_scheme) cannot be continued from a word list, or vice versa.
            legacy = json.loads((root / 'ja/manifest.json').read_text(encoding='utf-8'))
            legacy.pop('id_scheme')
            (root / 'legacy.json').write_text(json.dumps(legacy), encoding='utf-8')
            with self.assertRaises(ValueError):
                convert_tsv(ja, 'ja', 'my-ja', '일본어', root / 'ja2', root / 'legacy.json')
            self.assertFalse((root / 'ja2').exists())
            bad = {
                'header': 'word\tmeaning\n',
                'ja-missing-reading': 'word\treading\tmeaning\texample\ttranslation\n犬\t\t개\t犬だ。\t개다.\n',
                'columns': 'word\tmeaning\texample\ttranslation\ncandid\t솔직한\n',
                'duplicate': 'word\tmeaning\texample\ttranslation\nx\ty\tz.\n x \ty\tz.\n',
                'markup': 'word\tmeaning\texample\ttranslation\nx\t<b>y</b>\tz.\n',
            }
            for name, text in bad.items():
                language = 'ja' if name.startswith('ja') else 'en'
                with self.subTest(name), self.assertRaises(ValueError):
                    convert_tsv(self.words(root, name + '.tsv', text), language, 'bad', 'bad', root / ('out-' + name))
                self.assertFalse((root / ('out-' + name)).exists())

    def test_unsafe_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / 'bad.apkg'
            with zipfile.ZipFile(p, 'w') as z:
                z.writestr('../escape', 'bad')
            with self.assertRaises(ValueError):
                with Collection(p):
                    pass


if __name__ == '__main__':
    unittest.main()
