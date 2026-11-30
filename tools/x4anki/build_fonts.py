"""Build native SD faces: Japanese 24/30/36pt, or the English 12/24/30/36pt set."""
import argparse
import importlib.util
from pathlib import Path
import struct

# English decks show English words with Korean meanings: Latin, Hangul and punctuation.
# Ranges the source font lacks are dropped by the converter.
ENGLISH_RANGES = [
    '0x0180,0x024F',  # Latin Extended-B
    '0x0250,0x02FF',  # IPA and spacing modifiers
    '0x1E00,0x1EFF',  # Latin Extended Additional
    '0x2100,0x214F',  # letterlike symbols
    '0x1100,0x11FF',  # Hangul Jamo
    '0x3000,0x303F',  # CJK symbols and punctuation
    '0x3130,0x318F',  # Hangul compatibility Jamo
    '0xAC00,0xD7A3',  # Hangul syllables
    '0xFF01,0xFF5E',  # fullwidth ASCII forms
]


def load_converter():
    script = Path(__file__).resolve().parents[2] / 'lib/EpdFont/scripts/ttf_to_epdfont.py'
    spec = importlib.util.spec_from_file_location('epdconvert', script)
    convert = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(convert)
    return convert


def static_source(source, output, weight):
    """Variable fonts default to their first instance (Thin for Noto Sans KR); pin a weight."""
    from fontTools.ttLib import TTFont
    font = TTFont(source)
    if 'fvar' not in font:
        return source
    from fontTools.varLib.instancer import instantiateVariableFont
    pinned = output / f'source-wght{weight}.ttf'
    instantiateVariableFont(font, {'wght': weight}).save(pinned)
    return pinned


def japanese_ranges(reference):
    data = reference.read_bytes()
    magic, version, bits, _, _, _, _, _, count, glyphs, intervals, _, _ = struct.unpack_from('<IHBBBBBB5I', data)
    if magic != 0x46445045 or version != 1 or bits != 0 or not 0 < count <= 10000 or not glyphs:
        raise SystemExit('Unsupported reference font')
    ranges = []
    for i in range(count):
        first, last, _ = struct.unpack_from('<3I', data, intervals + i * 12)
        ranges.append(f'{first},{last}')
    return ranges


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--language', choices=('ja', 'en'), default='ja')
    p.add_argument('--source', type=Path, required=True,
                   help='ja: NotoSansCJKjp-Regular.otf; en: Noto Sans KR (static or variable)')
    p.add_argument('--reference', type=Path, help='ja only: existing Japanese_12.epdfont')
    p.add_argument('--weight', type=int, default=400, help='en: weight for a variable source')
    p.add_argument('--output', type=Path, required=True, help='New empty output folder')
    args = p.parse_args()
    if args.language == 'ja' and not args.reference:
        raise SystemExit('--reference is required for Japanese')
    args.output.mkdir(parents=True, exist_ok=False)
    convert = load_converter()
    if args.language == 'ja':
        name, sizes, ranges, source = 'Japanese', (24, 30, 36), japanese_ranges(args.reference), args.source
    else:
        name, sizes, ranges = 'English', (12, 24, 30, 36), ENGLISH_RANGES
        source = static_source(args.source, args.output, args.weight)
    for size in sizes:
        dest = args.output / f'{name}_{size}.epdfont'
        convert.convert_ttf_to_epdfont([str(source)], name, size, str(dest), ranges)
        print(f'PASS: native {name} {size}pt generated', flush=True)
    if source != args.source:
        Path(source).unlink()


if __name__ == '__main__':
    main()
