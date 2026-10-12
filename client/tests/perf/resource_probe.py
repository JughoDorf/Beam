"""Per-process CPU, memory, GPU and wake-up sampler for Beam measurements (Windows).

Standard library only: kernel32/psapi for CPU time and memory, PDH for GPU engine
utilisation, GPU process memory and thread context switches. Read-only: it never
changes the measured processes. CPU is reported as percent of ONE logical core.
"""
import ctypes, ctypes.wintypes as W, statistics, threading, time

_k32 = ctypes.WinDLL('kernel32', use_last_error=True)
_ntdll = ctypes.WinDLL('ntdll')
_pdh = ctypes.WinDLL('pdh')
_user32 = ctypes.WinDLL('user32')

PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_VM_READ = 0x1000, 0x10
SYSTEM_PROCESS_INFORMATION, STATUS_INFO_LENGTH_MISMATCH = 5, 0xC0000004
PDH_FMT_DOUBLE, PDH_FMT_NOCAP100 = 0x200, 0x8000
PDH_MORE_DATA = 0x800007D2


class _FILETIME(ctypes.Structure):
    _fields_ = [('lo', W.DWORD), ('hi', W.DWORD)]


class _PMC(ctypes.Structure):
    _fields_ = [('cb', W.DWORD), ('PageFaultCount', W.DWORD)] + [
        (n, ctypes.c_size_t) for n in ('PeakWorkingSetSize', 'WorkingSetSize', 'QuotaPeakPagedPoolUsage',
                                       'QuotaPagedPoolUsage', 'QuotaPeakNonPagedPoolUsage', 'QuotaNonPagedPoolUsage',
                                       'PagefileUsage', 'PeakPagefileUsage', 'PrivateUsage')]


class _PdhValue(ctypes.Structure):
    _fields_ = [('CStatus', W.DWORD), ('pad', W.DWORD), ('value', ctypes.c_double)]


class _PdhItem(ctypes.Structure):
    _fields_ = [('name', W.LPWSTR), ('fmt', _PdhValue)]


_k32.OpenProcess.restype = W.HANDLE
_k32.CreateToolhelp32Snapshot.restype = W.HANDLE
_user32.GetForegroundWindow.restype = W.HWND


def _filetime(ft):
    return ((ft.hi << 32) | ft.lo) / 1e7


def process_threads():
    """Return {pid: {thread id: cumulative context switches}} from one system snapshot."""
    size = 1 << 20
    while True:
        buffer, needed = ctypes.create_string_buffer(size), W.ULONG()
        status = _ntdll.NtQuerySystemInformation(SYSTEM_PROCESS_INFORMATION, buffer, size, ctypes.byref(needed))
        if status & 0xFFFFFFFF != STATUS_INFO_LENGTH_MISMATCH:
            break
        size = max(size * 2, needed.value + 65536)
    raw, offset, result = buffer.raw, 0, {}
    while True:
        # x64 SYSTEM_PROCESS_INFORMATION: NumberOfThreads @4, UniqueProcessId @80, threads @256 (80 bytes each:
        # KernelTime @0, UserTime @8 in 100 ns, ClientId.UniqueThread @48, ContextSwitches @64).
        following = int.from_bytes(raw[offset:offset + 4], 'little')
        count = int.from_bytes(raw[offset + 4:offset + 8], 'little')
        pid = int.from_bytes(raw[offset + 80:offset + 88], 'little')
        threads = {}
        for i in range(count):
            base = offset + 256 + 80 * i
            cpu = (int.from_bytes(raw[base:base + 8], 'little') + int.from_bytes(raw[base + 8:base + 16], 'little')) / 1e7
            threads[int.from_bytes(raw[base + 48:base + 56], 'little')] = (
                int.from_bytes(raw[base + 64:base + 68], 'little'), cpu)
        result[pid] = threads
        if not following:
            return result
        offset += following


def foreground_pid():
    pid = W.DWORD()
    _user32.GetWindowThreadProcessId(_user32.GetForegroundWindow(), ctypes.byref(pid))
    return pid.value


