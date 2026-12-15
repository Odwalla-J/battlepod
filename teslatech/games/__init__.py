"""Each game TeslaTech runs: its settings and seats for the console's match
setup, how the console runs a match of it, and how a pod starts it.
Games without one yet can be chosen (their splash shows) but not set up."""
from . import rp4

ADAPTERS = {rp4.GAME_ID: rp4}


def adapter(gid):
    return ADAPTERS.get(gid)
