"""Measure the clock resolution used by the original Windows run loop."""
import collections
import ctypes
import time

kernel=ctypes.WinDLL('kernel32')
kernel.GetSystemTime.argtypes=[ctypes.c_void_p]
stamp=(ctypes.c_ushort*8)()
steps=[]
last=None
end=time.perf_counter()+.5
while time.perf_counter()<end:
    kernel.GetSystemTime(stamp)
    value=stamp[7]
    if last is not None and value!=last:
        steps.append((value-last)%1000)
    last=value
print('GetSystemTime observed millisecond steps:',dict(collections.Counter(steps)))
print('Monotonic performance clock:',time.get_clock_info('perf_counter'))
