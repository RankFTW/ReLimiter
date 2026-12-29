# Changelog

## 4.1.19

### DLSS and OSD

- **Fixed DLSS Ray Reconstruction (`RR`) detection, active-state switching, and preset reporting.** ReLimiter now detects Ray Reconstruction even when games load DLSS modules separately or initialize NGX late, tracks live switching between Super Resolution and Ray Reconstruction without losing the quality mode or preset, and reports Ray Reconstruction presets accurately (including Preset F). *(by GS-ZeroHook)*

## 4.1.18

### Compatibility

- **Fixed compatibility with `renodx-dlssfix` and other setups where Streamline runs below ReShade.** DLSS Frame Generation pacing, Reflex markers, and VSync override now attach cleanly instead of failing to qualify or falling back. *(by GS-ZeroHook)*

## 4.1.17

### Fixes and stability

- **Fixed DLSS Frame Generation crashes on game exit and fullscreen toggles.** Prevents `nvngx_dlssg.dll` crashes when closing DirectX 12 Frame Generation games and fullscreen toggle failures.
- **VSync override now works on more DirectX games without breaking frame pacing.** Games using `Present1` now follow ReLimiter's VSync setting, and swapchains that do not support tearing fall back cleanly instead of retrying every frame.
- **Safer DirectX 11 Flip Model Override.** Automatically skips incompatible MSAA and sRGB backbuffers, checks tearing support only when the option is enabled, and resizes upgraded fullscreen windows to borderless without breaking Fake Fullscreen or DirectX 9 fullscreen transitions.
- **More reliable Keep Game Focused and Monitor Blackout.** Toggling Keep Game Focused no longer hitches or conflicts with third-party overlays, and Monitor Blackout now hides properly when you alt-tab (even with Keep Game Focused enabled) and won't pop up while the game is unfocused.
- **Lower idle/failure overhead and safer timing.** Fixed-refresh VBlank tracking backs off cleanly when a monitor sleeps or disconnects, startup timer calibration is more accurate, and invalid display queries have been removed.
- **Safer config, logging, and Native PCL handling.** Automatically handles UTF-8 BOMs from text editors in `relimiter.ini` and preset files, resets corrupt OSD values to safe defaults, guards long file paths and log lines, and fixes Native PCL retry/metadata edge cases and unmapped account SIDs in the permissions script.

*(Co-authored with GS-ZeroHook)*

## 4.1.16

### Frame generation and OSD

- **Fixed the OSD showing `FG: off` or native-only FPS while frame generation is active.** The OSD's FG badge, output FPS readout, and 1%/0.1% low scaling now follow the same resolved frame generation multiplier as the pacer and settings panel, instead of hiding FG when a Reflex latency report has zero AI frame time or when configured Streamline options are absent.
- **Smoother frame generation transitions across menus and toggles.** Switching DLSS Frame Generation off and back on no longer carries the previous off-state multiplier into the first frames after re-enabling, eliminating redundant FG binding resets and duplicate promotion transitions.
- **Driver-profile Multi Frame Generation overrides now work with the OSD hidden.** NVIDIA driver profile polling starts on the first frame rather than waiting for the OSD or settings panel to be drawn.

## 4.1.15

### Frame generation

- **Fixed the FG-Off Cap not applying or releasing correctly.** ReLimiter now tells apart frame generation being off, for example in a menu or while paused, and its state simply not being known yet. The cap applies when frame generation stops and lifts when it resumes, including with Dynamic MFG and in games that only report frame generation through Reflex.
- **More reliable frame generation detection.** ReLimiter now recognizes renamed and driver-updated DLSS Frame Generation files, ignores failed attempts to start frame generation, and no longer carries old frame generation state over after the game recreates its display output.

### Settings and OSD

- **Optional Ultra+ themes for the settings panel.** Pick Violet, Magenta, Ocean, Ember or Emerald with the coloured squares at the top right. ReShade's own style stays the default, and only ReLimiter's panel changes. (by Capt-Hunter)
- **Fixed the OSD coming back after you hid it with the hotkey.** The on/off state is now saved as soon as you press the key.

## 4.1.14

### Presentation and windowing

- **Flip Model Override now upgrades `FLIP_SEQUENTIAL` swapchains to `FLIP_DISCARD` on DirectX 11 and DirectX 12.** Previously, DirectX 11 `FLIP_SEQUENTIAL` swapchains only received `ALLOW_TEARING` and DirectX 12 swapchains were skipped. With **Advanced → Flip Model Override** enabled (still off by default, restart required), both now switch to `FLIP_DISCARD` so DXGI and the driver do not need to preserve back buffer contents after Present. On DirectX 12, only the swap effect changes — buffer count, flags (including `ALLOW_TEARING`), and fullscreen state remain untouched, and the overlay keeps showing `(Active)` across swapchain resizes.
- **Fixed Fake Fullscreen being skipped when Flip Model Override is also enabled.** Fake Fullscreen now runs before Flip Model Override during swapchain creation so exclusive-fullscreen requests still trigger the borderless window resize.

## 4.1.13

### Compatibility

- **Stands aside for game-streaming frame limiters.** While a streaming host (for example Vibepollo) signals that its RTSS or NVIDIA driver frame limiter is active, ReLimiter paces nothing and lets the game's Reflex calls reach the driver, so the stream's cap holds instead of the game running far above it. ReLimiter paces again as soon as the signal goes, including when the host disconnects or exits, without a game restart and without changing saved settings. Nothing changes unless a host raises the signal; `external_pacing=false` opts out.

## 4.1.12

### Cleanup

- **Removed legacy Reflex Injection (`Advanced -> Inject Reflex Markers` / `reflex_inject`).** The old marker-synthesis toggle did not implement real Reflex pacing and could conflict with ReLimiter's own timing; it has been removed from the overlay, configuration (`config_version=8`), and runtime. Existing `relimiter.ini` files drop `reflex_inject` automatically on next launch.
- **Details readout for non-Reflex DirectX 12 games.** DirectX 12 titles without native Reflex markers now report `Enforce: Present` instead of `None`.

## 4.1.11

### Frame generation

- **Fixed DLSS Frame Generation failing to qualify when OptiScaler is installed.** OptiScaler hooks `slGetPluginFunction` in place inside the DLSS-G plugin and returns its own wrapper functions for `slDLSSGSetOptions` and `slDLSSGGetState`, which previously caused ReLimiter to reject the real DLSS-G plugin image and refuse its DirectX 12 fence calls as coming from an unrecognized module. ReLimiter now recognizes DLSS-G plugins whose `slGetPluginFunction` has been wrapped in place (including when stacked with another Streamline wrapper such as MFG Unlock).

## 4.1.10

### Status and diagnostics

- **Clear reasons when ReLimiter cannot hold frames instead of staying on "Getting ready...".** Incompatible configurations — including fixed-refresh (VRR / G-Sync off), non-DX12 APIs, Reflex Injection, Streamline PCL markers, NVIDIA Smooth Motion, and other mods or overlays wrapping DirectX 12 or Streamline — now display a plain-language reason immediately instead of remaining open-ended.
- **Timed diagnosis for frame generation qualification.** If frame generation pacing does not qualify within 5 seconds (or hits a permanent DirectX 12 error), the status switches from `Getting ready...` to `Capped: frame generation didn't qualify (frames are not held)` with a specific `Cause:` line explaining what is blocking it, while continuing to watch in the background so pacing resumes automatically if the cause clears. The live status also appears immediately under **Details** as `FG status:`.
- **RTSS Reflex latency marker detection.** ReLimiter now detects active RivaTuner Statistics Server (`RTSSHooks64.dll` / RTSS-tagged) Reflex markers, displays an amber `RTSS Reflex markers are active` warning with guidance to disable them, names RTSS when it blocks frame generation qualification, and logs RTSS marker activity cleanly.

## 4.1.9

### Performance and efficiency

- **Significantly lower CPU overhead and fewer background wake-ups.** ReLimiter's timing and frame-generation worker threads now stay in low-power hardware waits (`MWAITX` / `TPAUSE`) until needed instead of polling in short loops, avoiding redundant wake-ups and unnecessary work on game threads.
- **Reduced lock contention and per-frame driver overhead.** DirectX 12 fence operations, timestamp calibration, queue tracking, and Reflex report polling now reuse cached state, avoid duplicate calls, and run outside shared locks so CPU-limited games and render threads keep more headroom.

### Frame pacing and frame generation

- **Smoother frame pacing and more consistent 1% lows.** Tighter release timing, cleaner late-frame handling, and lower background jitter reduce frame-time spikes and oscillations both with and without DLSS Frame Generation.
- **Cleaner switching between Frame Generation modes.** Spike-protection state is now tracked separately per Frame Generation multiplier (2x, 3x, 4x) so switching modes no longer carries stale timing behavior over from another mode.

## 4.1.8

### OSD and telemetry

- **Fixed inflated OSD jitter readings with DLSS Frame Generation on systems without NVIDIA FrameView installed.** When hardware flip metering spaced generated frames, Windows ETW could not decode driver flip-delay timestamps without FrameView's registered `NVIDIA-DD-External` manifest, making generated batches look back-to-back and driving the Jitter readout far too high. ReLimiter now supplies the flip-delay event metadata in-process when the system manifest is absent (keeping Windows TDH when installed) and logs a warning while falling back the OSD jitter display to in-process FG input timing if flip-delay decoding ever fails under active flip metering.

## 4.1.7

### Frame generation

