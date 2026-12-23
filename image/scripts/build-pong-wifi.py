from pathlib import Path
import runpy,sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
runpy.run_path('/work/UniXNU-pong-root/package/Wifi/scripts/build.py',run_name='__main__')
