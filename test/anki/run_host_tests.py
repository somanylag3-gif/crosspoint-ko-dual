"""Build/run the real Anki C++ code; Windows storage shim uses BCrypt SHA-256."""
import argparse
import os
import pathlib
import subprocess
import sys
import uuid

p = argparse.ArgumentParser()
p.add_argument('--compiler', required=True, help='clang++, g++, or zig executable')
p.add_argument('--zig', action='store_true')
p.add_argument('--arduino-json', help='ArduinoJson src folder (Windows storage test)')
p.add_argument('--deck-fixtures', help='folder containing the supplied converted 641/2898 decks')
args = p.parse_args()
repo = pathlib.Path(__file__).resolve().parents[2]
out = repo / 'build' / 'anki-tests'
out.mkdir(parents=True, exist_ok=True)
env = dict(os.environ)
if args.zig:
    env['ZIG_GLOBAL_CACHE_DIR'] = str(out / 'zig-cache')
    env['ZIG_LOCAL_CACHE_DIR'] = str(out / 'zig-local')
prefix = [str(pathlib.Path(args.compiler).resolve())] + (['c++'] if args.zig else [])
suffix = '.exe' if os.name == 'nt' else ''


def run(command, logfile):
    with (out / logfile).open('w', encoding='utf-8') as f:
        result = subprocess.run(list(map(str, command)), cwd=repo, env=env, stdout=f, stderr=subprocess.STDOUT)
    if result.returncode:
        print((out / logfile).read_text(encoding='utf-8', errors='replace')[-5000:])
        raise SystemExit(result.returncode)
    print(f'PASS: {logfile}')


core = out / ('anki-core' + suffix)
run(prefix + ['-std=c++20', '-O2', '-UNDEBUG', repo / 'src/anki/AnkiCore.cpp', repo / 'test/anki/AnkiCoreTest.cpp', '-o', core], 'core-build.log')
run([core], 'core-test.log')
run([sys.executable, repo / 'tools/x4anki/test_fsrs_reference.py', core], 'fsrs-reference.log')
run([sys.executable, '-m', 'unittest', 'discover', '-s', 'tools/x4anki/tests', '-v'], 'converter-tests.log')
if args.arduino_json and args.deck_fixtures:
    if os.name != 'nt':
        raise SystemExit('The storage SHA shim currently requires Windows BCrypt.')
    storage = out / 'anki-storage.exe'
    run(prefix + ['-std=c++20', '-O2', '-UNDEBUG', '-I' + str(repo / 'test/anki/stubs'),
                  '-I' + str(repo / 'lib/Memory'), '-I' + str(pathlib.Path(args.arduino_json).resolve()),
                  repo / 'src/anki/AnkiCore.cpp', repo / 'src/anki/AnkiStorage.cpp',
                  repo / 'test/anki/AnkiStorageTest.cpp', '-lbcrypt', '-o', storage], 'storage-build.log')
    sd = out / ('sd-' + uuid.uuid4().hex)
    assert out.resolve() in sd.resolve().parents
    english = out / ('english-' + uuid.uuid4().hex)
    words = out / 'english-words.tsv'
    words.write_text('word\tmeaning\texample\ttranslation\n'
                     'abandon\t버리다, 포기하다\tThey had to abandon the car.\t그들은 차를 버려야 했다.\n'
                     'resilient\t회복력 있는\tChildren are often resilient.\n'
                     'candid\t솔직한\tShe gave a candid answer.\t그녀는 솔직하게 답했다.\n', encoding='utf-8')
    sys.path.insert(0, str(repo))
    from tools.x4anki.converter import convert_tsv
    convert_tsv(words, 'en', 'english-test', 'English test', english)
    run([storage, sd, pathlib.Path(args.deck_fixtures).resolve(), english], 'storage-test.log')
    dual = out / 'anki-dual.exe'
    run(prefix + ['-std=c++20', '-O2', '-UNDEBUG', '-I' + str(repo / 'test/anki/stubs'),
                  '-I' + str(repo / 'lib/Memory'), '-I' + str(repo / 'lib/UnitLink'),
                  '-I' + str(pathlib.Path(args.arduino_json).resolve()),
                  repo / 'src/anki/AnkiCore.cpp', repo / 'src/anki/AnkiStorage.cpp',
                  repo / 'lib/UnitLink/UnitLinkSession.cpp', repo / 'test/anki/AnkiDualTest.cpp',
                  '-lbcrypt', '-o', dual], 'dual-build.log')
    run([dual, out / ('dual-sd-' + uuid.uuid4().hex), pathlib.Path(args.deck_fixtures).resolve()], 'dual-test.log')
    sync = out / 'anki-sync.exe'
    run(prefix + ['-std=c++20', '-O2', '-UNDEBUG', '-DANKI_SYNC_HOST_TEST', '-I' + str(repo / 'test/anki/stubs'),
                  '-I' + str(repo / 'lib/Memory'), '-I' + str(repo / 'lib/UnitLink'),
                  '-I' + str(pathlib.Path(args.arduino_json).resolve()),
                  repo / 'src/anki/AnkiCore.cpp', repo / 'src/anki/AnkiStorage.cpp', repo / 'src/anki/AnkiSync.cpp',
                  repo / 'lib/UnitLink/UnitLinkSession.cpp', repo / 'test/anki/AnkiSyncTest.cpp',
                  '-lbcrypt', '-o', sync], 'sync-build.log')
    run([sync, out / ('sync-sd-' + uuid.uuid4().hex), pathlib.Path(args.deck_fixtures).resolve()], 'sync-test.log')