def thread_name(tid):
    """Thread description (Qt and SDL name their threads), empty if unavailable."""
    handle = _k32.OpenThread(0x0800, False, tid)  # THREAD_QUERY_LIMITED_INFORMATION
    if not handle:
        return ''
    text = W.LPWSTR()
    try:
        if _k32.GetThreadDescription(handle, ctypes.byref(text)) >= 0 and text.value:
            return text.value
        return ''
    finally:
        if text:
            _k32.LocalFree(text)
        _k32.CloseHandle(handle)


class _Counters:
    """Wildcard PDH counters collected once per sample."""
    PATHS = {
        'gpu': r'\GPU Engine(*)\Utilization Percentage',
        'gpu_mem': r'\GPU Process Memory(*)\Dedicated Usage',
    }

    def __init__(self):
        self.query, self.handles = W.HANDLE(), {}
        if _pdh.PdhOpenQueryW(None, 0, ctypes.byref(self.query)):
            self.query = None
            return
        for key, path in self.PATHS.items():
            handle = W.HANDLE()
            if not _pdh.PdhAddEnglishCounterW(self.query, path, 0, ctypes.byref(handle)):
                self.handles[key] = handle
        _pdh.PdhCollectQueryData(self.query)

    def collect(self):
        if not self.query:
            return {}
        _pdh.PdhCollectQueryData(self.query)
        return {key: self._array(handle) for key, handle in self.handles.items()}

    @staticmethod
    def _array(handle):
        size, count = W.DWORD(0), W.DWORD(0)
        status = _pdh.PdhGetFormattedCounterArrayW(handle, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
                                                   ctypes.byref(size), ctypes.byref(count), None)
        if status & 0xFFFFFFFF != PDH_MORE_DATA:
            return []
        buffer = ctypes.create_string_buffer(size.value)
        if _pdh.PdhGetFormattedCounterArrayW(handle, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, ctypes.byref(size),
                                             ctypes.byref(count), buffer):
            return []
        items = ctypes.cast(buffer, ctypes.POINTER(_PdhItem))
        return [(items[i].name, items[i].fmt.value) for i in range(count.value) if items[i].fmt.CStatus in (0, 1)]

    def close(self):
        if self.query:
            _pdh.PdhCloseQuery(self.query)


