"""section.py BUILD-PONG-ATH11K.PY OBJECT...: the build's own step that moves all variables of an object into one section."""
import runpy, sys
from pathlib import Path
own = runpy.run_path(sys.argv[1])['own_section']
for name in sys.argv[2:]: own(Path(name))
