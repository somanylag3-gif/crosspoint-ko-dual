"""Compare the real C++ scheduler executable against pinned py-fsrs 6.3.2."""
import datetime
import math
import pathlib
import random
import subprocess
import sys

from fsrs import Card, Rating, Scheduler

binary = str(pathlib.Path(sys.argv[1]).resolve())
scheduler = Scheduler(learning_steps=(), relearning_steps=(), enable_fuzzing=False)
epoch = datetime.datetime(2000, 1, 1, tzinfo=datetime.timezone.utc)
checked = 0
for seed in range(30):
    randomizer = random.Random(seed)
    card = Card()
    today = 1000
    inputs, expected = [], []
    for step in range(150):
        if today > 73048:
            break
        rating = randomizer.choice([Rating.Again, Rating.Good, Rating.Good])
        inputs.append(f'{today} {rating.value}')
        card, _ = scheduler.review_card(card, rating, review_datetime=epoch + datetime.timedelta(days=today))
        expected.append((card.stability, card.difficulty, (card.due - epoch).days))
        if randomizer.random() < 0.35:
            pass  # Same-day recheck.
        elif randomizer.random() < 0.2:
            today += 1
        else:
            today = (card.due - epoch).days + randomizer.randint(0, 5)
    run = subprocess.run([binary, 'vectors'], input='\n'.join(inputs), text=True, capture_output=True, check=True)
    actual = run.stdout.splitlines()
    assert len(actual) == len(expected)
    for line, (s, d, due) in zip(actual, expected):
        cs, cd, cday, reviews, lapses = line.split()
        assert math.isclose(float(cs), s, rel_tol=1e-10), (cs, s)
        assert math.isclose(float(cd), d, rel_tol=1e-10), (cd, d)
        assert int(cday) == due, (cday, due)
        checked += 1
print(f'PASS: {checked} C++ reviews match py-fsrs 6.3.2, no intraday steps/fuzz, retention 0.9')
