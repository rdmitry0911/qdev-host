"""Keep control-double tests' configuration locks in a temporary directory."""
import tempfile
from pathlib import Path

def isolate(module):
    temporary = tempfile.TemporaryDirectory(prefix="pve-control-config-")
    module.CONF_DIR = Path(temporary.name)
    return temporary