class Probe:
    """Samples labelled processes once per `interval` seconds on a background thread."""

    def __init__(self, processes, interval=1.0):
        self.processes = dict(processes)  # label -> pid
        self.interval, self.samples = interval, {label: [] for label in self.processes}
        self._stop, self._thread, self._handles, self._last, self._first = threading.Event(), None, {}, {}, {}
        self.top_threads = {}
        for label, pid in self.processes.items():
            handle = _k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
            if not handle:
                raise OSError(ctypes.get_last_error(), f'Cannot open {label} pid {pid}')
            self._handles[label] = handle

    def _cpu(self, handle):
        times = [_FILETIME() for _ in range(4)]
        _k32.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
        return _filetime(times[2]) + _filetime(times[3])

    @staticmethod
    def _cycles(handle):
        # Less sensitive than CPU time to running on a slower (E-) core of a hybrid CPU.
        cycles = ctypes.c_uint64()
        _k32.QueryProcessCycleTime(handle, ctypes.byref(cycles))
        return cycles.value

    def _sample(self, counters):
        now, data, threads, fg = time.perf_counter(), counters.collect(), process_threads(), foreground_pid()
        for label, pid in self.processes.items():
            handle, pmc, handles = self._handles[label], _PMC(), W.DWORD()
            pmc.cb = ctypes.sizeof(_PMC)
            if not _k32.K32GetProcessMemoryInfo(handle, ctypes.byref(pmc), pmc.cb):
                continue
            _k32.GetProcessHandleCount(handle, ctypes.byref(handles))
            cpu, cycles, switches = self._cpu(handle), self._cycles(handle), threads.get(pid, {})
            previous = self._last.get(label)
            self._last[label] = (now, cpu, switches, cycles)
            if previous is None:
                self._first[label] = (now, switches)
                continue
            # New threads count from creation; exited threads drop out of the sum.
            ctx = sum(n[0] - previous[2].get(tid, (0, 0))[0] for tid, n in switches.items())
            prefix, gpu = f'pid_{pid}_', {}
            for name, value in data.get('gpu', []):
                if name.startswith(prefix):
                    engine = name.rsplit('engtype_', 1)[-1]
                    gpu[engine] = gpu.get(engine, 0.0) + value
            gpu_mem = sum(v for n, v in data.get('gpu_mem', []) if n.startswith(prefix))
            self.samples[label].append(dict(
                t=now, cpu_core_pct=100.0 * (cpu - previous[1]) / (now - previous[0]),
                mcycles_per_s=(cycles - previous[3]) / 1e6 / (now - previous[0]),
                ws_mb=pmc.WorkingSetSize / 2**20, private_mb=pmc.PrivateUsage / 2**20,
                peak_ws_mb=pmc.PeakWorkingSetSize / 2**20, handles=handles.value, threads=len(switches),
                ctx_per_s=max(ctx, 0) / (now - previous[0]), gpu=gpu, gpu_dedicated_mb=gpu_mem / 2**20,
                foreground=fg == pid))

    def _run(self):
        counters = _Counters()
        try:
            while not self._stop.is_set():
                self._sample(counters)
                self._stop.wait(self.interval)
        finally:
            counters.close()

    def start(self):
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        return self

    def stop(self, top=8):
        self._stop.set()
        self._thread.join()
        for handle in self._handles.values():
            _k32.CloseHandle(handle)
        # Per-thread CPU over the whole sampling window, named while the process still runs.
        for label in self.processes:
            if label not in self._first or label not in self._last:
                continue
            (start, first), (end, _, last, _) = self._first[label], self._last[label]
            busy = sorted(((n[1] - first.get(tid, (0, 0))[1], tid) for tid, n in last.items()), reverse=True)[:top]
            self.top_threads[label] = [dict(tid=tid, name=thread_name(tid), cpu_core_pct=round(100 * cpu / (end - start), 3))
                                       for cpu, tid in busy if cpu > 0]
        return self.summary()

    def summary(self):
        result = {label: summarize(rows) for label, rows in self.samples.items()}
        for label, threads in self.top_threads.items():
            result[label]['top_threads'] = threads
        return result


def _pct(values, q):
    values = sorted(values)
    return values[min(len(values) - 1, int(round(q * (len(values) - 1))))] if values else None


def summarize(rows):
    if not rows:
        return {}
    cpu = [r['cpu_core_pct'] for r in rows]
    engines = sorted({e for r in rows for e in r['gpu']})
    return dict(
        samples=len(rows), cpu_core_pct_mean=statistics.fmean(cpu), cpu_core_pct_median=statistics.median(cpu),
        cpu_core_pct_p95=_pct(cpu, .95), mcycles_per_s_mean=statistics.fmean(r['mcycles_per_s'] for r in rows),
        cpu_core_pct_p99=_pct(cpu, .99), duration_s=rows[-1]['t'] - rows[0]['t'],
        private_mb_start=rows[0]['private_mb'], private_mb_end=rows[-1]['private_mb'],
        private_mb_delta=rows[-1]['private_mb'] - rows[0]['private_mb'],
        ctx_per_s_mean=statistics.fmean(r['ctx_per_s'] for r in rows),
        ws_mb_median=statistics.median(r['ws_mb'] for r in rows), private_mb_max=max(r['private_mb'] for r in rows),
        peak_ws_mb=max(r['peak_ws_mb'] for r in rows), handles_max=max(r['handles'] for r in rows),
        threads_max=max(r['threads'] for r in rows),
        gpu_pct_mean={e: statistics.fmean(r['gpu'].get(e, 0.0) for r in rows) for e in engines},
        gpu_dedicated_mb_max=max(r['gpu_dedicated_mb'] for r in rows),
        foreground_fraction=sum(r['foreground'] for r in rows) / len(rows))
