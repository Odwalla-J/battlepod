"""TeslaTech: the pod centre's software (docs/TESLATECH-DESIGN.md).

The libraries it brings with it (Pillow) are in vendor/, put there by
tools/vendor.py; they come first on the path."""
import os
import sys

_vendor = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vendor")
# (built for the bundled Python 3.13; another Python uses its own)
if sys.version_info[:2] == (3, 13) and os.path.isdir(_vendor) and _vendor not in sys.path:
    sys.path.insert(0, _vendor)
