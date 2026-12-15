import sys
from pathlib import Path

NEW_TRAINING = Path(__file__).resolve().parents[1]
B_FIT = NEW_TRAINING / "B_fit"
for _p in (NEW_TRAINING, B_FIT):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))
