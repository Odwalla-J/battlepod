"""Each game TeslaTech runs: its settings and seats for the console's match
setup, how the console runs a match of it, and how a pod starts it.
Games without one yet can be chosen (their splash shows) but not set up."""
from . import bt3, mw4, redplanet, rp4

ADAPTERS = {m.GAME_ID: m for m in (redplanet, rp4, bt3, mw4.firestorm, mw4.ultimate)}


def adapter(gid):
    return ADAPTERS.get(gid)
