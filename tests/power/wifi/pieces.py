"""pieces.py WIFI OUT: the parts of the dispatcher and of Bluetooth's thread that restart_test.cpp runs, as they are."""
import sys
from pathlib import Path
src, out = Path(sys.argv[1]) / 'drivers/PongWifi', Path(sys.argv[2])
w = (src / 'Worker.h').read_text()
def cut(t, a, b): i = t.index(a); return t[i:t.index(b, i)]
w = w[w.index('bool receiver,complete;'):w.index('extern "C" int pong_wifi_request(unsigned command)')]
(out / 'Worker_test.inc').write_text('namespace {\n' + w)
u, b = (src / 'BtUart.h').read_text(), (src / 'BtWorker.h').read_text()
(out / 'BtStop_test.inc').write_text(cut(u, 'static unsigned phaseBT', '// The existing fault-recoverable'))
(out / 'BtWorker_test.inc').write_text(cut(b, 'static bool wifiRuns(', '\nstatic int setup(') + '\n' + cut(b, 'struct Recovery {', '\n}\nextern "C" unsigned pong_bt_state') + '\n')
