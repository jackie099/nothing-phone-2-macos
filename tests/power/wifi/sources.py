"""sources.py SCRIPT LINUX LEGACY OUT: every file that the build of the driver makes from Linux and UniXNU, but nothing compiled."""
import runpy, subprocess, sys, types
script, linux, legacy, out = sys.argv[1:]
subprocess.check_output = lambda *a, **k: ''
subprocess.run = lambda *a, **k: types.SimpleNamespace(returncode=1, stdout='', stderr='')
sys.argv = [script, '--linux', linux, '--shared', legacy, '--output-dir', out]
try:
    runpy.run_path(script, run_name='__main__')
except SystemExit as end:
    if not str(end).startswith('ath11k compile failures'): raise