- **Fixed frame rate ratcheting down over time with DLSS Frame Generation (including Marvel's Spider-Man Remastered).** ReLimiter could mistake frame generation's own downstream queue for the game's render queue, preventing GPU queue pacing from qualifying and letting frame times climb continuously. Downstream frame-generation queues and post-handoff waits are now excluded, and the fallback report-based pacer bounds its GPU service estimate so frame rate can no longer drift down when queue pacing is not active.
- **More reliable DLSS Frame Generation handoff and recovery.** Out-of-order worker return signals no longer drop the active route, and expanded presenter fence tracking avoids table overflows during separate-presenter transitions such as alt-tabbing.

### Performance and stability

- **Lower CPU overhead on game render threads.** Queue dependency detection now duty-cycles once settled and pauses during loading or menu gaps, render-queue execution tracking is lock-free, and redundant per-frame diagnostic scans and idle log summaries are skipped.
- **Improved timing precision and multi-CPU compatibility.** Fixed thread CPU pinning on 32-bit builds and systems with more than 64 logical processors, added a short spin tail to `TPAUSE` waits to avoid deadline overshoots, fixed shared timeline-fence borrowing order, and closed per-thread waitable timer handles cleanly on thread exit.

## 4.1.6

### Frame generation

- **Lower latency with frame generation at a frame rate cap.** Where the GPU only just reaches the cap, ReLimiter started some frames earlier than the GPU could use, so they waited in front of it. In testing 1 to 2 ms less latency with 4x at the VRR cap, with smoothness unchanged.

### Pacing preference

- **Lower latency goes further.** With frame generation at a cap it now also starts each frame later, so frames wait less for the GPU. In testing 2 to 3 ms lower latency than Balanced, for a 1% low 4 to 6 fps lower and slightly less even frames.
- **Smoother no longer adds latency at a cap the GPU only just reaches.** One of its rules cost about 12 ms there with 4x frame generation and gave nothing back; it is removed. Without a cap Smoother still gives far fewer hitches, for about 2% frame rate and 3 to 4 ms of latency.
- **Balanced** stays the default and changes only by the latency fix above.

## 4.1.5

### Frame generation

- **Compatibility fix for MFG Ada Unlock and MFG Unlocker on RTX 40 and older GPUs: frame rate and latency restored.** Since 4.1.3 ReLimiter turned the driver's spacing of generated frames off on these GPUs. Where the driver does space them, that lowered the frame rate by about 8% and added latency. It is left on again.
- If generated frames reach the screen in bursts with one of these mods, set `flip_metering_off=true` in `relimiter.ini` (**Flip metering off** in the developer settings).

## 4.1.4

### Frame generation

- **Compatibility fix for frame generation on RTX 40 and older GPUs, including MFG Unlocker.** When the GPU is fully loaded, frame pacing no longer drops out and back in several times a second, which caused frequent small stutters.

## 4.1.3

### Frame generation

- **Compatibility fix for MFG Unlocker on RTX 40 and older GPUs.** Generated frames are now spaced evenly instead of reaching the screen in bursts. These GPUs have no hardware flip metering, so ReLimiter now has frame generation pace without it.
- **The frame rate no longer drops over time with frame generation in games that submit a lot of GPU work.**

## 4.1.2

### OSD and settings

- **A warning when NVIDIA Low Latency Mode is on.** The driver setting overrides ReLimiter and lowers GPU usage and frame rate. The OSD and the settings panel now say to set it to Off.

## 4.1.1

### Frame generation

- **Improved compatibility with FG and MFG mods.** Tested working with MFG Ada Unlock.

## 4.1.0

### Frame generation

- **Compatibility fixes for FG and MFG mods such as HSF and MFG Unlocker.**

### OSD and settings

- **A clock on the OSD.** **Clock** in the OSD elements shows the time of day (24-hour HH:MM) as the first line. It is off by default and saved with OSD presets.
- **A shorter FPS line with frame generation.** It reads `157 fps (52.3)`: the output rate, then the rendered rate in brackets, without the word "render".
- **The version is shown.** At the top of the settings panel and on the second line of the log.

### Building

- **`build.bat` runs again.** Parentheses in four of its messages ended the script's blocks early.

## 4.0.4

### Frame generation

- **Fewer uneven frames with DLSS Frame Generation without hardware flip metering.** ReLimiter's flip schedule crept earlier with every frame until a flip came late, so late flips kept coming back. A frame's first flip is now placed where the frames behind it can follow. At a frame-rate cap the 1% low rose 1 to 6 fps in Phantom Blade Zero (2x, 3x, 4x) and 1.9 fps in Gears of War: E-Day, with PC latency within about 1 ms; without a cap the result varied and was never worse.

### FPS limiter

- **VRR Cap is automatic and the default; Off is removed.** VRR Cap now follows your display instead of saving the number found at the first launch. **Off** already held the display's VRR cap in 64-bit games, so a saved `target_fps=0` now means VRR Cap; in 32-bit games, where it ran without a cap, it now holds the VRR cap too.

## 4.0.3

### Frame generation

- **Higher 1% lows with DLSS Frame Generation at a frame-rate cap.** Where hardware flip metering is at work, the frame after a late one is now held to its spacing instead of being let through early. In Phantom Blade Zero and Gears of War: E-Day the 1% low rose 1 to 3.5 fps for 0.4 to 1.8 ms more PC latency.
- **Smoother now also helps at a cap the GPU can hold.** With frame generation, **Smoother** starts each frame 1 ms earlier so fewer frames arrive late: fewer hitches for up to about 1.5 ms more PC latency.

## 4.0.2

### Frame generation

- **No doubled frames with DLSS Frame Generation at a frame-rate cap.** In a user's Alan Wake 2 with frame generation at 2x and a 110 fps cap, two frames in a row stayed on screen about twice as long as they should, around 23 times a minute. DLSS Frame Generation spaces its frames by the game's frame-start markers, and ReLimiter's wait for the start of a frame, which belongs in front of that marker, ran behind it on about one frame in 200: whenever another of the game's threads called into ReLimiter within a few microseconds of the Reflex Sleep. The wait now stays in front of the marker in that case.
- **The frame generation wait comes back after it drops out.** In Hogwarts Legacy with DLSS Frame Generation the summary read "Getting ready..." for most of a session: frames were capped but not held. The FG input wait dropped out every few seconds, when two of the game's threads reached ReLimiter at the same moment or when frame generation finished a frame one step late, and the check that brings it back passed only at a moment that almost never occurs in that game. The two causes seen there no longer drop the wait, and the check now passes as soon as frame generation has completed a frame.

## 4.0.1

### Frame generation

- **Frame generation at 5x and 6x is held too.** The FG input wait took frame generation only up to 4x; at 5x and 6x ReLimiter capped the game but held nothing, and the summary stayed on "Getting ready...". It now holds real frames up to 6x.
- **Frame generation pacing with add-ons that take over Streamline's DXGI factory.** In a user's Cyberpunk 2077, another module answered for Streamline's DXGI factory function, so ReLimiter never found Streamline's swap chain and stayed on "Getting ready..." with frame generation on. ReLimiter no longer calls that function: once DLSS Frame Generation has loaded, or frame generation starts presenting, Streamline's own setup locates the swap chain, and the log names the module that answered.
- **The pacing summary says why frame generation is not held.** Where ReLimiter cannot hook Streamline in a game, the summary reads "Capped: frame generation can't be held here", with a `Cause:` line naming the step that failed, instead of "Getting ready..." for the whole session. "Getting ready..." now appears only while the frame generation wait is still coming up.

### OSD and settings

- **More settings shared across games, and a default OSD layout.** With Shared Presets on, the Move OSD key and the OLED Care settings (key, All Monitors, Idle Minutes) are shared across games like the preset and blackout keys. **Set as Default** next to the presets saves the current OSD layout as a default that every game applies at launch; **Update** replaces it and **Clear** removes it.
- **PC Latency reads PCL on the OSD.** The OSD line and its toggle in the OSD elements are named PCL; the toggle's tooltip spells out PC Latency. A live reading shows the number alone; the line names its state only when the number is missing or unreliable, for example `PCL: N/A (warming)` or `(low-FPS unreliable)`.

## 4.0.0

ReLimiter 4.0.0 replaces the pacing core. Every capped frame is now paced against one shared cadence, and ReLimiter chooses by itself where each frame is held: on the GPU where the game supports it, at the game's Present marker or Present call elsewhere. Frame generation needs no separate setup, and the settings panel shrinks to the few options most people use. Defaults are the recommended ones, so you should not need to tune anything. The default log is much quieter. Existing settings are migrated once at the first launch; see [Settings migration](https://github.com/RankFTW/ReLimiter/blob/main/CHANGELOG.md#settings-migration). To go back to 3.3.5, see [Rolling back to 3.3.5](https://github.com/RankFTW/ReLimiter/blob/main/CHANGELOG.md#rolling-back-to-335).

64-bit DirectX 12 with NVIDIA Reflex is the supported and tested configuration; other APIs with Reflex run the same pacer untested; games without Reflex and all 32-bit games get a plain frame-rate cap.

The Present-based route that games without Reflex and all 32-bit games use is retained and covered by unit tests but has not yet been validated in a game. Nothing validates DirectX 11, Vulkan, OpenGL, DirectX 9 or 32-bit pacing.

See the [User Guide](https://github.com/RankFTW/ReLimiter/blob/main/docs/USER_GUIDE.md) for how to use it, [Frame Pacing](https://github.com/RankFTW/ReLimiter/blob/main/docs/FRAME_PACING.md) for how the cadence, lead and output points work, and the [Developer Reference](https://github.com/RankFTW/ReLimiter/blob/main/docs/DEVELOPER_REFERENCE.md) for diagnostics, developer settings and capture files.

### New pacing core

- **One cadence for every output.** Each frame gets a planned release time and an output target on a shared cadence. Late frames are never held; after a stall or a clearly late frame the cadence restarts from that frame instead of catching up with a burst of short frames.
- **The lead covers 99% of frames.** Each frame is released early enough for 99% of recent frames (plus 0.5 ms) to reach their hold on time, so far fewer frames arrive late and are shown unevenly. In CONTROL Resonant with frame generation this about halved stutter for about 3.5 ms more PC latency; in Deep Rock Galactic: Rogue Core it cut late frames from about 8% to 4% and jitter several times over for about 0.5 ms more.
- **Long simulation frames no longer starve the GPU.** When the GPU runs right at the cap, the lead also covers a game's rare long simulation frames, so one slow frame on the CPU no longer leaves the GPU waiting and every later frame late. This costs a few milliseconds of latency in such scenes; lighter scenes keep their shorter lead.
- **The output point is chosen automatically** from the game, graphics API, display mode, frame-generation state and what qualifies at runtime:
  - **GPU queue wait** (64-bit, DX12, native Reflex markers, VRR, no frame generation): the GPU waits for the target before the frame is presented.
  - **FG input wait** (64-bit, DX12, native Reflex markers, static frame generation): the GPU waits before each real frame enters frame generation.
  - **Marker hold**: a CPU hold at the game's Present marker on other marker routes, for example DX11 with Reflex or Vulkan with Streamline PCL.
  - **Source only**: no output hold, for Present-based pacing, idle caps and frame generation that has not qualified.
- **Plain pacing status.** One line under the FPS controls says what pacing is doing, for example `Smooth: frames are held on the GPU to an even cadence` or `Learning the game's frame timing...`. The technical lines (route, output and reason, placement, lead, cadence restarts and more) are under a collapsed **Details** node.
- **Source wait in the Reflex Sleep.** In 64-bit games that use Reflex markers and call the Reflex Sleep, ReLimiter does its waiting inside that Sleep call, before the game reads input for the next frame. While ReLimiter paces the game, its own wait replaces the driver's Reflex Sleep; Reflex markers and the game's Reflex mode still reach the driver, and the driver's Sleep is used again whenever ReLimiter is not pacing.
- **GPU wait timing.** The GPU waits release each frame a fixed distance ahead of the next frame's heavy GPU work (or, without NVIDIA Reflex latency reports, its next Present call), so the frame's resume does not queue behind that work, and they step aside in games where the next frame's GPU work already queues behind the wait. The distance is the same in every scene, so a heavy section never leaves a wider margin behind for the rest of the session. A GPU wait holds a frame for at most 3 frame intervals; a frame whose target is further ahead is presented without the wait.
- **Held frames are presented ahead of the next frame's GPU work.** In 64-bit DirectX 12 games that render and present on different command queues (frame generation not presenting), a held frame's Present now goes ahead of the next frame's GPU work, which steadies frame times at a frame-rate cap. It applies only where ReLimiter's own checks show it is safe; the developer setting `gpu_wait_present_first=false` turns it off.
- **A held frame no longer delays the game's start two frames on.** Where held frames are presented ahead of the next frame's GPU work (the entry above), a frame held on the GPU at a frame-rate cap is now released early enough that it does not push back the game's start of the frame after next, which showed as a saw-tooth in the frame-time graph. ReLimiter measures the timing it needs from the game and steps aside where the game's own timing shows the limit does not apply. The developer setting `gpu_wait_start_limit=false` turns it off.
- **Fixed-refresh displays** snap the cadence to measured vblanks when the cap is within 2% of a whole number of refresh intervals; other caps follow the VRR rules. A display without VRR at game start is now recognised at the first check instead of being paced as VRR.
- **G-SYNC detection.** ReLimiter decides G-SYNC by the driver's own answer for the game's frames, the same one Reflex and DLSS Frame Generation use, and follows it while the game runs. Before, it read the flags of the display it found when the game created its swapchain, which say whether that display can do variable refresh, not whether the game's frames get it. The startup log no longer prints a G-SYNC state before any frame exists, and each change of the driver's answer is named in the default log.
- **DX11 games with native Reflex markers** use the marker route (64-bit addon, untested) instead of Present-based pacing. The route is chosen again after a graphics API change or a new swapchain.
- **Background FPS, FG-Off Cap and OLED Care** run on the same cadence without an output hold.
- **Finer timer resolution.** While it waits, ReLimiter asks Windows for its finest system timer resolution (usually 0.5 ms) for the game's process and releases it when the game closes. Other programs' timers are unaffected on Windows 10 2004 and later.
- **[WIP] A queue-based pacer, on by default in 64-bit DirectX 12 games.** ReLimiter now watches what the game's own GPU queue does every frame (how long it sits empty, how far ahead its work arrives, how long waits hold it) and sets the frame interval from that instead of from the driver's per-frame GPU time reports. It follows the queue that carries the frame's rendering, even where the game presents on a separate queue. Where the game already queues a marker of its own behind each piece of GPU work, ReLimiter reads those markers instead of adding its own, so measuring adds very little to the game's threads. In Phantom Blade Zero without a cap this raised the frame rate by about 7% and the 1% low by about 9% in a GPU-limited scene for 3 to 4 ms more PC latency, and by about 5% with the 1% low up about 10% with frame generation 2×; in a scene limited by the game's render thread the frame rate was 0.6% lower with slightly better 1% lows. Where that measurement is not available (a graphics API other than DirectX 12, or while too few frames could be measured) the same pacer runs on the driver's per-frame reports, untested outside DirectX 12 with Reflex. Where held frames are presented ahead of the next frame's GPU work and a game cannot hold its frame-rate cap while rendering a frame ahead, the lead no longer grows to cover the time a finished frame waits behind the held one, which lowered PC latency by about 6 ms in Phantom Blade Zero at the same frame rate, with frame pacing marginally less even there. Settings saved by earlier test builds move to the new defaults once. Where DLSS Frame Generation presents from its own thread (no hardware flip metering), ReLimiter now orders the game's render queue behind the generated frame's Present, releases it behind the presenter's own work, gives the real frame's Present room on the GPU and, at a frame-rate cap, holds the real frames to the cap's grid before frame generation. In Phantom Blade Zero with 2× frame generation this raised the 1% low from 48 to 70 fps without a cap (hitches 325 to 48 a minute, 0.7% less frame rate), from 56.5 fps with NVIDIA's limiter to 69.5 fps at a cap of 104 (hitches 69 to 19 a minute, about 5 ms more PC Latency than NVIDIA's limiter) and from 40 to 46 fps at a cap of 60 (hitches 8 to 5 a minute; about 10 ms more PC Latency than ordering the render queue alone, because the frames are held for the spread of the game's own frame times), and in Gears of War with flip metering hidden from 37 to 62 fps without a cap (4% less frame rate) and from 43 to 61 fps at a cap of 90 (2.3 ms more PC Latency than NVIDIA's limiter); it is untested at 3× and 4×, in other games and on a GPU without hardware flip metering.
- **[WIP] Less work on the game's threads.** Hotkeys are checked on a background thread every 8 ms instead of once per frame on a game thread, and ReLimiter's per-frame hooks no longer ask Windows which modules are loaded or take a COM reference to confirm that nothing changed. This matters most in scenes limited by the game's own threads, also when ReLimiter is not pacing.
- **[WIP] No periodic background work without a reader.** With the OSD off and no capture running, ReLimiter no longer runs its telemetry worker (it woke 200 times a second and polled DXGI frame statistics up to 1,000 times a second), its hardware monitor (six NVIDIA driver queries every second), its CSV writer and log flush wake-ups, or ReShade's overlay frame. Hotkeys keep working. The OSD's own readouts recompute only what is shown. Idle GPU-wait and readiness workers sleep until they have work. Once the OSD's DLSS items or the settings panel have asked for the driver profile, it is read again only when the driver's profile database changes, instead of every 10 seconds (each read loads the whole database).
- **Frame splitting on G-SYNC displays is set once.** With frame generation on a G-SYNC display, ReLimiter sent the driver its frame-splitting override every 2 seconds; it now sends it once and again only when the display or the frame generation state changes.
- **[WIP] Frame generation after a loading screen, in games that present on another thread than their frame markers.** In games such as Gears of War: E-Day, which send a frame's start marker on one thread and present the frame on another, frame generation's pacing no longer fails to engage after a loading screen. ReLimiter now pairs each Present with its own frame's marker, by the frame number the driver states for that Present, instead of with the latest marker, and a Present it cannot match is left unpaired rather than paired with a guess.

### Defaults and settings

- **No smoothing levels or pacing method.** The Low, Medium and High levels and the Pacing method selector are gone; there is nothing to choose.
- **Fixed pacing behavior.** There are no settings for these; ReLimiter always works this way:
  - The output point is always chosen automatically.
  - While it paces a cap, ReLimiter's own wait paces the game in place of the driver's Reflex Sleep, which reduces long frames and jitter in some games and is timing-neutral in others.
  - The source wait runs inside the Reflex Sleep call; it uses the frame-start marker while a game does not call the Reflex Sleep.
  - The frame interval is the cap's interval.
- **Developer settings are hidden** unless `developer_settings=true` is set under `[FrameLimiter]` in `relimiter.ini` (default `false`). They cover the pacing test mode, GPU Wait Probes, flip metering and the queue measurement keys. They sit under **Advanced** with a **Reset to defaults** button. While any of them differs from its default, the main view shows `N developer setting(s) changed from the defaults` with a **Reset** button, even when the settings are hidden. Details are in the [Developer Reference](https://github.com/RankFTW/ReLimiter/blob/main/docs/DEVELOPER_REFERENCE.md#developer-diagnostics).
- **VSync override:** **Game** (default) keeps the game's own setting; **Off** or **On** forces it.
- Settings save automatically, and existing caps and compatible preferences are carried forward.
- **[WIP] Pacing preference (64-bit DirectX 12 games).** A new setting below the pacing status with **Lower latency**, **Balanced** (the default, unchanged behaviour) and **Smoother**. **Smoother**, with DLSS frame generation 2x and no cap the GPU can hold, gives up about 3% frame rate for more even frames: in Phantom Blade Zero 3.5 fps (2.7%) for a 1% low 2.6 ± 0.6 fps higher, hitches down from 65 to 38 a minute and display jitter down from 1.09 to 0.86 ms, for 0.4 ms more latency; in Gears of War: E-Day 3.0 fps for jitter down from 0.95 to 0.67 ms and 1.1 ms more latency. It changes nothing with a cap the GPU can hold or without frame generation. **Lower latency** keeps less work waiting for the GPU: 2.2 ± 0.6 ms lower latency in Phantom Blade Zero with frame rate, 1% low and jitter unchanged; 0.8 ± 0.4 ms lower in Gears of War: E-Day for 0.6 fps less and about 10% more jitter. A developer key set away from its default still decides its own value.

#### Settings migration

Older configurations are updated once at the first launch, when ReLimiter rewrites `relimiter.ini` and writes `config_version=6`:

- Settings that no longer exist (see **Removed**) are ignored and dropped. Your caps (`target_fps`, `background_fps`, `fg_off_fps`), `pacing_preference` and every other setting that still exists are kept.
- Nothing in an old file enters a test mode: `pacing_test_mode` is never set by the migration.
- One log line (at the `info` level) names the removed keys that held a value other than their old default, for most users only `adaptive_cap=true`. Nothing is logged for defaults.
- An INI saved before `config_version=5` also moves once to the new defaults `unified_queue_law=true`, `gpu_queue_probe=true` and `gpu_queue_probe_source=1` (the queue-based pacer). A new INI starts with the recommended defaults.
- `dmfg_output_cap` is dropped too.

See [Removed and migrated keys](https://github.com/RankFTW/ReLimiter/blob/main/docs/USER_GUIDE.md#removed-and-migrated-keys) for the full list.

### Frame generation

- **Frame generation needs no separate setup.** ReLimiter detects supported static DLSS FG / MFG and NVIDIA Smooth Motion automatically, adjusts the render target for the multiplier and paces real frames against the same cadence as every other output.
- **FG input wait.** On 64-bit DX12 with native Reflex markers and static frame generation, real frames are held before they enter frame generation once the FG input route has qualified at runtime. Until then frame generation runs with `source_only` and the reason `fg_unqualified`. Frame generation without a qualified FG input route no longer uses a CPU marker hold.
- **Frame generation that paces its own frames.** Where frame generation presents its frames from its own thread and queue, as DLSS Frame Generation does when hardware flip metering is not in use, the FG input wait can hold them only once ReLimiter has ordered the game's render queue behind the generated frame's Present (see the queue-based pacer entry above). Until then the main view reads **Capped: frame generation paces its own frames here (frames are not held)** with the reason `fg_route_unsupported`, instead of staying on **Getting ready...**. The cap still applies.
- **[WIP] Even frames where frame generation paces its own frames.** Where DLSS Frame Generation presents from its own thread (no hardware flip metering), ReLimiter now also times the display of each of its frames itself, as hardware flip metering would: the frames of a group are shown one displayed interval apart instead of whenever the GPU reaches them. In Phantom Blade Zero the displayed frame-to-frame change falls from 1.1 to 1.7 ms to 0.2 to 0.3 ms at 2×, 3× and 4×, with the 1% low 7 to 30 fps higher, for between none and about 4 ms more latency. It acts only once the ordering above is established, does nothing with hardware flip metering, and can be turned off with `fg_present_ahead=0` under `[FrameLimiter]` in `relimiter.ini`. Tested in Phantom Blade Zero only, with the hardware's flip metering hidden; other games and GPUs without the hardware have not been tested yet.
- **No catch-up after a late frame with frame generation.** When a real frame reaches frame generation late, for example after a game hitch, the next real frame is now held about one frame interval after it instead of following it closely, which frame generation would show as one short displayed frame. In CONTROL Resonant at 60 FPS with 2× the worst displayed error after a hitch dropped from about 5.6 to 1.7 ms. A frame is never held longer while the game's render thread is still waiting in its Present, because the next frame would then wait too.
- **Lower latency in games that simulate a frame ahead.** The FG input wait lead no longer counts the time a finished frame waits for the render thread to leave the previous Present, so it does not keep an extra frame queued between the game's simulation and render threads.
- **A GPU wait lead that follows the game's load.** In games whose next frame's GPU work queues behind the wait, the lead no longer measures ReLimiter's own release of the previous frame, so it falls again after a heavier scene instead of keeping the extra latency. Frames whose own late submissions decide when they are ready still count in full, so they are released early enough to be ready on time.
- **Better compatibility with other add-ons.** The FG input wait can qualify when other add-ons hook the DXGI factory or Streamline's swap chain, for example other ReShade add-ons or DXGI proxy DLLs. A Streamline plugin change during the process still requires a restart.
- **Dynamic MFG** keeps its own passthrough handling: the driver paces the game and the game's Reflex Sleep always reaches it. If automatic detection misses a game, `dynamic_mfg_passthrough=true` is a manual compatibility option.
- **Games that present on a different thread than their frame-start marker** (for example Gears of War: E-Day) can use the GPU waits once PC latency collection (`native_pcl_enabled=true`) has confirmed the hand-off with ETW frame IDs. Without collection these games keep their previous behavior.

### OSD, frame pacing and logging

- **Optional stall report.** With `hang_report=true` ReLimiter writes `relimiter_<exe>.hang.txt` and `.hang.dmp` next to the log when the game stops presenting frames (off by default; it costs nothing while off).
- **Frame Pacing and Jitter** replace PQI, its Breakdown and Smoothness, and work without PC latency collection, also with DLSS Frame Generation. **Frame Pacing** (formerly Display Pacing) shows, over the last 5 seconds, the typical and slowest frame time, the average and worst change from one frame to the next (jitter), hitches, and animation error, release to display, GPU residence and CPU hold where they can be measured. **Jitter** is the one-line figure of that average change: green under 8% of the frame interval, yellow under 16%, red above. The heading names what is measured: displayed frames from PC latency collection (ETW), from DXGI frame statistics without frame generation, or from ReLimiter's flip gate where DLSS Frame Generation presents from its own thread; with hardware flip metering, the real frames entering frame generation, because the generated frames are placed after ReLimiter and are not measured. Other frame generation is measured only with PC latency collection, and the readings say so. An INI or OSD preset that had PQI or Smoothness on gets Jitter on, and the old keys `osd_show_pqi`, `osd_show_pqi_breakdown` and `osd_show_smoothness` are dropped. The 1% Low and 0.1% Low tooltips now say that with frame generation they are the real-frame figure multiplied by the multiplier, an estimate of the displayed frames. A DXGI display time earlier than the frame's Present call, or not after the previous frame's display, leaves the frame unmeasured; Windows reports such times for most frames when it composes the game window (for example a game scaled by display scaling), and they used to show as long frames.
- **OSD anchors and OLED Care.** The OSD has inward-facing anchors and clockwise corner cycling. OLED Care offers manual and idle activation, with keyboard, mouse and XInput activity detection.
- **Quieter default log.** At the default `log_level=warn`, `relimiter_<GameName>.log` records only warnings and errors: something failed, data was lost, an INI value was invalid, or a developer setting is on. Messages that report normal events (device and swapchain capture, display and VRR detection, the first Reflex marker, route changes, Dynamic MFG passthrough, PC latency session lines and similar) are recorded at `info` level, and the NvAPI marker census at `debug`. Turn on **Advanced Logging** (`info`) before reproducing a problem.
- **Telemetry Logging** writes two capture families, `relimiter_pacing_*` and `relimiter_pacing_events_*`; see [Telemetry & Logging](https://github.com/RankFTW/ReLimiter/blob/main/docs/USER_GUIDE.md#telemetry--logging). The offline `analyze_pacing.py` analyzer reads them. Native PC latency event loss now marks a 2 s window instead of disabling measurement for the rest of the session.

### Fixes

- **The FG input wait can qualify when other add-ons hook** the DXGI factory or Streamline's swap chain.
- **Frame generation input wait keeps its route** after a Streamline binding change instead of rejecting every input for the rest of the session.
- **Frame generation caps no longer run below the cap on VRR.** Low framerate compensation was judged on the rendered frame rate instead of the frame rate the display receives. With a 30 Hz VRR floor, a cap of 30 rendered frames per second or fewer (60 FPS with 2×, 90 with 3×, 120 with 4× frame generation, or less) could be rounded up to whole refreshes: a 60 FPS cap with 2× ran at 55 FPS on a 165 Hz display. It is now judged on the displayed frame rate. A cap of exactly 30 FPS is no longer treated as below a 30 Hz floor either.
- **PC Latency with DLSS Frame Generation is measured on the real frame.** The generated frame was labelled real, so PC Latency and the real-frame telemetry described the generated frame shown about half an interval earlier. PC Latency now updates about one displayed frame after the display it describes.
- **Frame generation turned on while uncapped is recognized.** With Streamline compatibility (the default), DLSS Frame Generation enabled while no cap was set was never confirmed as presenting: the OSD showed it off, and a cap set afterwards paced the real frames at the full cap until frame generation was switched off and on again. Seen in Phantom Blade Zero. ReLimiter also keeps reading Reflex latency reports while uncapped with frame generation, so its diagnostics stay current.
- Hook and device lifetime fixes and shutdown safeguards.
- **A launch hang is fixed.** When a game, launcher or driver created and released a second Direct3D 12 device while the game was running (for example on a second graphics card), the game could freeze at the moment the device was released, with ReLimiter loaded. ReLimiter no longer takes references on the game's device wrapper at all: it works on the underlying device, and its device create and release handling ignores devices that are not the game's without waiting for the game's rendering.
- **[WIP] The pacer no longer fails to engage after some launches.** ReLimiter now has its own native Present entry that overlays and other add-ons cannot remove, so a launch in which another tool took over the Present call no longer leaves the pacer idle.
- **[WIP] Safer start-up.** Hooks are installed in batches, so the game's threads are frozen for fewer and shorter moments, from a protected installer thread that other tools cannot suspend (`hook_installer_thread=false` in `relimiter.ini` turns the thread off for a game that does not tolerate it; it is a compatibility switch, not a tuning option). ReLimiter also writes a start-up evidence file and keeps the previous log as `relimiter_<exe>.prev.log`.
- **[WIP] GPU wait gate fixes.** No GPU wait is queued before the thread that signals it is running, and a removed graphics device no longer leaves that thread spinning.
- **[WIP] Black screen with REFramework is fixed.** In Resident Evil Requiem with REFramework the game kept running with a black screen: ReLimiter kept calling a Present hook REFramework had already moved, and REFramework then skipped every frame. ReLimiter now calls whatever Present the game's swap chain uses at that moment, and it never patches another mod's hook.
- **[WIP] Lower latency with frame generation where a game splits its frame across GPU queues.** In Resident Evil Requiem with DLSS Frame Generation at the GPU limit, ReLimiter followed a GPU queue that does only a small part of each frame, took its idle time for a GPU short of work, and never held a frame back: two frames waited in the queue and PC latency was about 27 ms higher than with Reflex alone. ReLimiter now checks every frame that the queue it follows is the one the frame finishes on, and otherwise paces from the driver's reports. In Requiem PC latency drops by about 22 ms with the same frame rate and steadier frame pacing.
- **[WIP] Frame generation in Auto mode, and the right multiplier when ReLimiter missed the game's frame generation settings.** ReLimiter now reads whether DLSS Frame Generation is generating, and how many frames, from what Streamline tells the driver every frame. Games that set frame generation to Auto, such as Fatekeeper, now get frame generation pacing; before, it never engaged. A game whose frame generation settings ReLimiter did not see is capped with its real multiplier: a game generating 3x was capped as 2x. When frame generation stops generating but stays switched on (for example at the end of a Gears of War: E-Day benchmark pass), the cap is no longer divided by the multiplier. Frame generation is also recognized within a fraction of a second instead of three seconds.
- **[WIP] No lasting extra latency after a pause menu with frame generation at the GPU limit.** In Resident Evil Requiem with DLSS Frame Generation and the GPU as the limit, a trip to the pause menu could leave ReLimiter holding frames that the GPU had no time for. That built a queue that stayed, and PC latency remained 3 to 5 ms above Reflex alone. ReLimiter no longer holds a frame once its budget for holds is used up. In Phantom Blade Zero with 2x frame generation and no cap, this also gives about 3.5% more frame rate with the same frame pacing.
- **[WIP] ReLimiter loads again in games that release their first Direct3D device at start-up.** ReShade unloads its add-ons when a game releases its last device and loads them again with the next one. After a launch that ended during start-up (a crash, or the game closed while it was still loading), ReLimiter stayed registered through that unload, and ReShade then refused to load it ("Failed to register add-on, because it provided an invalid module handle!"): the game ran without ReLimiter. Seen in Dragon Age: The Veilguard.
- **[WIP] No repeating short-long frame pattern at a cap with frame generation.** In Dragon Age: The Veilguard with DLSS Frame Generation at its automatic VRR cap, ReLimiter could release real frames early in a pattern that repeated every five or six frames and lasted for many seconds, so displayed frames alternated between short and long. A held frame that only fills time the GPU would spend waiting at the cap anyway no longer counts against ReLimiter's hold budget, so a shortfall left over from a heavy moment is repaid within a few frames instead of moving frames off their slots for seconds.
- **[WIP] Frame generation holds its cap after a heavy moment.** In Dragon Age: The Veilguard with DLSS Frame Generation at its automatic VRR cap, ReLimiter could keep frames waiting for longer than the game allows after a heavy moment: frame generation returns the game's next Present only once the frame before it has been released, and the game starts its next frame right after that, so each long wait delayed the next start. For about 20 seconds the game then ran at 68 instead of 78 fps, with about 15 ms more latency. ReLimiter now ends each wait early enough for the game's next start, measured from the game's own frame times, and does nothing where those times show the game does not wait (Gears of War: E-Day, Phantom Blade Zero, CONTROL and Resident Evil Requiem run a frame ahead).
- **[WIP] Frame generation pacing in 007 First Light.** With DLSS Frame Generation on, ReLimiter stayed on "Getting ready..." and never held frames. Before each frame the game checks its swap chain with a test call that presents nothing. ReLimiter took that check for the frame's Present, so the real Present that followed could not be matched to its frame. Test calls are now ignored, and the frame goes to the Present that shows it.
- **[WIP] A heavy moment no longer keeps latency up for minutes where few frames can be timed.** ReLimiter keeps a lead long enough for a game's rarest slow frames, remembered for about 2,000 frames. That memory advanced only on frames whose timing it could use, so in a game where few qualify (Resident Evil Requiem with frame generation) a pause menu's slow frames kept the lead about 13 ms longer for minutes of play. The memory now advances on every frame, and frame generation keeps its own, apart from the one used without it.
- **[WIP] Pacing in Cyberpunk 2077.** With DLSS Frame Generation on, ReLimiter stayed on "Getting ready..." and never held frames; without it, frames were held on the CPU instead of on the GPU. The game hands each frame's Present to whichever of its worker threads is free, and ReLimiter expected every frame on the thread that presented the first. Frames are now followed by who they are, whatever thread presents them.
- **[WIP] Smooth pacing on every launch without frame generation.** In Cyberpunk 2077 without DLSS Frame Generation, about one launch in three kept frame-to-frame jitter at the level of NVIDIA's own limiter for the whole session, alt-tabbing included. ReLimiter's guard against ending a hold inside the next frame's GPU work waited for proof that it could step aside, and its own limit kept that proof from ever arriving: every frame reached its wait too late to be held. The guard now steps aside unless it sees the next frame's GPU work running beside the wait, and comes back at once when it does.
- **[WIP] Dynamic frame generation is named on the OSD.** With DLSS Frame Generation in Dynamic mode the frame generation line reads "Dynamic", and the pacing summary says that frame generation paces its own frames there instead of giving a generic reason.
- **[WIP] No extra latency after a loading screen.** In Cyberpunk 2077 with DLSS Frame Generation, two slow frames while the benchmark's scene loaded kept ReLimiter's lead at its limit for the first 25 seconds, with 15–18 ms more PC latency; without frame generation, loading-screen frames raised it again after an alt-tab. The lead that covers a game's rarest slow frames now learns only from frames ReLimiter started on time, weighs each one with the GPU time of its own scene, and leaves out frames no lead could have covered.

### Changed

- **Pacing test mode (developers).** A new developer setting, `pacing_test_mode` (needs `developer_settings=true`), says who paces, for comparison captures: `off` (default, ReLimiter paces), `reflex_only` (ReLimiter paces nothing and the game's own Reflex runs) and `driver_limiter` (the cap goes to NVIDIA's Reflex driver limiter and ReLimiter holds nothing; where the limiter cannot apply, the game runs as it is and the pacing state says `driver_limiter_unavailable`). It is never entered automatically, and an old INI never sets it.
- **Pacing summary.** While a test mode is on, the main view names it instead of the usual pacing line.

### Removed

- **Settings and INI keys.** The Pacing method selector (`pacing_method`), the GPU smoothing allowance (`gpu_present_gate_slack_us`), the Frame-Time Adaptation controls (`adaptive_smoothing`, `smoothing_percentile`, `smoothing_window`, `smoothing_release_speed`, `smoothing_bias_us`), `gpu_present_gate_mode`, `gpu_present_gate_max_delay_us`, `estimator_a_mode`, `estimator_a_fixed_reserve_us`, `native_arrival_predictor_mode`, `presentation_gate_location`, `adaptive_deadline_reserve_mode`, `gpu_readiness_observer`, `reflex_pre_sleep_pacing`, `reflex_gpu_combined`, `gpu_present_gate_phase_controller`, `gpu_present_gate_hold`, `marker_gate_bypass`, `adaptive_cycle_trial`, `ready_present_*`, `readiness_phase_*` and `dmfg_output_cap`. ReLimiter ignores old keys and drops them when it rewrites the INI.
- **Pacing settings of earlier 4.0 test builds.** Adaptive cap (with its fit choice, OSD line and `Show on OSD`), Smoothing on or off, Output override, Bypass Reflex Sleep, Source placement, Driver low latency off, Marker forward order, the lead coverage, lead spike floor and FG late-frame spacing switches, GPU queue wait render queue, GPU wait release headroom, GPU wait A/B blocks, GPU-paced cadence, the stall injector, the measurement experiments (the GPU start and priority probes, the presenter probe, the every-frame Sleep status) and the pacer's own on/off switch no longer exist as settings or INI keys. ReLimiter always behaves as these did at their defaults, with the Adaptive cap off. An INI that still has them is read once, the keys are ignored and dropped (configuration version 6; see **Settings migration**), and nothing in it enters a test mode.
- **The earlier pacing mechanisms of the 4.0 test builds.** The overload pause (the panel message `Hold off: overload`), the render handoff limit, the pre-Sleep placement with its learned margin (the placement `pre_sleep`), the Adaptive cap with its period steps and OSD line, GPU-paced cadence, the held GPU floor and rhythm, the native present hold, the stall injector and the measurement experiments are gone, with the code behind them. ReLimiter paces as these did at their defaults. The pacing capture rows (`relimiter_pacing_*`) lose the seven columns only these mechanisms filled (`predicted_render_us`, `governor_step`, `governor_interval_us`, `plan_signal_advance_us`, `pre_sleep_margin_us`, `gpu_first_submit_qpc` and `gpu_start_qpc`), and the events file no longer writes the event types `stall_injected`, `governor_step` and `rung_feasibility`; earlier captures still analyze.
- **Experimental pacing paths:** Pace before Reflex Sleep, the combined Bounded GPU + pre-Reflex mode, the GPU deadline phase controller, the CPU Present hold, Bypass CPU marker hold and the tier readout on the Limiter OSD line.
- **Legacy CSV families.** The seven older capture families (`relimiter_frames_`, `relimiter_pcl_`, `relimiter_timeline_`, `relimiter_presents_`, `relimiter_present_associations_`, `relimiter_provenance_`, `relimiter_gpu_observations_`) and the scripts that read them are gone. Telemetry Logging writes only `relimiter_pacing_*` and `relimiter_pacing_events_*`. Old captures remain readable with older versions of the scripts from version control.
- **MCP live debugging:** the `RELIMITER_ENABLE_MCP` build option, the live telemetry producer and the stdio bridge are gone.

### Known limitations

- The GPU waits (GPU queue wait and FG input wait) need the 64-bit addon, DX12 and native Reflex markers. The GPU queue wait without frame generation also needs a VRR display.
- **Only 64-bit DirectX 12 with NVIDIA Reflex is tested live with the new pacing core.** Not tested: the Present-based fallback (games without Reflex, all 32-bit games), DX11, Vulkan and OpenGL games, fixed-refresh (non-VRR) displays and Dynamic MFG. Compatibility can vary between games, particularly older Vulkan titles.
- **Frame generation on Vulkan is not held after the source wait** (`source_only`, reason `api`). The cap and the frame generation multiplier apply, but the FG input wait needs DX12, so real frames reach frame generation with the game's own frame-time variation. This can look uneven when the game is close to its GPU limit.
- **Telemetry Logging records frame rows only in DXGI games** (DX10, DX11, DX12). In Vulkan, OpenGL and DX9 games the `relimiter_pacing_` file has only its header; the events file is still written.
- ReLimiter cannot remove shader-compilation, loading or other isolated game stalls, and no setting guarantees that every displayed frame meets its target.
- Cross-thread games (frame-start marker and Present on different threads) need PC latency collection to use the GPU waits; see [Optional PC Latency Measurement](https://github.com/RankFTW/ReLimiter/blob/main/docs/USER_GUIDE.md#optional-pc-latency-measurement).
- Frame generation switched on in the game takes a few moments to qualify; until then nothing is held (`fg_unqualified`).
- **Frame generation that paces its own frames is held only while ReLimiter's ordering of the render queue holds** (`source_only`, reason `fg_route_unsupported` until then). DLSS Frame Generation does this when hardware flip metering is not in use: it presents from its own thread and queue. ReLimiter orders the game's render queue behind the generated frame's Present and, at a cap, holds the real frames once that is established; until then, and wherever it cannot be established, the cap and the multiplier apply and real frames reach frame generation with the game's own frame-time variation. At 3× and 4× DLSS Frame Generation presents the first generated frame before it lets the render queue go, so ReLimiter adds no wait of its own there and follows the frames; the hold acts as at 2×. This is tested at 2× in Phantom Blade Zero and Gears of War and at 3× and 4× in Phantom Blade Zero, with the hardware's flip metering hidden; GPUs without hardware flip metering and other games have not been tested yet.

### Rolling back to 3.3.5

1. Close the game.
2. Download `relimiter.addon64` (and `relimiter.addon32` for 32-bit games) from the [3.3.5 release](https://github.com/RankFTW/ReLimiter/releases/tag/v3.3.5) and replace the 4.0.0 files next to the ReShade DLL.
3. Keep `relimiter.ini`. 3.3.5 reads the settings it knows, such as the cap, the background and FG-off caps, the OSD layout and keybinds, uses its own defaults for the rest and leaves the 4.0.0 keys in the file. To start 3.3.5 from its defaults instead, delete `relimiter.ini` before launching the game.
4. Updating to 4.0.0 again later keeps the file: it still records `config_version=6`, so the one-time migration does not run again, and keys 4.0.0 no longer uses are dropped.

## 3.3.1

### 64-bit

#### Frame Pacing
- **[WIP] Enabled Estimator A across normally paced Frame Generation modes** — Removed the `estimator_a_static_2x` opt-in and FG multiplier, Smooth Motion, and transition eligibility gates. No-FG and FG retain separate estimator buckets, while all normally paced FG modes share the FG bucket; Dynamic MFG passthrough remains outside the deadline path.
- **[WIP] Added configurable Frame-Time Adaptation release speed** — A new 0.25×–4× control scales only the bounded downward release after a sustained workload drop. The default 1× preserves the existing 0.05%-of-effective-interval cap per accepted report, while confirmation and Present/queue pressure guards remain unchanged. Live tuning retains the accumulated windows and applied offset.
- **[WIP] Raised the experimental Active adaptive deadline-reserve cap to 300µs** — The narrowly scoped canary retains Shadow as the default, Active as opt-in, the 500µs diagnostic proposal bound, 32-sample warm-up, configured-Bias fallback, and the existing telemetry schema.
- **[WIP] Added opt-in Active adaptive deadline-reserve canary** — Shadow remains the default. Active substitutes the latest completed exact-frame rolling-p99 proposal after a 32-sample current-generation warm-up, falls back to the configured Bias after resets, and applies an initial 250µs safety cap while retaining the 500µs diagnostic proposal bound. Canonical timeline rows now export applied reserve, mode, authority, fallback reason, sample count, and cap state.
- **[WIP] Moved Frame-Time Adaptation to unique keyed CPU/GPU service authority** — The controller drains unseen Reflex reports in source order, compares paired corrected CPU stages with GPU service, and never adds overlapping spans. GPU-active execution is authoritative when available; elapsed GPU time is fallback-only because it includes idle bubbles. Limiter-influenced `gpuFrameTimeUs` and corrected workload trend remain diagnostic.
- **[WIP] Added keyed NvAPI report capture** — `relimiter_gpu_observations_*.csv` now records every accepted report's raw CPU, Present, driver, queue, and GPU timestamps through the existing nonblocking telemetry worker so adaptation inputs can be reconstructed independently.
- **[WIP] Replaced Reflex-driven Adaptive Smoothing with Frame-Time Adaptation** — Interval adaptation now consumes unique keyed workload reports rather than repeating delayed scalar snapshots. Current source-report identity, corrected CPU/GPU authority, controller residence, and gate hold are appended to scheduler CSV while existing INI keys and the historical CSV prefix remain compatible.
- **[WIP] Added adaptation source telemetry** — Scheduler captures now append `adaptation_sample_sequence` and `adaptation_frame_time_us` so freshness, duplicate rejection, and controller input can be audited directly.

#### Bug Fixes
- **[WIP] Hardened hook, scheduler, worker, and unload lifetimes against CTDs** — ReShade lifecycle exports now use the correct undecorated cdecl ABI on Win32, full initialization and teardown no longer run from `DllMain`, process-wide crash/WER suppression was removed, and a private module reference prevents execute-after-unmap when a host skips orderly uninitialization. Hook shutdown now closes installation/callback admission, interrupts scheduler waits, and drains admitted callbacks; the disabled MinHook trampolines and addon module deliberately remain mapped until process exit to close the otherwise-unobservable detour-prologue race; clean ReShade startup reloads reactivate those retained records, while incomplete rundown remains fail-inert until restart. Marker/Present producers share one nonblocking scheduler owner; marker history is fixed-capacity and allocation-free; auxiliary swapchains no longer drive enforcement; DXGI stats use synchronized COM lifetimes; Streamline compatibility no longer calls non-thread-safe GetState out of band; and all OSD/telemetry/DLSS/NGX workers have explicit stop/join ownership. Timing and FG inputs are finite/range checked, callback exception boundaries are hardened, and Release builds restore `/GS` stack-cookie protection.
- **[WIP] Restored static-FG Frame-Time Adaptation when Reflex cadence fields are absent** — New NvAPI reports can advance stage-local CPU/GPU workload adaptation even when `gpuFrameTimeUs` is zero; cadence consumers remain disabled for those workload-only reports. Positive current-lifetime Reflex AI work provides a conservative static-2x fallback when Streamline state was missed, including fixed pacing, while explicit Streamline Off and richer multiplier sources retain priority. GetLatency resolution retries after late NvAPI load; marker-only games may establish the initial device without raw COM pointer equality, while later replacements use canonical `IUnknown` identity and the exact presenting D3D device owns destruction and bound sleep-mode restore state. Producer changes cannot restart adaptation sequence identity. Streamline mode changes clear prior AI/runtime evidence and rearm inference. Smoothness resets across target, FG, pacing-mode, enforcement-path, and asynchronous lifecycle changes and ignores predictor-cold transition frames.
- **[WIP] Fixed Estimator A multi-interval pipeline-depth oscillation** — Early SimulationStart enforcement can produce a valid release-to-Present lead longer than 1.5 source intervals in threaded or frame-generated pipelines. The old interval-relative guard repeatedly switched between Estimator A and the substantially different legacy wake, producing cyclic overshoots and catch-up undershoots. Valid multi-interval predictions now retain authority in a separate presentation-phase chain; prediction/reserve deltas move the exact gate deadline without modulating source release cadence or contaminating legacy deadline and miss accounting. Producer-epoch/controller-generation validation and cancellable gate holds prevent lifecycle flushes from retaining an obsolete phase. The fixed reserve still must fit the presentation gate's hold-safety budget.
- **[WIP] Replaced end-to-end adaptation spans with paired service authority** — SimulationStart-to-PresentStart and RenderSubmitStart-to-PresentStart can include thread-lag or inter-stage residence. Adaptation now uses corrected SimulationStart-to-SimulationEnd and RenderSubmitStart-to-the-earliest-valid-RenderSubmitEnd-or-PresentStart boundary. Complete local marker-hook residence, including scheduler sleep and controller work, is removed once from only the CPU stage containing the limiter.
- **[WIP] Fixed RTSS-supplied SimulationStart being rejected before enforcement selection** — Games with a partial direct NvAPI marker stream could expose valid driver-visible SimulationStart through RTSS, but ReLimiter discarded every RTSS-originated call before marker accounting and incorrectly fell back to RenderSubmitStart. ReLimiter now admits only nonzero RTSS SimulationStart after a 32-marker direct-game warm-up and only when no direct SimulationStart exists; RTSS alone still cannot select marker enforcement.
- **[WIP] Removed the Estimator A/overload feedback loop** — Scheduler overload is a diagnostic miss-EMA state and no longer hard-disables Estimator A. Exact tracking and authority remain continuous through ordinary overload instead of alternating between Active, overload fallback, and a 32-frame reacquisition delay.
- **[WIP] Fixed RenderSubmitStart and marker-loss fallback pacing** — The legacy predictor now opens frames at the resolved enforcement marker instead of always requiring SimulationStart, and predictor history resets before a new producer's first marker. Dispatcher-requested Present fallback can bypass stale source-presence guards. PCL flow expires after the marker timeout but late tail markers from an already admitted slow frame remain valid; NvAPI marker admission/fallback state resets with the producer epoch and predictor/scheduler consume one resolved marker snapshot.
- **[WIP] Removed controller-owned gate hold from adaptation pressure** — Exact source-frame presentation-gate residence is subtracted from Present duration and Present-to-GPU-end guards. Oversized pressure is retained as blocking evidence instead of being converted to missing zero, and rejected stale gate targets no longer train the adaptive reserve.
- **[WIP] Removed long-run fractional-QPC deadline drift** — The VRR deadline and Estimator A phase now share a fractional-tick interval accumulator that carries sub-tick remainders until a deliberate phase reanchor.
- **[WIP] Fixed Active reserve cap misses being hidden from diagnostics** — Adaptive-reserve miss EMA now evaluates the exact reserve applied to the completed frame instead of the uncapped proposal, so configured-fallback and 250µs cap misses remain visible without changing scheduling authority or the timeline schema.
- **[WIP] Accelerated Frame-Time Adaptation recovery after workload drops** — A validated 52-second recovery tail spent only 7.2% of lower-target reports eligible to release because ordinary 2.4–2.7 ms Present spans exceeded the prior 25% active-interval pressure threshold. The threshold is now 35%, allowing 99.0% of that captured tail while retaining queue, pipeline-latency, and unusually long Present guards.
- **[WIP] Fixed Frame-Time Adaptation extensions never decreasing after workload drops** — Downward pressure guards were evaluated against the unadapted base interval, so ordinary Present and GPU latency could reject every release frame even while the rolling percentile stayed lower. Guards now use the interval currently being enforced, and intermittent pressure pauses release without erasing persistent lower-target confirmation.
- **[WIP] Removed controller-owned time and GPU idle bubbles from adaptation authority** — NvAPI records the active CPU marker before ReLimiter performs local pacing work. The controller now retrieves complete marker-hook residence by exact producer/frame identity and subtracts it once from the containing CPU stage. `gpuActiveRenderTimeUs` replaces raw elapsed GPU occupancy when available, preventing controller work or pacing-created idle from steadily ratcheting the interval despite execution headroom.
- **[WIP] Fixed Frame-Time Adaptation workload spans being scaled down by QPC conversion** — NvAPI latency-report timestamps are already expressed in driver-domain microseconds. Treating them as local QPC ticks divided CPU/GPU demand and Present pressure spans by 10 on a 10 MHz QPC system, leaving the adaptation percentile near 1 ms. Raw report differences are now consumed directly.
- **[WIP] Stabilized Frame-Time Adaptation workload transitions** — Adaptation no longer quarters its percentile window when the separate legacy predictor detects a regime change. Isolated high outliers remain rejected, but eight consistent high samples rewarm the workload distribution so a real sustained scene change cannot be discarded forever. Downward release still requires 32 persistent lower-target reports and a bounded slew, while producer/path lifecycle resets clear stale authority.
- **[WIP] Fixed Keep Game Focused not working until toggled off/on** — In DX11 games with splash screens or launchers, Focus Lock was installing on the wrong window. Now automatically re-installs when the game window changes.
- **[WIP] Fixed Background FPS and FG-Off caps not working in Dynamic MFG mode** — Both caps now correctly apply when using driver-level Dynamic MFG. Background cap activates when alt-tabbed, FG-Off cap activates when Frame Generation disables in menus.

### 32-bit (New)

ReLimiter now supports 32-bit games with a dedicated `relimiter.addon32`. Place it in the game folder alongside ReShade's `d3d9.dll` (DX9) or `dxgi.dll` (DX10/DX11).

#### Supported Games
- DX9 32-bit — Source Engine (CS:S, HL2, L4D), older Unreal Engine 3 titles, emulators, any 32-bit DX9 game that ReShade supports
- DX10/DX11 32-bit — Older titles using DXGI (rare but supported)

#### What Works
- Frame limiting with VRR-aware pacing (same precision sleep as 64-bit)
- G-Sync/VRR detection and ceiling-margin targeting
- Background FPS cap (alt-tab detection)
- OSD overlay (FPS, 1%/0.1% Low, Frametime, Graph, PQI, GPU Temp/Clock/Usage, VRAM, CPU, RAM)
- VSync override (DX9: applied at game start/resolution change. DX11: applied immediately)
- GPU monitoring via NvAPI (temp, clock, usage, VRAM)
- Fake Fullscreen, Blackout, Window Mode, Monitor Selector
- Config persistence (shared INI format with 64-bit)
- Shared OSD presets

#### Not Available (64-bit only features)
- DLSS quality/resolution info
- Frame Generation detection and pacing
- Reflex marker interception
- Adaptive Smoothing
- Streamline hooks
- Focus Lock (causes DWM throttling issues on DX9)
- Flip Model Override (DX9 doesn't use DXGI swap effects)

#### Known Limitations
- VSync override on DX9 requires a game restart or resolution change to take effect
- Monitor selector doesn't work in DX9 exclusive fullscreen (use Fake Fullscreen first)
- RENDER pipeline indicator shows "n/a" (no DXGI frame statistics on DX9)


## 3.3.0

### UI
- **DLSS Info Hooks toggle** — New option in Advanced to disable NGX pipeline hooks if they cause crashes in certain games. When off, DLSS quality/resolution/features are hidden from the OSD but FPS cap, FG detection, and pacing continue to work normally. On by default.
- **Improved status labels** — "Proactive Streamline Hooks" and "DLSS Info Hooks" now show "(Enabled)", "(Disabled)", or "(Restart required)" based on actual state rather than always showing restart required.
- **INI file reorganized** — Settings are now written in logical groups (Core, Screen, OSD, Adaptive Smoothing, Frame Generation, Advanced) for easier manual editing.
- **Removed stale dmfg_output_cap from INI** — This unused setting is no longer written to the config file.


## 3.2.9

### OSD
- **Fixed DLSS preset showing gibberish for "Latest Recommended"** — Now correctly shows "Auto" for SR, RR, and FG when Latest Recommended is selected in the driver profile.
- **Dynamic MFG shows target FPS on OSD** — The FG label now shows your configured target from the driver profile (e.g., "FG: Dynamic 6x [300]").
- **Dynamic MFG telemetry improved** — CSV recording now includes GPU render time and FG overhead when in Dynamic MFG passthrough mode.


## 3.2.8

### Frame Generation
- **Driver-forced MFG support** — When Multi-Frame Generation is forced via NVIDIA Profile Inspector or NVIDIA App (e.g., 5x or 6x), ReLimiter now detects the real multiplier from the driver profile and paces accordingly. FPS cap, adaptive smoothing, OSD multiplier display, and 1%/0.1% low calculations all use the correct driver-set value. Previously only the in-game multiplier was detected, causing the FPS cap to not work and the OSD to show the wrong multiplier.
- **Dynamic MFG auto-detected** — When Dynamic MFG is configured in the driver profile, ReLimiter automatically enters passthrough mode. No manual toggle needed — the "Dynamic MFG" section has been removed entirely. The Target FPS slider is disabled and shows the driver-configured target. Set your FPS target via NVIDIA App, RHI, or Profile Inspector when using Dynamic MFG.

### OSD
- **Fixed OSD showing FG active when it's off** — Some games report FG as configured at the API level even when disabled in-game. The OSD now cross-checks with the driver's AI frame time — if the GPU is reporting data but no interpolated frames are being produced, shows "off" automatically. No manual toggle needed.
- **Fixed DLSS showing incorrect quality on launch** — Some games reported the output resolution as render resolution during early frames, causing false "DLAA" detection and wrong quality display. Now only accepts actual render dimensions from the DLSS pipeline.
- **Smoother FPS counter** — FPS display now updates twice per second instead of every frame, eliminating the unreadable flickering at high frame rates. Output FPS shown as integer, render FPS with one decimal.
- **FG preset always visible** — The FG preset letter (e.g., FG=B) now shows on the OSD as soon as the FG DLL is loaded, without needing to toggle DLSS off and on first.
- **DLSS quality names match RHI** — Custom resolution ratios now use the same names as RHI (DLAA Alt, Quality+, Performance-, etc.) instead of the old naming scheme.

### Bug Fixes
- **Fixed Fake Fullscreen leaving games in a small window** — Games that go fullscreen after swapchain creation (RE2, RE3, Village, and other RE Engine titles) were left in a tiny windowed state. The fullscreen block now correctly applies the borderless resize to fill the monitor.
- **Flip Model Override now shows "(Not supported)" instead of stuck "(Restart required)"** — When the upgrade fails because the game is incompatible (MSAA, GDI interop, etc.), the label now correctly indicates the game doesn't support it rather than endlessly asking for a restart. Shows "(Native)" when the game already uses flip model.

### Screen
- **Sticky monitor selection** — When you select a display in the Screen section, the choice is now saved and automatically re-applied after alt-tabbing. Previously the game would bounce back to its default monitor on focus regain.
- **Background FPS minimum lowered to 20** — Previously snapped to 30 minimum.

### UI
- **Proactive Streamline Hooks toggle** — New option in Advanced settings. Enable this per-game if Frame Generation detection is incorrect (showing on when off, or not detecting when on). Requires a game restart. Most games don't need this — only enable if FG pacing info is missing or wrong. May break FG in some games if enabled unnecessarily.


## 3.2.7

### Screen
- **Keep Game Focused** — New toggle that prevents the game from detecting focus loss when you alt-tab. Audio and game logic continue running in the background — handy for cutscenes. The background FPS cap still applies independently. Found in the Screen section. May not work with UWP/Game Pass titles.

### Bug Fixes
- **Fixed FG not working in Avowed** — Proactive Streamline hooks were incorrectly forced on for this game, preventing Frame Generation from producing frames. Now uses the default safe path.


## 3.2.6

### Frame Generation
- **Fixed FG divisor stuck on when FG is disabled** — Some games (Forza Horizon 6, 007 First Light) reported FG as configured at the Streamline API level even when the user had it off in-game. The scheduler was applying a 2x divisor incorrectly, halving the effective FPS target. The FG divisor now requires the DLSSG mode to be explicitly On before applying, preventing false positives from stale configuration data.


## 3.2.5

### Frame Generation
- **Fixed FG not working in multiple games** — Proactive Streamline hooks were breaking Frame Generation in games like LEGO Batman, Clair Obscur, and Neverness to Everness. ReLimiter now uses passive GetState polling for all FG detection, which is compatible with all games. The Streamline Compatibility toggle has been removed from the UI — it's always on. No user action needed.

### OSD
- **VRAM color-coded by usage** — Green under 75%, yellow at 75–90%, red over 90%. Matches the existing GPU temp color coding.

### Bug Fixes
- **Fixed crash dumps being created on game exit** — Some games (Clair Obscur, Cronos) would create memory dump files when closing. This was a harmless post-unload crash caused by the game calling into freed memory after ReLimiter unloads. Crash dump creation is now suppressed during shutdown.


## 3.2.4

### Frame Generation
- **Fixed games incorrectly entering DMFG passthrough** — Games like Clair Obscur that use DLSS FG in "Auto" mode were being auto-detected as Dynamic MFG, causing ReLimiter to disable pacing entirely. DMFG passthrough now only activates when the user explicitly enables the "DMFG Compatibility" toggle. If you're using DMFG and previously relied on auto-detection, re-enable the toggle manually.
- **Removed render FPS display in DMFG mode** — The render FPS shown in parentheses was unreliable when DMFG is active (wrong multiplier data). The OSD now shows output FPS only in DMFG mode.

### UI
- **Dynamic MFG section always visible on DX12 games** — No longer hidden until DMFG is detected. The section is now accessible on any DX12 game so you can enable the toggle regardless of how DMFG is configured (in-game, NVIDIA App, or Profile Inspector). Clear warnings explain that the toggle does not enable DMFG — it only hands pacing to the driver when DMFG is already active.


## 3.2.3

### Adaptive Smoothing
- **Fixed adaptive smoothing not activating in some games** — Games that only send RENDERSUBMIT_START markers (e.g. Greedfall 2) or report invalid GPU render times during initialization no longer prevent adaptive smoothing from working. The feature now activates on any enforcement path as long as GPU timing data is available.

### Frame Generation
- **FG-Off FPS Cap** — New option to automatically cap FPS when Frame Generation disables (menus, pauses, cutscenes). Prevents the GPU from ramping up and generating heat/noise on uncapped non-FG frames. Configurable from 30–120 FPS in the OSD, or set `fg_off_fps` in the INI. Disabled by default. (suggested by Recoincidence)
- **Fixed OSD showing wrong FG multiplier when FG is off** — Some games caused the OSD to keep displaying "4x" after FG was turned off. The OSD now correctly shows "off" when Frame Generation is disabled.


## 3.2.2

### Streamline Compatibility
- **Full FG support for affected games** — Games with Streamline Compatibility enabled (e.g. Neverness to Everness) now have full Frame Generation support including correct FG multiplier, output FPS display, and adaptive smoothing. Achieved by polling GetState with the game's viewport instead of hooking it.


## 3.2.1

### Bug Fixes
- **Fixed FG and RR not working in some Streamline games** — Proactive hooking of Streamline's SetOptions/GetState functions was disrupting the FG pipeline in games like Neverness to Everness. A new "Streamline Compatibility" toggle under Advanced disables the problematic hooks. Auto-enabled for known affected games, can be manually enabled for others. Existing games are unaffected — the toggle defaults to off.
- **Fixed per-frame CreateFeature spam** — Games that call NGX CreateFeature(FG) every frame (instead of once at init) no longer cause constant FG state toggling, scheduler flushes, and log flooding. A cooldown prevents GetState from revoking FG state immediately after creation.


## 3.2.0

### Screen
- **Monitor Blackout** — Black out all non-game monitors with a single keybind or checkbox. Covers secondary displays with topmost black windows that are click-through and hidden from Alt+Tab. Automatically hides when you alt-tab out and restores when you tab back in. Keybind shared across games when shared presets are enabled.


## 3.1.9

### Adaptive Smoothing
- **Median-based outlier rejection** — Extreme render time spikes (shader compilation, streaming hitches, driver stalls) are now filtered before entering the P99 window. Prevents a single spike from inflating the smoothing offset for hundreds of frames.

### Performance
- **Buffered logging** — Log writes are now collected in a ring buffer and flushed to disk every 500ms on a background thread. Eliminates the periodic frametime heartbeat pattern caused by synchronous file I/O on the render thread when advanced logging was enabled.
- **Logging resets on launch** — Advanced logging and telemetry recording now default to off on every game launch. Must be manually enabled each session. Prevents users from accidentally leaving verbose logging on and impacting performance.

### UI
- **Context-aware settings** — Adaptive Smoothing section only shows on DX12 games. Dynamic MFG section only shows when DMFG is active. DLSS OSD checkboxes only show when DLSS is detected. Keeps the UI clean for games that don't use these features.


## 3.1.8

### DLSS Info on OSD
- **Quality level, resolution, and active features** now shown on the OSD. See which DLSS mode you're running (Quality, Balanced, Performance, Ultra Perf, DLAA), the render and output resolution, and whether SR, RR, or FG is active. Every mode shows its render percentage (e.g. "Quality (67%)", "Balanced (59%)").
- **Custom resolution detection** — Recognises NVIDIA App custom scales like DLAA Lite (88%), Ultra Quality+ (83%), and High Quality (72%). Non-standard ratios set via Profile Inspector or NVIDIA App show as "Custom (XX%)".
- **Preset letters** — Shows the active DLSS preset for SR, RR, and FG. Reads driver overrides from NVIDIA App in real time. When no override is set, shows the SDK default (e.g. K for Quality, M for Performance, E for Ray Reconstruction).
- **DLL versions** — Shows DLSS SR, RR, FG, and Streamline DLL versions on the OSD (toggleable) and always in the ReShade settings panel. Useful for verifying which DLSS version a game is running.
- **Everything updates in real time** — Change quality mode, toggle RR on/off, switch presets in NVIDIA App mid-game — the OSD reflects it immediately.
- **DLAA detection** — Automatically detected when render resolution matches output resolution, regardless of what the game reports.
- SR and RR are shown as mutually exclusive (RR replaces SR when active). FG preset only shown when a preset is actually set.

### Scheduler
- **Fixed stutter when marginally GPU-bound** — When the game is right at the FPS target and occasionally misses a deadline, the scheduler now re-anchors cleanly. Eliminates the gate hold spike that caused a visible stutter every few frames in borderline GPU-bound scenarios. (lazorr410)

### Adaptive Smoothing
- **Configurable bias offset** — New slider (0–1000µs) adds a constant offset on top of the computed P99 smoothing. Useful for games with spiky render times where the automatic offset isn't quite enough.

### Frame Generation
- **Improved FG detection for Streamline games** — Games like Horizon Remastered that never confirm FG through Streamline's GetState are now detected via NGX CreateFeature. Fixes FG not being recognized and the limiter fighting the FG system.
- **FG pacing info** — When Frame Generation is active, the ReShade settings panel shows the FG multiplier and the native frame budget (e.g. "FG Pacing: 2x | Native: 60 fps").

### OSD Presets
- **Preset cycling keybinds** — Bind keys to cycle through OSD presets (Min → Med → Full → user presets) without opening the ReShade UI. Works in-game with the overlay closed.
- **Shared presets across games** — OSD presets and cycling keybinds can be shared across all games via a global presets file. Set up your presets once, use them everywhere. Enabled through RHI.

### Performance
- **Reduced render thread overhead** — DLL version reading, 1%/0.1% low FPS sorting, and hardware monitoring all moved to background threads. The render thread now only handles what it absolutely must: scheduling, gate, and OSD drawing.
- **Fixed periodic stutter on DX11 games** — Hardware monitoring was running NVAPI calls on the render thread every second. Now runs on a dedicated background thread.
- **Fixed 2-second frametime spikes and VRR flicker** — G-Sync state and VRR ceiling polling moved from every 2 seconds to once at startup and on display changes only.

### Bug Fixes
- **Fixed Vulkan games not working** — An extra DLL in the import table was preventing ReShade from detecting Vulkan swapchains. Version reading now uses fully dynamic loading with zero import table impact.
- **Fixed crash in Crimson Desert** — NGX hooks were creating a double-hook chain that crashed during FG initialization. Now only hooks the NGX runtime entry point, with feature DLLs as a fallback.
- **Fixed crash in Death Stranding 2** — Games that send Reflex markers but not the type ReLimiter listens for now correctly fall back to present-based pacing.
- **Fixed wrong DLSS version on Streamline games** — Streamline wrapper DLLs were being read instead of the actual DLSS DLLs.
- **Fixed "Custom" quality showing on ultrawide** — Quality detection now scales with output resolution so ultrawide displays match correctly.
- **Fixed ReShade UI checkbox wrapping** — Checkboxes now correctly wrap to the next line when the panel is narrow.

### UI
- **ReShade panel info** — Full DLSS status (quality, features, resolution, presets, versions) always visible at the bottom of the settings panel.
- **Expanded keybind support** — Bracket keys, punctuation, arrow keys, and numpad keys now work for all keybind slots.


## 3.1.7

### Scheduler
- **Fixed transition stuttering** — The scheduler no longer switches between two different formulas when the GPU goes from keeping up to falling behind. One unified formula handles both cases, eliminating the stutter that happened at every transition. (lazorr410)
- **Smoother catch-up after dropped frames** — When a frame takes too long, the deadline now skips forward in whole intervals instead of resetting. This keeps the pacing rhythm intact instead of producing the overshoot-then-undershoot pattern.

### New OSD Elements
- **Hardware monitoring** — GPU temp, GPU clock, GPU usage, VRAM, CPU usage, and RAM are now available on the OSD. GPU temp is color-coded (green/yellow/red).
- **0.1% Low FPS** — Catches rare hitches that 1% low misses.
- **GPU Render Time** — Shows how long the GPU actually spends rendering each frame. Great for spotting GPU bottlenecks. (DX12+Reflex)
- **Total Frame Cost** — The real cost of a frame before the limiter adds sleep. (DX12+Reflex)
- **FG Time** — Shows Frame Generation overhead. Only visible when FG is active. (DX12+Reflex)

### OSD Presets
- **Quick presets** — Min, Med, and Full buttons to instantly switch what's shown on the OSD. These don't move the overlay — your position, scale, and opacity stay where you set them.
- **Custom presets** — Save your own OSD layouts with a name. Each custom preset remembers which elements are on, plus the overlay position, scale, and opacity. Click to load, right-click to delete.
- **Expandable slots** — Starts with 3 custom slots. Once all 3 are used, a `+` button appears to add more (up to 16).

### UI
- OSD element checkboxes now sit side by side within each category, separated by dashes. They wrap to the next line if the panel is narrow.

### Bug Fixes
- **Fixed crash in Death Stranding 2** — The game sends Reflex markers but not the type ReLimiter listens for, which left the scheduler stuck with stale data. Now correctly falls back to present-based pacing. Also fixes any other game with the same marker pattern.


## 3.1.6

### Notable Additions
- **Adaptive Smoothing** — New P99-based interval extension that tracks GPU render time distribution and proactively widens the target interval so 99% of frames complete without deadline misses. Reduces micro-stutters from render time variance. Configurable percentile and window mode. DX12+Reflex only, disabled by default.
- **Dynamic Multi-Frame Generation (DMFG) support** — ReLimiter now works with NVIDIA DLSS 4.5 Dynamic MFG. When DMFG is active, ReLimiter hands frame pacing to the driver while continuing to provide OSD, telemetry, and FG detection. An optional output cap lets you limit display FPS (e.g. to your VRR ceiling) while keeping the dynamic multiplier intact.

### New Features
- **NVIDIA Smooth Motion support** — Automatically detects when Smooth Motion is active and adjusts pacing accordingly. OSD shows "FG: Smooth Motion" with correct render and output FPS.
- **Version metadata** — Right-click the .addon64 file and check Properties → Details to see the version number, description, and product name.

### Improvements
- **Accurate FG multiplier detection** — Now uses the driver's actual frame count from GetState instead of the game's requested value. Fixes incorrect multiplier display when FG is forced to a higher level via the NVIDIA control panel (e.g. showing 3x when the driver is actually running 4x).
- **Smoother OSD FPS readout** — FPS counter now uses a slower EMA filter so the number is readable instead of flickering every frame.
- **New CSV telemetry columns** — Added smoothing offset, P99 render time, and total frame cost columns for adaptive smoothing analysis.

### UI Changes
- Added "Dynamic MFG" collapsible section with DMFG Compatibility toggle, Output Cap slider, and VRR quick-set button.
- Added "Adaptive Smoothing" collapsible section with enable toggle, percentile slider, window mode selector, and OSD display option.
- FG display now shows the actual driver multiplier (e.g. "4x") instead of the game-requested value.
- Renamed "Advanced Logging" to "Telemetry Logging" for CSV recording. Added new "Advanced Logging" toggle that switches the log file between warn and info level for troubleshooting.
- Default OSD toggle key changed from F12 to PageUp.
- OSD FPS counter now enabled by default (OSD itself still off by default).


## 3.1.5

### Bug Fixes
- Fixed frame delivery overshooting where frames were consistently landing late, causing micro-stutter — the presentation gate was reading the previous frame's deadline instead of the current frame's, so it almost never held frames back when it should have
- Fixed a feedback loop at high FPS where the scheduler's render time estimate would inflate and never recover — when sleep time hit zero the estimator fell back to its own stale prediction instead of using real measurements, creating a cycle of overshoot
- Fixed render time estimator seeding from a stale predicted value after FPS target changes — the initial estimate now uses the first real measurement so the scheduler converges immediately instead of fighting an outdated baseline

## 3.1.4

### Improvements
- Reduced frame delivery stutter by stabilizing the phase of each present call relative to the display deadline — frames now land at a consistent point in the interval regardless of CPU timing variance
- Fixed presentation gate reading the wrong deadline (next frame's instead of current frame's), which caused the gate to reject most frames and rarely activate
- Improved deadline chain smoothing — blends actual frame time into the deadline advance to reduce the alternating overshoot/undershoot pattern in frame delivery
- Added overload detection hysteresis to prevent rapid on/off flipping when the game is borderline GPU-bound
- Faster cadence bias convergence — large presentation drift corrections now apply within 1-2 measurement windows instead of 5-10
- Added Reflex pipeline timing extraction for more accurate presentation latency correction on DX12 Reflex games
- Added 7 new CSV telemetry columns for pipeline analysis: reflex pipeline latency, queue trend, present duration, GPU active time, AI frame time, CPU latency, and gate margin

## 3.1.3

### Bug Fixes
- Fixed crash when Frame Latency Controller modifies DX12 waitable swapchain queue depth (e.g. God of War Ragnarök) — disabled FLC for all DX12 swapchains. Some games expect a specific queue depth and corrupt state when `SetMaximumFrameLatency` changes it. DX11 FLC is unaffected.

## 3.1.2

### New Features
- Added cadence metering — measures actual presentation cadence from DXGI frame statistics with adaptive bias correction for the scheduler
- Added DX11 flip model override — forces bitblt swapchains to FLIP_DISCARD for true VRR operation and reduced DWM composition latency
- Added system hardening — MMCSS present-thread registration, GPU scheduling priority, Win11 power throttling bypass, DWM MMCSS opt-in
- Added Reflex latency feedback — reads NvAPI_D3D_GetLatency ring buffer for GPU frame time and active render time, used as cadence bias source when available

### Bug Fixes
- Fixed crash (0xC0000005) during DX12 launcher → Vulkan gameplay transition (e.g. Red Dead Redemption 2) — `on_present` was reading stale cached API from `SwapMgr_GetActiveAPI()`, causing a `VkSwapchainKHR` to be cast as `IDXGISwapChain*` and dereferenced as a COM vtable. Now derives the API directly from the presenting swapchain's device.
- Fixed FPS cap not enforcing during menus, cutscenes, and loading screens in DX12 Reflex games (e.g. Monster Hunter Stories 3, Expedition 33) — falls back to present-based enforcement when NvAPI/PCL markers stop flowing
- Fixed false-positive Frame Generation detection in Reflex-only games (e.g. MH Stories 3) — added `s_setoptions_ever_called` guard so GetState doesn't read uninitialized FG state
- Fixed deferred FG inference for games that never call GetState (e.g. Horizon Forbidden West) — 3-second confirmation window promotes or revokes FG presenting based on GetState behavior
- Fixed Streamline swapchain unwrap crash — disabled `TryStreamlineUnwrap` to prevent reference count mismatch causing `E_ACCESSDENIED` on swapchain recreation
- Fixed stale NvAPI device pointer crash — clears `g_dev` on device destroy, captures from SetLatencyMarker when SetSleepMode is never called
- Added SEH exception handling in correlator `QueryFrameStatistics` and streamline hook detours

### Improvements
- Simplified correlator — major rewrite replacing complex calibration/sequencing with a direct DXGI stats source
- Reworked feedback system — cadence meter integration replacing raw correlator-based feedback, with Reflex ring buffer as preferred bias source
- Reworked scheduler — simplified overload detection, improved deadline catch-up logic, added interval-change detection for FG/FPS transitions
- Improved hardware spin loop with better TSC calibration and method detection
- Simplified stress detector interface
- Added VSync hook improvements for DX11/DX12
- Added vblank thread enhancements
- Improved PCL marker hooks with deadline snapshot before enforcement

## 3.1.1
- Fixed Frame Generation not being detected in games that never call slDLSSGGetState (e.g. Horizon Forbidden West), causing fg_div to stay at 1.0, incorrect FPS display, and wrong pacing intervals
- Fixed G-Sync not being detected in OpenGL games (e.g. OpenMW) because nvapi64.dll isn't auto-loaded by the driver for OpenGL — now force-loads it when needed

## 3.1.0
- Fixed config saving logic and removed dead config values
- Fixed output FPS display
- Added first launch detection with auto VRR cap enforcement
- Fixed FPS limit only applying after setting change is complete
- Added config validation

## 3.0.0
- Precision frame pacing for NVIDIA G-Sync/VRR displays via ReShade addon
- Adaptive render time prediction with regime break detection
- Two-phase precision sleep (waitable timer + hardware spin) with sub-50μs accuracy
- DLSS Frame Generation aware — auto-detects FG, adjusts pacing per real frame
- VRR ceiling protection and LFC guard
- Overload bypass with hysteresis for GPU-bound scenarios
- VSync override control (Game / Off / On) for DX11, DX12, and OpenGL
- Support for DX12, DX11, Vulkan, and OpenGL games
- In-game OSD with FPS, frametime, PQI score, latency, and more
- Full ReShade settings panel with FPS target, display controls, and diagnostics
- Per-frame CSV telemetry recording
- Background FPS cap when alt-tabbed
- Configurable via INI with 48 tunable parameters
