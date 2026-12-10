"""Refocus hang repro for aimval.exe (spec C4). Never touches Ryan's mouse or keyboard.

Launches the client on monitor 2 with a private APPDATA, opens a decoy window of its own on
the same monitor, then per cycle: decoy takes the foreground (AimVal loses focus), idle,
optionally minimize, then post the click sequence a refocus produces (WM_MOUSEACTIVATE,
WM_NCLBUTTONDOWN, WM_ACTIVATEAPP, WM_ACTIVATE, WM_SETFOCUS) and make AimVal the foreground
window again with SetForegroundWindow (thread input attach, no synthetic input). A cycle
hangs when the window stops answering WM_NULL. On a hang a full dump is written with
comsvcs.dll MiniDump (procdump is not installed).

  python tools/focus-repro.py --exe build/release/apps/client/aimval.exe --mode menu \
      --window borderless --cycles 10 --idle 20 --out build/validation/focus-hang-2/menu-borderless
"""
import argparse, ctypes, json, os, subprocess, sys, time, tkinter
from ctypes import wintypes as wt

u32 = ctypes.WinDLL('user32', use_last_error=True)
k32 = ctypes.WinDLL('kernel32', use_last_error=True)
u32.GetForegroundWindow.restype = wt.HWND
u32.SendMessageTimeoutW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM, wt.UINT, wt.UINT,
                                    ctypes.POINTER(ctypes.c_size_t)]
u32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
u32.SetForegroundWindow.argtypes = [wt.HWND]
u32.IsHungAppWindow.argtypes = [wt.HWND]
u32.IsIconic.argtypes = [wt.HWND]
u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u32.AttachThreadInput.argtypes = [wt.DWORD, wt.DWORD, wt.BOOL]
u32.IsWindowVisible.argtypes = [wt.HWND]

WM_NULL, WM_ACTIVATE, WM_SETFOCUS, WM_SYSCOMMAND = 0, 6, 7, 0x112
WM_ACTIVATEAPP, WM_MOUSEACTIVATE, WM_NCLBUTTONDOWN, WM_NCLBUTTONUP = 0x1C, 0x21, 0xA1, 0xA2
WM_LBUTTONDOWN, HTCAPTION, HTCLIENT = 0x201, 2, 1
SC_MINIMIZE, SC_RESTORE, WA_CLICKACTIVE = 0xF020, 0xF120, 2
SMTO_ABORTIFHUNG = 2


def lparam(low, high):
    return (high << 16) | (low & 0xFFFF)


def find_window(pid):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def visit(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and (u32.IsWindowVisible(hwnd) or u32.IsIconic(hwnd)):
            found.append(hwnd)
        return True

    u32.EnumWindows(visit, 0)
    return found[0] if found else None


def monitor_origin(index):
    rects = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HMONITOR, wt.HDC, ctypes.POINTER(wt.RECT), wt.LPARAM)
    def visit(_m, _d, rect, _l):
        r = rect.contents
        rects.append((r.left, r.top, r.right - r.left, r.bottom - r.top))
        return True

    u32.EnumDisplayMonitors(None, None, visit, 0)
    rects.sort(key=lambda r: (r[0] != 0 or r[1] != 0, r[0], r[1]))  # primary first
    return rects[min(index - 1, len(rects) - 1)], len(rects)


def foreground(hwnd):
    """Make hwnd the foreground window by attaching to the current foreground thread's queue."""
    current = u32.GetForegroundWindow()
    me = k32.GetCurrentThreadId()
    fg = u32.GetWindowThreadProcessId(current, None) if current else 0
    attached = bool(fg and fg != me and u32.AttachThreadInput(me, fg, True))
    u32.BringWindowToTop(hwnd)
    ok = u32.SetForegroundWindow(hwnd)
    if attached:
        u32.AttachThreadInput(me, fg, False)
    return bool(ok) and u32.GetForegroundWindow() == hwnd


