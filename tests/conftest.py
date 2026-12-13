"""Shared fixtures: import the real wlz.py as a module, without running main()."""
import importlib.util
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WLZ_PATH = os.path.join(REPO, "backend", "tools", "wlz.py")


def _load_wlz():
    spec = importlib.util.spec_from_file_location("wlz_under_test", WLZ_PATH)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


wlz = _load_wlz()
