"""The interrupt handler and the hang check, as they are, for test.cpp. Usage: cut.py PongAdrenoCp.cpp NativeAdrenoPublish.cpp OUTPUT_DIR"""
import sys
board, publish = (open(p).read() for p in sys.argv[1:3])


def cut(src, first, last='\n}\n'):
    assert src.count(first) == 1, (src.count(first), first)
    at = src.index(first)
    return src[at:src.index(last, at) + len(last)]


open(sys.argv[3] + '/irq.inc', 'w').write(cut(board, 'static uint32_t classifyIrq(') + cut(board, 'static void interrupt(void *)\n') +
                                          cut(board, 'extern "C" void pong_gpu_hang_rearm()\n'))
open(sys.argv[3] + '/hang.inc', 'w').write(cut(publish, 'constexpr uint32_t HangAlarmLooks', 'static void hangcheckSleep(bool alarmed)\n') +
                                           cut(publish, '{\n    (void)assert_wait_timeout(event_t(&hang_alarm)') +
                                           cut(publish, 'static void nativeAdrenoHangcheck('))
