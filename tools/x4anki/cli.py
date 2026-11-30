import argparse
import json
import pathlib
import sys

from .converter import Collection, ConversionError, convert, convert_tsv
from .format import validate


def main():
    p = argparse.ArgumentParser(description='X4 Anki offline conversion tools')
    sub = p.add_subparsers(dest='command', required=True)
    i = sub.add_parser('inspect')
    i.add_argument('--input', required=True)
    i.add_argument('--report', required=True)
    c = sub.add_parser('convert')
    c.add_argument('--input', required=True)
    c.add_argument('--mapping', required=True)
    c.add_argument('--output', required=True)
    c.add_argument('--previous-manifest')
    c.add_argument('--report', required=True)
    w = sub.add_parser('words', help='Build a deck from a tab-separated word list (for example, AI output)')
    w.add_argument('--input', required=True, help='UTF-8 TSV with the language header row')
    w.add_argument('--language', required=True, choices=('ja', 'en'))
    w.add_argument('--deck-id', required=True, help='lowercase letters, digits, - or _')
    w.add_argument('--title', required=True)
    w.add_argument('--output', required=True)
    w.add_argument('--previous-manifest', help='manifest.json of the deck being updated')
    w.add_argument('--font', help='e.g. English_24.epdfont: refuse characters the device font lacks')
    w.add_argument('--report', required=True)
    v = sub.add_parser('validate')
    v.add_argument('--deck', required=True)
    v.add_argument('--font', help='Korean fork EPDF v1 font file; checks every display codepoint')
    args = p.parse_args()
    try:
        if args.command == 'inspect':
            with Collection(args.input) as collection:
                result = collection.inspect()
        elif args.command == 'convert':
            result = convert(args.input, json.loads(pathlib.Path(args.mapping).read_text(encoding='utf-8-sig')), args.output, args.previous_manifest)
        elif args.command == 'words':
            result = convert_tsv(args.input, args.language, args.deck_id, args.title, args.output,
                                 args.previous_manifest, args.font)
        else:
            result = validate(args.deck, args.font)
        if hasattr(args, 'report'):
            path = pathlib.Path(args.report)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps({k: v for k, v in result.items() if k not in ('warnings', 'errors')}, ensure_ascii=True))
    except ConversionError as e:
        pathlib.Path(args.report).parent.mkdir(parents=True, exist_ok=True)
        pathlib.Path(args.report).write_text(json.dumps(e.report, ensure_ascii=False, indent=2), encoding='utf-8')
        print(str(e), file=sys.stderr)
        sys.exit(1)
    except (ValueError, OSError, KeyError) as e:
        print(f'Error: {e}', file=sys.stderr)
        sys.exit(1)