def ping(hwnd, ms=1000):
    result = ctypes.c_size_t()
    start = time.perf_counter()
    ok = u32.SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, ms, ctypes.byref(result))
    return bool(ok), (time.perf_counter() - start) * 1000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', required=True)
    ap.add_argument('--mode', choices=['menu', 'solo'], required=True)
    ap.add_argument('--window', choices=['borderless', 'windowed'], required=True)
    ap.add_argument('--cycles', type=int, default=10)
    ap.add_argument('--idle', type=float, default=20)
    ap.add_argument('--map', default='ascent')
    ap.add_argument('--out', required=True)
    ap.add_argument('--monitor', type=int, default=2)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    exe = os.path.abspath(args.exe)
    appdata = os.path.abspath(os.path.join(args.out, 'appdata'))
    os.makedirs(os.path.join(appdata, 'AimVal'), exist_ok=True)
    settings = {'monitor': args.monitor, 'borderless': args.window == 'borderless', 'volume': 0,
                'announcerVolume': 0}
    with open(os.path.join(appdata, 'AimVal', 'settings.json'), 'w', encoding='utf-8') as f:
        json.dump(settings, f)
    for stale in ('client-error.txt',):
        try:
            os.remove(os.path.join(os.path.dirname(exe), stale))
        except OSError:
            pass
    (x, y, w, h), monitors = monitor_origin(args.monitor)
    log = {'monitors': monitors, 'monitor_rect': [x, y, w, h], 'settings': settings, 'cycles': []}
    root = os.path.abspath(os.path.join(os.path.dirname(exe), '..', '..', '..', '..'))
    env = dict(os.environ, APPDATA=appdata,
               AIMVAL_PACK_ROOT=os.path.join(root, 'assets-local', 'content'),
               AIMVAL_UPSTREAM=os.path.join(root, '.upstream', 'open-aim'),
               AIMVAL_ASSETS=os.path.join(root, 'assets-local'))
    cmd = [exe, '--monitor', str(args.monitor)]
    if args.mode == 'solo':
        cmd += ['--solo-duel', args.map]
        if args.window == 'windowed':
            cmd += ['--windowed']
    out = open(os.path.join(args.out, 'client-stdout.txt'), 'w')
    proc = subprocess.Popen(cmd, env=env, cwd=os.path.dirname(exe), stdout=out, stderr=subprocess.STDOUT)
    log['pid'], log['cmd'] = proc.pid, cmd
    decoy = tkinter.Tk()
    decoy.title('focus-repro decoy')
    decoy.geometry('300x200+%d+%d' % (x + 40, y + 40))
    verdict = 'pass'
    try:
        game = None
        for _ in range(180):
            decoy.update()
            game = find_window(proc.pid)
            if game and ping(game)[0]:
                break
            if proc.poll() is not None:
                raise RuntimeError('aimval exited early with %s' % proc.returncode)
            time.sleep(0.5)
        if not game:
            raise RuntimeError('no AimVal window')
        time.sleep(10 if args.mode == 'solo' else 4)  # let the map or menu finish loading
        for cycle in range(1, args.cycles + 1):
            decoy.update()
            row = {'cycle': cycle}
            decoy.deiconify()
            decoy.lift()
            decoy.update()
            row['decoy_foreground'] = foreground(int(decoy.wm_frame(), 16))
            end = time.time() + args.idle
            while time.time() < end:
                decoy.update()
                time.sleep(0.1)
            row['idle_responsive'] = ping(game)[0]
            minimize = cycle % 2 == 0
            if minimize:
                u32.PostMessageW(game, WM_SYSCOMMAND, SC_MINIMIZE, 0)
                time.sleep(2)
                u32.PostMessageW(game, WM_SYSCOMMAND, SC_RESTORE, 0)
            row['minimized'] = minimize
            u32.PostMessageW(game, WM_MOUSEACTIVATE, game, lparam(HTCLIENT, WM_LBUTTONDOWN))
            u32.PostMessageW(game, WM_NCLBUTTONDOWN, HTCAPTION, lparam(x + w // 2, y + 10))
            row['game_foreground'] = foreground(game)
            u32.PostMessageW(game, WM_NCLBUTTONUP, HTCAPTION, lparam(x + w // 2, y + 10))
            u32.PostMessageW(game, WM_ACTIVATEAPP, 1, 0)
            u32.PostMessageW(game, WM_ACTIVATE, WA_CLICKACTIVE, 0)
            u32.PostMessageW(game, WM_SETFOCUS, 0, 0)
            worst, bad = 0.0, 0
            end = time.time() + 8
            while time.time() < end:
                decoy.update()
                ok, ms = ping(game)
                worst = max(worst, ms)
                bad = 0 if ok and not u32.IsHungAppWindow(game) else bad + 1
                if bad >= 5:
                    break
                time.sleep(0.2)
            rect = wt.RECT()
            u32.GetWindowRect(game, ctypes.byref(rect))
            row['rect'] = [rect.left, rect.top, rect.right, rect.bottom]
            row['worst_ping_ms'] = round(worst, 1)
            row['hung'] = bad >= 5
            row['exit'] = proc.poll()
            log['cycles'].append(row)
            print(row, flush=True)
            if row['hung'] or proc.poll() is not None:
                verdict = 'HANG' if row['hung'] else 'EXIT'
                if row['hung']:
                    dump = os.path.join(args.out, 'hang.dmp')
                    subprocess.run(['rundll32.exe', 'C:\\Windows\\System32\\comsvcs.dll', 'MiniDump',
                                    str(proc.pid), dump, 'full'], timeout=300)
                    log['dump'] = dump
                break
    except Exception as error:  # noqa: BLE001
        verdict = 'ERROR ' + repr(error)
    finally:
        log['verdict'] = verdict
        log['exit_code'] = proc.poll()
        err = os.path.join(os.path.dirname(exe), 'client-error.txt')
        log['client_error'] = open(err, encoding='utf-8', errors='replace').read()[:2000] if os.path.exists(err) else None
        if proc.poll() is None and verdict != 'HANG':
            proc.terminate()
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                proc.kill()
        decoy.destroy()
        with open(os.path.join(args.out, 'result.json'), 'w', encoding='utf-8') as f:
            json.dump(log, f, indent=1)
        print('verdict', verdict, 'pid', proc.pid, 'exit', proc.poll())


if __name__ == '__main__':
    sys.exit(main())
