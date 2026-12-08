# Hang after tabbing back in

Ryan's report (8 Dec 2026): after being tabbed out for a long time, the game sometimes hangs when he tabs back in, possibly when right-clicking the AimVal window to refocus it.

## What the code does now

- `apps/client/frame_loop.cpp`: rendering runs on a worker thread. The main thread waits for frame completion in `wait_until` (247 to 267) with `MsgWaitForMultipleObjectsEx(..., INFINITE, QS_SENDMESSAGE, ...)` and only dispatches sent messages while waiting. If the worker never completes a frame, the main thread blocks forever and the window stops responding. `finish` (227 to 238) waits the same way.
- `engine/render/src/module.cpp`: the swap chain uses a frame latency waitable object, waited with a 1000 ms timeout (122), and skips resize while minimized (103). `Present` (179) runs on the worker thread.
- `engine/input/src/module.cpp` 40 to 60: cursor clip is released on `WM_ACTIVATE` inactive and reapplied on activation.
- `apps/client/menus.cpp` 363 and 395 handle right button messages for the UI.

## Candidates to tell apart

1. The render worker blocks in `Present` or a D3D call while the window is occluded or its thread is in a modal loop. A right click on the title bar or taskbar enters the system menu modal loop on the main thread, and DXGI can send messages to the window thread during `Present`.
2. The worker throws or stalls after a device or output change during the long tab out (display sleep, monitor power off, GPU power state), so `completed_` never advances.
3. Audio device invalidation (WASAPI device lost after display or audio sleep) blocking a call on the main or audio thread.
4. A network session timing out while unfocused, then a blocking reconnect on tab in.

## Investigation

1. Add a watchdog: if `wait_until` waits more than 2 s, log the worker's current stage (last call started: wait for latency object, render, Present, UI) and the last few window messages. Keep it in the shipping build behind a cheap check.
2. Reproduce on `--monitor secondary` without the real mouse, keyboard or focus: post `WM_ACTIVATE` inactive, `WM_KILLFOCUS`, wait (simulate long tab out with 10 to 30 minutes, and display off with `WM_POWERBROADCAST` or by minimizing via `ShowWindow(SW_MINIMIZE)` on the handle), then post `WM_NCRBUTTONDOWN` and `WM_NCRBUTTONUP` on the caption, `WM_SYSCOMMAND SC_RESTORE` and `WM_ACTIVATE` active. Repeat in the main menu, a drill and a Solo Duel.
3. When it hangs, take a full dump of the process (procdump -ma or Task Manager style MiniDumpWriteDump from a helper) and read both threads' stacks.

## Confirmed cause (8 Dec 2026)

Code inspection and reproduction checks narrowed the four candidates:

- Candidates 3 (WASAPI) and 4 (online reconnect) are not blocking: `Mixer` runs audio I/O on miniaudio's device thread, and `OnlineSession::sync_duel` runs lobby reconnect requests asynchronously via `std::async` with bounded WinHTTP timeouts (2 to 5 s), while drills and main menu have no network session.
- Confirmed causes (Candidates 1 and 2):
  1. `RenderThread::wait_until` and `RenderThread::finish` in `apps/client/frame_loop.cpp` waited on the render worker with `MsgWaitForMultipleObjectsEx(..., INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE)` and never pumped posted window messages (`PeekMessageW` with `PM_REMOVE` for non-`WM_INPUT` messages). Any worker stall (for example DXGI/DWM blocking on `WaitForSingleObject(frame_ready_, 1000)` or `Present` during/after display sleep or occlusion) permanently froze the main thread and triggered Windows "Not Responding".
  2. `D3D11Renderer` (`engine/render/src/module.cpp`) ignored `WAIT_TIMEOUT` on the waitable frame latency object (burning 1000 ms per frame while minimized/occluded), did not test `DXGI_PRESENT_TEST` while occluded, did not check `IDXGIFactory2::IsCurrent()`, and threw on `DXGI_ERROR_DEVICE_REMOVED`/`DXGI_ERROR_DEVICE_RESET`/`DXGI_ERROR_INVALID_CALL` instead of recreating the swap chain.
  3. On non-client right-clicks (`WM_NCRBUTTONUP` / `WM_CONTEXTMENU`), borderless windows could fall through to `DefWindowProcW`, and `MouseClip` (`engine/input/src/module.cpp`) did not release cursor clipping on `WM_ENTERMENULOOP`, `WM_ENTERSIZEMOVE`, `WM_KILLFOCUS`, or `WM_CAPTURECHANGED`.

## Change

Fix the confirmed cause. Whatever it is, the main thread must never wait without a bound for the render worker: use a finite wait in a loop that also pumps posted messages (`PeekMessage` with `PM_REMOVE` for posted input) and handles a lost device or output by recreating the swap chain, so the game recovers instead of hanging. Drills, Duels and menus share this path.

## Verification

The reproduction above run 10 times per mode with no hang, logs under build/validation/focus-hang/. A unit test for the bounded wait helper.
