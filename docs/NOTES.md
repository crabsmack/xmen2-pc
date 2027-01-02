# XMen2Recomp notes (phases 2-7)

Shared findings for whoever works on this repo next, one section per phase, dated as they were
found. Criteria and status: `xmen2disasm/docs/phases/PN-*.md`, `xmen2disasm/docs/progress/PN.md`.

## Setup decisions (2026-10-15)

- Engine fork `crabsmack/segagenesisrecomp` (Actions disabled). Its relative submodule URLs
  for `m68k-recomp-core` / `z80-recomp-core` resolved against the fork owner and failed; the
  fork's `.gitmodules` now uses absolute URLs.
- The recompiler core lives in `m68k-recomp-core`, a submodule of the engine, so recompiler
  fixes need a fork of it too: `crabsmack/m68k-recomp-core` (Actions disabled), branch
  `xmen2` (its `main` mirrors upstream).
- Build: Visual Studio 2022 generator, cmake from the uv environment (no system cmake).
- Trace runs use a private copy of the Release exe per output dir (`<out>/runner/`) with a
  `settings.ini` that sets both pads to 6-button (the TAS's BizHawk SyncSettings use 6-button).

## Engine fork changes

- `runner/input_script.c`: `PADS p1 p2` directive (whole 12-bit masks per player, hex), X/Y/Z/MODE
  button names, 16-bit masks, unlimited directives (the TAS is ~16k). `main.c` feeds scripted
  X/Y/Z/Mode into 6-button ports.
- `runner/sim_step.c`: `g_game_spec.on_frame_post(tick)` is now called at the end of every tick.
  It existed in `GameSpec` but nothing called it (nor `on_post_reset`/`handle_arg`).
- `video/genesis_vdp.c`: VSRAM cells keep 11 bits (hardware, gpgx); they were masked to 10.
- `m68k_interp.c`: `g_m68ki_insn_total`, a never-reset count of interpreted instructions (K7).
- `runner/exact_sched.c` (phase 4, 2026-10-17): the frame-synchronous runner renders a frame and
  its Z80 takes its V-int ("The D8 playtest build" below).

## Recompiler (core fork) changes

- Push-then-RTS (`move.l <ea>,-(sp)` / `pea` falling into an RTS no branch targets) is a
  computed jump to the pushed long. Only two sites: the boot hand-off `Boot_StartApp`
  ($1F483E, `move.l ($21C).w,-(a7); rts` -> Game_Main) and the scaler resume ($1FC6F6).
  Before the fix the entry point returned at frame 3.

## Exact timing (the approach that makes K5-K8 reachable)

The game's frame sync polls the VDP vblank status bit and then runs its logic straight
through the frame boundary, so the RAM at every frame end is a mid-logic snapshot: matching
it needs the 68000, VDP, Z80 and interrupts to be timed like the reference to the master
clock. The default engine scheduler is heuristic (per-line chunks of 488 cycles, atomic
interrupt handlers on a private stack with 256 bytes of RAM saved/restored, instant DMA,
WaitForVBlank yields), so the engine fork gained an opt-in exact mode:

- recompiler (`game.toml exact_timing = true`, core fork): `XI(pc, cost)` before every
  instruction (slice end / interrupt boundary + exact cost in master clocks), data-dependent
  costs inline, `XSR()` after SR writes, hardware call/return (RTS pops `g_xrts`; call sites
  unwind until the RTS came back to them).
- runtime (`GameSpec.exact_timing = 1`, `runner/exact_sched.c`): gpgx's frame layout, slices,
  interrupt entry, VDP port timing (status, FIFO, DMA), pads, Z80 sync.
- verification: an instruction-level trace on both sides. Reference:
  `xmen2disasm/emu/cycle_trace.py` (and `reg_probe.py` for registers at a PC); runner:
  `GENESIS_XTRACE=from,to,path`. `uv run tools/xloop.py --to N` builds, traces both, diffs
  (`tools/ctrace_diff.py`: first row where pc, master clock, SR, A7 or the register hash
  differ) and compares the frame CRCs. Each mismatch names one instruction.

Cost model: the recompiler's PRM model differs from the reference's Musashi tables in a few
places (ADDQ.W #,An 4; ANDI.L #,Dn 14; BSET/BCHG/BCLR Dn no bit<16 discount) and in which
costs are runtime (Bcc/DBcc/Scc/shift-by-register/MUL/DIV). `uv run tools/cycle_census.py`
compares the recompiler's static cost of every X-Men 2 instruction with gpgx's base table.

## Divergence log (frame: symptom -> cause -> fix)

- 3: RAM frozen, "entry point returned unexpectedly" -> push+RTS emitted as a C return ->
  core fork codegen peephole (above).
- 4: game races ahead (Z80 driver upload a frame early) -> `VDP_ClearVram` starts a 64 KB
  VRAM fill DMA and polls status bit 1; the engine VDP completes fill/copy instantly, gpgx runs
  them per line with DMA-busy set -> exact mode's DMA model.
- 3 (instruction trace): reset SR is $2704 on the reference; version register $A10001 reads
  $A0 (overseas, no expansion unit), not $80.
- 4: ADDQ.W #4,A7 costs 4 cycles in the reference (Musashi), the census key is the opcode's
  size field (the decoder reports An ops as long).
- 4: a V-int enabled by a VDP register write is taken after ONE more instruction (gpgx
  `m68k_set_irq_delay`, which executes that instruction inline without its trace hook: the
  runner's trace omits it too).
- 7: pad reads one frame late -> the runner ticked the input script after each frame; exact
  mode ticks it once before frame 1.
- 7: `Z80_BusAcquire` pops its return address, links A6, pushes the address back and returns;
  the recompiler's "callee captures the return" idiom made the caller return early, and
  `movem.l (sp)+` was counted as discarding two return slots -> hardware call/return in exact
  mode.
- Frames 1-10: 116,968 instructions identical, RAM/VRAM/CRAM/VSRAM CRCs equal (Z80 RAM
  differs from frame 7, reported only).
- 173: a 68K->VRAM DMA spanning lines: gpgx re-freezes the CPU at each line start by SETTING
  its clock (the triggering instruction's own cost is dropped) -> same in exact mode.
- 183: `lea Tbl(pc),a0; adda.w (a0,d0.w),a0; jmp (a0)` into another disassembly function's
  interior label (`Tbl_SegCollideCases`, raw in the disassembly) -> exact mode exports every
  interior code label of the disassembly (`game/xmen2.labels.toml`, extra_seeds): computed
  JMPs switch over in-function labels, and every label is a dispatch entry (host emitted as
  `func_body_HOST(entry)`). This also covers AI-script thunks entered at offset k and the MPW
  switch tables (the old table probes decoded them as code: K3's 32 "unsupported" were those).
- 410: the 68000 reads the Z80 driver's status byte ($A01B21) -> the Z80 must match too.
  Z80 instruction traces (`emu/cycle_trace.py --z80-out`, `GENESIS_ZTRACE`,
  `tools/ztrace_diff.py`): gpgx takes Z80 interrupts BEFORE an instruction (superzazu after),
  powers the Z80 up with all registers 0 and Z set; the driver spins on YM2612 timer A, so the
  exact mode models the YM timers on gpgx's sample grid (1008 master clocks per sample; reads
  and data writes catch up whole samples).
- Frames 1-600 of the TAS equal (K5). Z80 RAM differs from frame 379 (reported only; next).
- 377: the Z80's YM status read was timestamped early: superzazu charges indexed (DD/FD)
  instructions after their accesses; gpgx (MAME core) charges an instruction's base cost
  before executing it -> accesses timestamped at start + base cost (`z80_base_cycles`).
- 380: timer A ticked once more in the reference across a frame end: gpgx re-anchors the FM
  sample clock at frame end to the first sample boundary at/after the frame end, counted from
  the frame's first sample, so a sample a late (overshooting) Z80 access already ran is run
  again -> same re-anchoring (YM access logs with timer counters on both sides found it:
  `cycle_trace.py --fm-out`, `GENESIS_FMLOG`).
- 1479: `clr.l -(a7)` never pushed: CLR stored with the read-modify-write flag but no load
  -> plain store (core fork; a bug in every mode).
- 2009: dispatch miss inside the scaler's unrolled row blocks (entered at
  `$1FC8FE + (160 - width/2)*18`) -> `sync_disasm.py COMPUTED_ENTRY_RUNS` exports the 160
  block starts as label entries.
- 10094: the reference pushed an exception frame at a frame end: an `andi #$F8FF,sr` that
  unmasks a pending V-int takes it immediately, before the slice-end test; `set_irq` alone is
  not a check -> interrupt checks exactly at slice starts, SR writes and IRQ-latency slots.
- 33389: a V-int pending during the H-int handler is taken right after the handler's RTE
  (back to back) -> the boundary re-checks after each handler returns.
- Power-on demo (idle run) reads the HV counter: exact H-counter tables (H40: 14 runs of
  consecutive values with fixed master-clock lengths; H32: 2).
- **Whole TAS (57,465 frames) and the idle run (36,000) equal the reference on every column,
  Z80 RAM included; 0 dispatch misses, 0 interpreted instructions, ~745 fps uncapped.**
- Phase 4, whole game in C (stepped vs stepped-gen), TAS sync 265 (TAS frame 437, SiberiaB1):
  16 ice-shard records mirrored (each x, y offset the negative of the reference's) ->
  SiberiaB1_SpawnDebris drew `Rand_Next() & m - Rand_Next() & m` in one expression; MSVC drew
  the right one first, MPW the left -> the PC branch draws the left into a variable first (as
  Debris_Spawn already did). Scan for the pattern: only one other statement draws twice, a sum
  of equally masked draws (order-free).

## Phase 4: decompilation (hand-written C)

Criteria: `xmen2disasm/docs/phases/P4-decomp.md`; check `uv run tools/phase.py 4` there.

### Logical positions, sync points, replay (D1, D2)

- Game code has no timing once it is C, so the whole game is compared at **sync points**
  (main-program entries to `VDP_WaitVBlank` $1FDC5C) and the C runs in an untimed **stepped**
  runner that replays the timed run's hardware reads and interrupts by **logical position**
  (engine `exact_sched.c` "Logical positions"): (interrupt depth, function entries in that
  context, hardware reads since the last entry). Entries are `XENTRY(addr)` calls the
  recompiler emits at each function's own entry (game.toml `entry_hooks`), counted only for
  the compiled C functions (`game/xmen2_functions.h`: the 3,067 functions with MPW's `link a6`
  prologue). The disassembly's other 553 "functions" are switch cases / blocks split off a C
  function (460, code inside their parent in C) and asm helpers (93); counting them would make
  a C parent's position differ from its generated version's.
- Timed runner, `GENESIS_REPLAY_OUT`: `replay.bin` = every hardware read ($A00000-$A1FFFF,
  $C00000-$C0001F; identical reads run-length coded), every interrupt with its position, every
  sync point. Stepped runner (`XMen2Stepped`, game.toml generated with `--untimed`: the exact
  shape without XI/XC), `GENESIS_REPLAY_IN`: reads return the logged values (the VDP still sees
  data/control reads: address increment, command latch), an interrupt logged at P is taken at
  the first event (entry, hardware read, SR write) that finds the program at P and unmasked,
  before it: exactly where the timed runner could have taken it. DMA completes at once. No Z80.
  A divergence (a read the reference didn't make, a passed interrupt) stops the run loudly.
- `sync.csv` RAM CRC zeroes the stack area `[stack_low, $FFC518)` (decision 6 below; it was
  `[stack_low, A7)`). stack_low = $FFAF1A, the TAS's lowest A7 (`XI` tracks `g_xa7min`; the
  trace JSON reports `a7_min` per run; the other 53 runs measured stay above it).
- **Replay by position cannot reproduce the timed run** (2026-10-15). TAS 1-600 equal, then:
  sync 661 RAM differs only in the live stack (stale interrupt-frame bytes in uninitialised
  locals: the interrupt landed at another A7); sync 1189: the V-int was taken at WaitVBlank's
  first instruction, before it clears `g_FrameUpdated`, the stepped run took it later
  (fix: record `since`, take "immediate" interrupts right after their event); sync 1209: an
  interrupt due before `Irq_Disable` was masked by the time of the next event (fix: check before
  SR writes, `XSRP`); sync 1243: the V-int lands ~7 instructions after WaitVBlank returns and
  the caller then sets a palette-dirty flag (take late = wrong); sync 2042: the same window, the
  flag set 5 instructions BEFORE the V-int (take early = wrong; `until` and the nearer side
  don't help). A TAS measurement (`GENESIS_SHARED_OUT`) finds 843 non-stack RAM bytes shared
  between the handlers and the main program (palettes, scroll, camera, sprite table, DMA
  queue, `g_VBlankCount`...), much of it reached through pointers, so no event C can reproduce
  pins the V-int inside those windows. Asked the user (P4 doc: "if D2 can't be made equal,
  stop and ask").
- **Decisions (user, 2026-10-15; P4-decomp.md 5-8):** D2/D6 compare the stepped runner with C
  against the same runner with all generated code (`XMen2SteppedGen`); the stepped runner is
  frame-synchronous; the sync CRC masks the whole stack area; fragments are done with their
  parent; the 7 never-executed asm functions may use `verify` with synthetic cases.
- **Frame-synchronous stepped mode** (engine `exact_sched.c`, no replay log): one sync
  interval per runner frame; at each sync point, after its row, the V-int (when enabled and
  unmasked); pads from a per-sync input script (`xmen2check.py` builds it from the run's
  `.input` and the reference frame of each sync point in the D1 `sync.csv`); DMA at once; VDP
  status alternates VBLANK per read (clear first after a sync point, so every wait for the bit
  ends: WaitVBlank sees clear, then set), FIFO empty, never DMA busy; H/V counter 0; the Z80
  runs a frame at each sync point (its V-int line first) and 8 lines per bus release by the
  68000. A run polling hardware 20M times without a sync point stops and names the function
  (the first model, VBLANK set after one clear read, hung in `VDP_UpdateScroll`'s caller).
  First result: TAS, 2,500 sync points, stepped (160 functions in C) == stepped-gen.
- The replay mode (`GENESIS_REPLAY_IN`) stays for diagnostics, with `GENESIS_REPLAY_TRACE`
  (events on both sides), `tools/replaydump.py`, `XMEN2_SYNC_DUMP` + `tools/syncdiff.py`.
- **A wait for the V-int with no sync point** (2026-10-15): with two players the game runs at
  half rate, and Level_FrameLoop ($1FA6C0) and PlayerSelect_Run ($065BD8) spin on
  `g_FrameTick`, which only the V-int handler sets, before reaching VDP_WaitVBlank. The
  frame-synchronous runner takes the V-int only at sync points, so it hung there
  (scenario-options-menu at sync 2,880, the 2h phase run killed). Engine `x68k_wait_vint(pc)`:
  takes the V-int in frame-synchronous mode, does nothing otherwise. Generated code calls it from
  the spins (game.toml `game_hook` sites -> `xmen2_instruction_hook`, while g_FrameTick is 0),
  hand C from `while (!g_FrameTick) IRQ_WAIT();` (`IRQ_WAIT()` is empty under MPW). The
  options-menu run now completes its 6,070 sync points (stepped-gen, 2,200 fps).

### Hand-written C in the runners

- One source per function, `game/c/<ADDR>.c`, against `game/include/xmen2.h`
  (`xmen2_mem.h` switches modes: MPW C 3.3 for byte matching, C++17 on PC).
- PC memory model: game memory stays the emulated 68000's (generated code shares it).
  `s16/u16/s32/u32` are big-endian wrappers, `PTR(T)` a stored 68000 pointer, `FNTYPE` an
  old-style stored function pointer (`xm::fnp`: any C function in, called with any arguments
  through `xm::call68`). Plain C pointers point into work RAM, which the engine maps **twice**
  (`ram_views.c`: `g_ram` = $00FFxxxx, `g_ram_ffff` = $FFFFxxxx, same pages): the original
  stores both 32-bit forms of RAM pointers (A5-relative arithmetic gives $FFFF.., absolute
  constants $00FF..; a TAS RAM scan finds both, for overlapping targets), so a host pointer
  must remember which one it is. Globals are on the $FFFF view (A5-relative in the original).
- Function address values: `self->state = Foo` stores what the original stored: Foo itself, or
  its jump-table entry (A5+d) when the original's segment reached it through the table.
  `game/xmen2.fnrefs.csv` (sync_disasm.py) lists, per function, every function address it
  takes and the value; the bridge looks it up for the C function running (`xm::fn_value`).
- Bridge (`tools/bridge.py`, build output): every C caller reaches a function by name; for a
  function in C that name is a wrapper that counts the entry and calls `hc_<Name>` (each
  game/c file is compiled with `-D<Name>=hc_<Name>`), for one still generated it is a stub
  that pushes 4-byte slots and calls the generated code (`xm::call_slots`, a JSR in the
  exact-mode call/return model). `hcslot_<ADDR>` takes calls from generated code (slots in,
  d0 out, RTS); in the stepped build it IS `func_<ADDR>` and the recompiler leaves the
  function out (`--skip`).
- `game/runtime/handc_rt.cpp` is the only hand-written code that touches registers.
- **Whole game in C (D6, 2026-10-16)**: with every function in C, the stepped build's skip list
  also takes the fragments (switch cases, blocks, AI-script `jmp` tables) whose containing
  function is C, so it links no generated game code (decision 7). The C reaches a `jmp` table
  only by calling into it (an AI script's step), so `xm::call_slots` follows `jmp d16(a5)` /
  `jmp abs.l` to the target before calling (a jump changes nothing but the PC). The function
  table also maps `hc_<Name>`: inside its own file a function's name is `hc_<Name>`
  (`-D<Name>=hc_<Name>`), and a function storing its own address (a state that re-arms itself,
  e.g. CoreElevator_WaitAtBottom) takes that one; `xm::fn_value` stopped the stepped TAS run at
  sync point 21 on such an address (not in the table).
- **The boot code in C**: EntryPoint (the reset vector) and its two blocks, Boot_RegionCheck and
  Boot_StartApp, were tagged fragments with no C parent, so a hand-C-only build had no code to
  start from. `game/c/1F43AE.c` is EntryPoint (tag `asm noreturn`) with both blocks inline:
  the ICD_BLK4 set-up from Boot_SetupValues, the region check and lockout screen, then
  unk_Boot_005458 and Game_Main. A `noreturn` function gets no shadow test (verify runs a call to
  its return; bridge.py leaves it out of the verify table): the whole-game traces check it. The
  two interrupt vectors (Irq_VBlankVector $1F4860, Irq_HBlankVector $1F4870: call the hook at
  A5Params +$10/+$14) were fragments too: now C (tag `asm conv vector`), their register saves
  and `rte` in an adapter (asm_conv.cpp) that pops SR and PC exactly as the generated rte does;
  `vector` also means no shadow test.
- **Game-memory locals whose address is kept (2026-10-16)**: scenario-game-over and
  scenario-continue (sync 5729) and fuzz-25200-s2 (24145) differed from stepped-gen in RAM only,
  6 bytes: g_SceneVar3B28 / 3B2C and four objects held `$00FFC48C` / `$00FFC4CE` where the
  original has `$00FFC43C` / `$00FFC47E`, the player select's two slots (BigSprites on the
  stack; cursors and portraits keep pointers to them). The C placed them relative to its own A7,
  but this C keeps no frames on the 68000 stack, so its A7 there was 0x50 higher than the
  original's. The original's is fixed (only Game_Main -> Game_SceneLoop -> the scene's run ->
  Cerebro_Run lead there; the TAS emulator's RAM has `$FFC43C` at every player select), so
  PlayerSelect_Run's PC branch now puts its frame at a6 = $FFC4C0. The TAS never showed it: no
  sync point falls inside its player select, and by the next one the variables hold other
  scene values. A
  function placing stack locals relative to A7 (Cerebro_PlayIntro and the seven others using
  `xm::sp_reserve`) has the same gap if an address it hands out stays in RAM to a sync point;
  none does in the corpus.

### verify (D4, shadow differential tests)

`XMen2Verify` = the timed runner (all generated code, same object library as `XMen2Recomp`)
+ the C + `game/runtime/verify.cpp`. At each call of a function with C (`GameSpec.on_entry`
from XENTRY, which may now tell the generated wrapper to return): snapshot, run the generated
body with hardware accesses recorded and F's instructions traced (`g_xinsn_hook`), discard
the call if an interrupt was taken, else roll back and run the C untimed (`g_xend` frozen)
with the recorded reads replayed and writes captured; compare RAM outside [stack_low, returned
A7 + the function's own argument slots) (the slots since 2026-10-16, P4-decomp.md decision 9:
4 bytes per parameter of a stack-convention function, `arg_bytes` in the verify table), A7, return target, d0 (as wide as the C return type), d3-d7/a2-a6, and the hardware
access sequence; put the generated result back. Nested calls run generated code in both.
Checks every call until 2,000 passed, then 1 in 64; since 2026-10-17 a call the sampling skips
is still a probe while the function's checked calls haven't covered all its instructions
(`XMEN2_VERIFY_INSNS`, counts from xmen2check.py): its generated run is traced, and it is compared
only if it reached an instruction not covered yet (Obj_CollideSegs' stuck player and two upward
pushes ran in 9 and 33 corpus runs, in no sampled call). Negative test: a planted bug in
`AiScript_Set` gives 45/45 mismatches ("RAM FF5107: generated 00, C 01").

Additions (2026-10-15, the asm functions):
- **Tail calls.** A `jmp` to another function is a pending tail call in the caller's dispatch
  frame (`recomp_tail_call`); the generated run now goes through `recomp_call_func`, which has
  its own frame and drains it, so a function ending in a jmp (Math_LDivS) is compared after
  the jump ran. Before, such calls compared a half-run function (A7 off by 4).
- **Nesting.** A function with C called inside another's generated run is tested there too
  (a stack of up to 4 test contexts; hardware accesses of a nested generated run are part of
  every enclosing one). Before, a callee only ever called inside a tested caller was never
  tested (Math_DivModS inside Math_LDivS).
- **Synthetic cases** (`game/verify/<ADDR>.syn`, `xmen2check.py verify` passes the directory):
  mutate the entry state of the function's first top-level corpus call (or, `at any`, of the
  first call of any function) and compare both versions, untimed, hardware reads supplied by
  the case (default 0), writes captured. For paths the corpus never takes, calls the corpus
  can only make with an interrupt in the middle (VDP_ClearVram's DMA wait), and functions it
  never runs. They count as checked calls and add coverage.
- **Register conventions** of the 93 hand-written 68000 functions (xmen2_funcs.h tags, read by
  bridge.py): `regs(d0,d1)->d0` (parameters in registers, result register), `&d1` (a pointer
  parameter in and out of a register), `a0=$A00036` (a constant input the C doesn't take),
  `@8(a6)` (an argument of the caller's frame: Intro_WaitFrame), `clobbers(...)` (callee-saved
  registers left changed), `conv` (frame/stack effects: hand-written adapters in
  `game/runtime/asm_conv.cpp`; Z80_BusAcquire builds a frame in its caller that
  Z80_BusRelease, reached by jmp, unwinds). verify compares an asm function's result
  registers and SR's system byte; a register convention's other scratch registers are free.
  CPU-only operations have names in xmen2_mem.h: `CPU_GetSR/SetSR` (SR writes go through the
  engine's `x68k_sr_pre/written` like generated `move to SR`), `CPU_GetSP`, `ADDR68(p)` /
  `AT68(T, a)` (pointer <-> 68000 address number, for DMA sources), byte ports.
- **Z80_BusRelease** ($1FE4EC) is its own function (xmen2disasm split it out of
  Z80_BusAcquire; 3,621 functions): ten Snd_* functions jmp to it, and inside Z80_BusAcquire's
  range its instructions could never be covered by Z80_BusAcquire's own calls.
- **Parallel compiles (2026-10-16)**: each C file is compiled through a generated wrapper
  (`build/bridge/handc/<ADDR>.cpp`: `#define Name hc_Name`, `#define XMEN2_FN`, `#include` the
  file). Per-file `COMPILE_DEFINITIONS` (the old way) gave every file its own cl command line,
  which MSBuild runs one at a time, so `/MP` did nothing: a full rebuild took ~90 min at 1-3%
  CPU, now ~1.5 min. Don't add per-source compile flags to the runner targets.
- **No identical-code folding (2026-10-16)**: a Release link folds identical functions
  (`/OPT:ICF` is the default without /DEBUG), and BrainRocket_StateFly / DropRocket_StateFly
  (each re-arms itself: `SET_STATE(self, itself)`) became one host function: the function table
  then gave DropRocket's state the address $133B42 ("xm::fn_value: $133CD0 takes the address of
  $133B42, which the original never did", 27 verify runs from fuzz-34200 on). CMakeLists links
  with `/OPT:REF /OPT:NOICF`, and the bridge's function table checks once that no two game
  functions share a host address.
- **Builds while C is being written**: `xmen2check.py build` compiles a snapshot of game/c and
  game/include (`build/handc_src`), and bridge.py leaves out a file whose definition doesn't fit
  its prototype (caught mid-edit), so concurrent edits can't mix two states into one link.
- **The whole game in C showed four harness gaps (2026-10-16)**, all in verify, none in the C:
  (1) Game_Main never returns, and a test opened on it (then the scene, level and frame loops,
  all spanning frames) used up the 4 nesting levels, so the per-frame code (Rand_Next, every
  Update...) was never tested in a full run. Game_Main is `noreturn` (no test); a test whose
  generated run takes an interrupt is "doomed" (it will be skipped) and stops collecting
  hardware accesses and coverage; nesting goes to 16 levels (cost is linear: a nested test adds
  one generated run per enclosing C run, and a doomed test has none). (2) The C run and a
  synthetic case's generated run are untimed, but an SR write still forced an interrupt check
  that took a V-int fallen due during the generated run (g_VBlankCount +1 in Music_SetPlayerParams
  and Cam_New): engine `g_xirq_hold` makes `x68k_sr_written` request no check while verify holds
  it. (3) The same in PlayerSelect_Run's synthetic case: it took a V-int, and the run never left
  that case's context, so no test ran after the player-select screen. (4) A C function passing a
  host local through a `void *` (Mem_Set(&placement), the Bitmap_* and Nem tables) to a callee
  that verify runs as generated code: the bridge can't copy it (size unknown); the verify
  wrapper now runs the callee's C for a host pointer (generated code couldn't reach it anyway),
  and Nem_BuildCodeTable's table is typed (NemCodeTable).
- Two PC traps the shadow tests found: `(void)IO_DATA(1);` performs no read on PC (a void cast
  never calls the accessor's conversion; assign it), and an object without a sprite definition
  makes the 68000 read the vector table where the host would dereference null
  (`(SprDef *)Vectors` under `#ifndef XMEN2_MPW`). The same for an object made with no
  placement: Boulder_Spawn's boulder (TUSK carries it) has `pl` 0, and Boulder_Init's
  `pl->param[0]` is the ROM word at 6 on the 68000 (verify crashed in fuzz-21600-s1 at frame
  ~23700; bisected to $05BF4A). No other Init that gets a null placement reads it. And an
  object with no animation script: a WALLCRAWLBIO's first Move comes before its first
  Obj_SetAnim, and WallCrawlBio_Move reads `anim->delay` anyway (verify crashed in the TAS at
  frame ~32650, $11E176); `ANIM_SCRIPT(o)` (xmen2_macros.h) reads the vector table for anim 0
  on PC, in it, BabyBio_Move and PowerUp_Update (after a one-shot clears anim). At address 0 an
  AnimScript is flags 0, count $FF, delay $C518 (the initial SSP $00FFC518). And Player_IsClimber
  given no object (SpaceB1_Seg28Handler's segment message, TAS frame ~35170): its class is the
  long at 0, $00FFC518, no player's. And CloneA2_StartCamera after Players_PlaceAtStart cleared
  g_P1StartRec (fuzz-48600 on): the start is the vector table's words at 2 and 4. These states
  come from the timed runner (verify), where an
  interrupt can land mid-set-up; the stepped runner (D2/D6) never made them.
- **Writing synthetic cases (2026-10-17)**: `poke N b|w|l ADDR = VALUE` writes RAM once the run
  has made N hardware reads (both runs read in the same order, so both see it at the same point):
  input that arrives a frame later, e.g. a pad press (the V-int copies the pads into
  g_Pad1Raw/g_Pad2Raw, which a synthetic run never changes, so a value held from the start is a
  press only on the first frame: PlayerSelect_Run's joining player). `XMEN2_VERIFY_TRACE_CASE=<name>`
  prints the instructions a case's generated run executed (event_second_pass gathered no contact:
  g_SegHighWater is $FFCD8C and g_SegLevelCount $FFCD8E, not the other way round).
- **A crash names itself (2026-10-16)**: XMen2Verify installs a vectored exception handler
  (`game/runtime/crash_win.cpp`) that prints, before the runner dies, the tests open (outermost
  first, with their mode: 1 generated run, 2 C run) and the C function running
  (`xm::fn_current`): `[verify] host exception C0000005 ...; C function running $1F41C2`. It
  replaces bisecting a crash by frames and function sets (an hour per crash).
- **Two more bridge gaps (2026-10-16)**, both in calls between generated code and C:
  (5) a plain `short *` / `long *` parameter (the C's host value, a caller's local) that arrives
  from generated code points at a big-endian 68000 local, and the C wrote it in host order
  (Magneto_ShotOrigin and its four siblings: "RAM FFC406: generated 00, C 63"). The slot entry
  now gives the C a host copy and writes it back after the call (`host_scalar`, the reverse of
  call68's Scratch). (6) A host array through a typed pointer: Obj_CollideSegs passes its
  `SegContact list[30]` to Seg_GatherNearObj; call68 copied one element (8 bytes) to the 68000
  stack, and the generated callee wrote the list's end marker past it, over Obj_CollideSegs' own
  return address (synthetic case event_wall: "return to: generated 001F15B0, C 00010000", the
  marker's flags word 1). The verify wrapper now runs the callee's C for any pointer to host
  memory (gap 4 widened from `void *`). Two kinds of pointer still go by register: register
  out-parameters (`&dN`) and a register image (bridge.py `REG_IMAGES`): Scaler_RowBlocks'
  adapter loads the host ScalerRegs into the registers, and Scaler_BeginPass hands back the d7
  the generated row loop leaves (with the C run instead: 293 synthetic-case mismatches in
  Scaler_BeginPass / Scaler_Resume). The Nemesis/Enigma `conv` adapters pass their pointers as
  68000 addresses, so for them a host pointer runs the C too (excluding all `conv` functions
  stopped fuzz-01800-s1 at "xm::addr: host pointer ... is not in game memory"). The C run this
  way is entered like any C function (`fn_enter`): without it the references of the caller
  applied, and Hornet_SpawnForDeathbird's C (given Deathbird_StateSendHornets' Placement)
  stopped at "$1128E4 takes the address of $136642, which the original never did".
- A C bug the shadow test found: ApocBomb_Draw drew the shadow whether or not the bomb was on
  screen; the ROM's off-screen tests of the bomb all branch to the end (fuzz-25200-s1, "RAM
  FFE21D": a sprite slot holding the shadow's attribute where the original left the old one).

### The D8 playtest build (2026-10-17)

First played on Linux (GCC 13 / SDL 2.30), to Avalon: plays fine, no crash, 0 misses.
Getting there:
- **No picture**: the stepped scheduler's frame returned without rendering a line (only the timed
  path rendered), so the playtest build was black on every host; the CRC checks never look.
  Frame-synchronous mode now renders the whole frame right after the V-int at each sync point
  (`fsync_render`): no H-int, and the main program's mid-frame VDP writes show a frame late.
  Status reads there are synthesized (`fsync_read`), so sprite flags from rendering change
  nothing.
- **No sound**: the Z80 driver's main loop ($0047-$0062) waits for its V-int (the handler at
  $38 stores SP to $3E, the loop polls $3F). `fsync_z80_frame` held the IRQ for frame time
  [0, MPL) only, and the 8-line slices of the 68000's bus releases had run the Z80 to ~165k
  master clocks by then: the IRQ was never taken and the driver went quiet after its init. The
  IRQ is now held for a line from where the Z80 is. Over 600 frames XMen2Stepped and
  XMen2SteppedGen write bit-identical audio, and their sync CSVs agree at all 900 sync points.
  **D2/D6 results recorded before this change used the old Z80 model: re-run them.** (Re-run:
  phase.py 4 on 2026-10-25, D2 and D6 76/76 corpus runs equal.)
- **Level_LoadUsedTiles overflows its bitmap, as the original does**: Bitmap_FromTileWords
  clears count / 16 + 1 words, up to ~1 KB for the block definitions, into `bits[$100]`. In the
  ROM's frame `remap` sits right above `bits` (-$1004 / -$1104(a6)) and takes it; GCC's stack
  protector caught it at the first level load. The PC branch now keeps that layout (one struct).
  Where the bytes went in MSVC's frame is unknown: Windows runs before this may have had silent
  corruption there.
- **LP64**: `long` is 32 bits on MPW and Windows, 64 on Linux. `xmen2_mem.h` maps it to `int`
  on `__LP64__` (so every file includes system headers before it; the bridge now does). Long
  literals (`0x10000L`) keep 64 bits there; the 24 files with one all truncate back to 32.
- **`be(T)` is explicit**: `c ? 5 : field` with a `be<T>` field converted both ways, which GCC
  rejects (155 sites, mostly MAX/MIN/ABS). Now the field converts to its T, as C promotes it.
- `xmen2check.py` passes `CMAKE_BUILD_TYPE=Release` off Windows. `pccheck.py` is still MSVC-only.

### MPW matching from the game repo

`xmen2disasm tools/cc.py --match-recomp PATH/TO/XMen2Recomp --json` compiles each game/c file
with the headers. MPW C 3.3's global symbol table can't hold every declaration of the game
(Fatal Error 429), so cc.py gives each compile the lines of `xmen2_funcs.h`, `xmen2_data.h`
and `xmen2_globals.h` that declare names the file uses (unused declarations emit no code).

### The last C functions matched (2026-10-24)

Of the 130 game/c files that didn't match at the end of phase 4, 117 are hand-written 68000 in
the original: 97 tagged `asm`, and ~20 in an MPW-style frame whose bodies use what MPW C 3.3
never emits (`dbra`, `exg`, `rol`/`ror`, `a2` as a variable, a store into an argument slot).
The other 13 were C and now match (3,047 of 3,164 files; `docs/p4_mpw_matched.txt`). What it
took, as rules for the next match (also in xmen2disasm docs/COMPILER.md, b876007):

- `while ((x & 8) != 0)` / `== 0` on a word gives `moveq #0,d1 / move.w d0,d1 / tst.l d1`; a
  bare `while (x & 8)` doesn't (VDP_WaitVBlank). `(signed char)b & k` on a u8 field gives
  `moveq #k / and.b mem` (SiberiaB1_DebrisUpdate).
- `const & expr` loads the expression first and emits `and.<sz> #imm,d0` (the C03C encodings);
  `expr & const` with a memory operand emits `moveq #c,d0 / and mem,d0` (Spr_SetFromDef).
- A char function ending `if (c) return 0; return 1;` gives `sCC d3 / neg / seq d0 / neg`;
  `return !c` adds `move.b d3,d0` (BigAcolyte_OutsideActiveWindow).
- A global array defined in the compile unit (`#ifdef XMEN2_MPW` definition, as g_Timers) is
  kept in an address register and indexed `.w`; through a pointer local it is `.l`
  (Scene_Register).
- A global read through `*(T *)array_global` stays in a3/a4 across stores; a typed scalar global
  (`*(T *)&long_global`) is reloaded into a0 after each store. g_SceneVar3B20 is now `s32` and its
  18 users take its address (SavageA4_CamUpdate).
- Comma expressions (`t = v, a = y - t, y = t;`) stop copy propagation and the extra copy
  temporary (Cam_ClampLookToPlayers); several reads of a global pointer in one comma expression
  keep it in a0 (SiberiaB1_StepWind).
- Registers: dropping `register` from competing variables and register parameters lets use counts
  decide (SavageA2_SetBlockTiles, ApocBomb_Draw); a register is reused on the plain variables'
  timeline too, and among equal counts the later declaration is placed first. Variables reused
  across a branch (one branch's temporaries in registers, the other's on the stack) point to the
  original reusing them (Cam_SpringAxis).
- A dead `if (0) (void)v;` (the original has 101 compiled-out blocks) adds v's reference weight
  and live span: it reorders registers (PlayerSelect_Run) or keeps one busy through an if-arm so
  a copy goes to the shared stack temp (Tile_RunHooksAtPoints).
- An empty `do { } while (0);` is a label: after a `register`/long assignment it gives `tst.l dN`
  plus the pending argument pop (SiberiaB1_StepWind). Both `?:` constants need `(short)` for
  `move.w #imm`.

## Phase 5: native port (measurement first)

Criteria: `xmen2disasm/docs/phases/P5-port.md` (draft). Before any state moves, the target, the
exporter and the measurement exist and are proven on the phase-4 C (LESSONS.md "Phase 5 specific").

### XMen2Native and the export (2026-10-17)

- `XMen2Native` (CMakeLists.txt) = XMen2Stepped's sources (the D6 hand-C build) compiled with
  `XMEN2_STEPPED=1 XMEN2_NATIVE=1` (target-level only: /MP keeps batching), plus
  `game/runtime/export.cpp`; linked with `/MAP` (`build/Release/XMen2Native.map`). `xmen2check.py
  build` builds it with the other four runners. `xmen2_mem.h` NATIVE mode is PC mode for now:
  the place native types land.
- **Its sync rows are computed from the export image only** (`xmen2_spec.c` `xmen2_on_sync`:
  `xm_export(&image)`, then the same `sync_row` the other runners use; `XMEN2_SYNC_DUMP` dumps
  the image). `game/runtime/xmen2_image.h`: RAM, VRAM, CRAM (& $0EEE), VSRAM (& $07FF) in the dump
  files' layouts. The other runners now build the same CRAM/VSRAM bytes with `xmen2_words_be` and
  call `sync_row`: one CRC path.
- `xm_export`: (1) copy the emulated work RAM, (2) write every global of `xmen2_globals.h` by
  name, address and declared type (`build/native/xmen2_export_globals.inc`, generated at build
  time by `tools/export_table.py` from the snapshot headers: 549 globals, 62 arrays, 37 declared
  without a length, taken to the next global), `put_value` serializing each value in its 68000
  form (be<> big-endian, bptr/fnp raw, a record as its bytes; a record in native storage with no
  writer is fatal), (3) VRAM/CRAM/VSRAM from the engine's VDP. Counts (runner counters,
  `trace --mode native` JSON `exported`): `native_bytes` = work-RAM bytes written from storage
  outside g_ram, `copied_bytes` = the rest. Baseline on every run: **native_bytes 0, copied_bytes
  65,536** (no global lives off g_ram yet), the globals cover 14,851 RAM bytes, video 65,744.
- Negative test, `XMEN2_EXPORT_SELFTEST=1` (or a global's name): the global's last byte is zeroed
  in the image. Default `g_TextWinTop`: its low byte $FFC5A9 is 0 through TAS sync 4,528 and 5 from
  sync 4,529 (image dumps); the TAS trace with the self-test is equal through 4,528 and differs
  from 4,529, RAM CRC only (picture equal throughout). (First choice `g_P1Lives` differed at sync
  1: the lives are 8/9 from the first sync point, not only "at new game"; `g_LevelFrame` at sync 2.)
- **The picture, `trace --fb`** (stepped modes): since engine 22ed7f6 the frame-synchronous runner
  renders the whole frame right after the V-int at each sync point (`fsync_render`), at the start
  of the next runner frame, and runner frame k ends at sync k. `--fb` runs the runner with
  `--hash-frames 1` (main.c `[FBHASH]`: FNV-1a-64 of the framebuffer's active region, the raw VDP
  output, at the end of every runner frame) and adds column `fb_fnv1a64` to sync.csv: row k = the
  frame rendered after sync k-1's V-int (row 1: the boot's empty frame). The tool checks one hash
  per row. It is FNV-1a-64, not a CRC32, because that is what the engine computes; a CRC32 would
  need an engine accessor to `s_framebuf` (or a GameSpec `video` hook, which would also change the
  playtest build's widescreen options).
- **Result (engine 22ed7f6, the D8 Z80/render change):** the stepped-gen references regenerated in
  this tree (`synccorpus.py --mode stepped-gen --fb`, 272 s wall) equal the phase-4 ones on every
  row of all 76 runs: the Z80's V-int moved no sync row. `trace --mode native --fb` equals them on
  **all 76 corpus runs**, every row, the four CRCs and the picture (2,042,653 sync points; 0 misses,
  0 interpreter instructions; `synccorpus.py --mode native --fb --against`, 275 s wall at 24 jobs,
  longest fuzz-55800-s2 142 s). Before the bump the same 76 took 92.5 s (TAS alone 2,200 fps); the
  render costs ~3x (TAS alone 674 fps, 631 with `--fb`: the hash is ~7%). A trace that compares
  no picture skips the render since 2026-10-24 (`--no-render`, "Phase 5 harness" below).

### What the C still needs from the 68000 (`build --native`, baseline 2026-10-17)

`tools/native_scan.py` (pure-Python COFF reader, regular and /bigobj; MSVC names reduced to
`ns::name`): the undefined externals of every object of XMen2Native (from its .vcxproj; hand-C
wrapper `build/bridge/handc/<ADDR>.cpp` = `game/c/<ADDR>.c`), and the 68000-machine symbols the
link map says the exe defines. ~1-2 s warm (30 s on a cold cache right after a build).

| category (3,164 game/c objects) | references | files | symbols (files) |
|---|---|---|---|
| cpu68 | 2,986 | 1,018 | xm::call_slots 808, sp_restore 815, sp_reserve 767, g_frame/g_novalue 281 (NO_RETURN_VALUE), CPU_SetSR 11, CPU_GetSP 11, CPU_GetSR 9, irq_wait 3 |
| emu_ram | 3,716 | 2,057 | g_ram_ffff 2,057 (XM_G globals), g_ram 1,659 |
| bus | 2,526 | 868 | m68k_read8/16/32 ~815 each, write16 46, write32 29, write8 10 |
| rom_image | 1,957 | 1,957 | g_rom |
| fnid | 1,188 | 1,188 | xm::fn_value |
| generated | 0 | 0 | |

- The largest dependency is **call68**: a call through a function value stored in game memory
  (fnp, class methods, state functions) goes `xm::call_slots` -> recomp_call_addr -> dispatch ->
  the bridge's func_ADDR -> hcslot reads the 68000 stack slots, although every target is C. Its
  `Scratch` (host pointers on the 68000 stack, sp_reserve/sp_restore) references all three
  `m68k_read*` in its copy-back, so most bus reads are call68 too; the real hardware accesses are
  the writes (46/29/10 files). Native dispatch of stored function values (fn_host, typed call)
  is the first thing to port.
- g_ram/g_ram_ffff/g_rom also come from `xm::host`/`xm::addr` (every stored pointer, bptr),
  not only from globals and ROM data.
- Runtime objects (bridge, handc_rt, asm_conv, export, spec): cpu68 42, emu_ram 7, bus 12, rom 3.
- Link (`link.categories`): cpu_core 175 (exact_sched.obj, g_cpu and m68k_read/write in glue.obj,
  CPU_* in handc_rt.obj), interpreter 48 (m68k_interp.obj, m68k_decoder.obj), recomp_runtime 6,968
  (6,781 of them the bridge's func_/hcslot_/conv_ slot entries; glue.obj 145, dispatch 12),
  generated 1,951, emu_ram 3 (ram_views.obj). Compiler labels ($unwind$, string literals) and the
  CRT's inline printf/scanf COMDATs are left out; C tentative definitions (g_cpu, g_ram, g_x*), which
  the map lists as `<common>`, are resolved to their declaring objects from the COFF tables.
- **Generated code still linked**: 0 game functions (D6 holds), but 1,951 func_ definitions: 1,606
  A5 jump-table thunks (`jmp abs.l` entries; call_slots follows such a jump itself) and **345
  interior labels of C functions** (`game/xmen2.labels.toml`) in 37 generated bodies, e.g.
  `func_body_005CF8` inside Game_SceneLoop with 17 entries. D6's definition counts only function
  starts, so it never saw them. Nothing in the corpus showed a difference, but a dispatch to one
  would run generated code silently instead of stopping: the stepped build's skip list should
  take them (open, P3).
- `build --native` reads the MSVC build (COFF objects, .vcxproj, /MAP); elsewhere it says so.

### Builds (this machine, own build tree)

Clean build of all five runners (3 recompiler runs, 32 threads, + the scan) 3m42s; of the four
phase-4 runners alone 3m16s; after the rebase onto the D8 commits (engine and header changed:
nearly everything recompiles) 3m25s; one source changed 2m02s; nothing changed (`build --native`,
MSBuild up-to-date checks of 5 targets + the scan) 23 s. The scan is ~1-2 s warm, 15-30 s on the
cold cache right after a build. The build tree is ~0.7 GB without traces. Note: any edit of
`game/include/*.h` (even a comment)
changes the key of xmen2disasm's `cc.py --match-recomp` cache, so the next `phase.py 4`
re-matches every file once (a 6-file sample re-matched after this change).

**Stale chip copies (found 2026-10-30, fixed 2026-10-31).** The sound machines' chip copies
(`platform/native/{snd2,mus,prt,p34}_chips.cpp`, `*_psg.c`) `#include` the engine's
`audio/ym2612_ymfm.cpp` / `audio/sn76489.c`, which XMen2Native also listed as sources of their own.
MSBuild's file tracker, compiling a batch under /MP, credits every file read after the compiler
opens one of the target's sources to that source: the eight copies' entries in `CL.read.1.tlog`
were empty (the only 8 of 3,206), so touching the engine's FM wrapper rebuilt `ym2612_ymfm.obj`
alone, its PSG wrapper `sn76489.obj` alone, and no header under them reached a copy either: the
music machines ran the old chip. `OBJECT_DEPENDS` doesn't help (the Visual Studio generator writes
no AdditionalInputs for a ClCompile item, CMake 4.4). Fix: the engine's two files are no source of
the target any more; the first machine's chips compile through `snd1_chips.cpp` / `snd1_psg.c`
(an `#include`, no renames), like the other machines'. Check: every entry has reads; touching
`ym2612_ymfm.cpp` rebuilds the 5 `*_chips.obj`, `sn76489.c` the 5 `*_psg.obj`, `audio/ym2612.h`
the 5 chips + machine.obj + mixer.obj. A build tree from before keeps the empty entries until the
copies compile again, so each copy's file changed (a comment line) with the fix. The old and new
runners give the same notes (XMEN2_KEYON_LOG, every machine), sound and mp counters on boot,
scene3, scene18 and scene36 (`players=4`). The Linux build (Makefiles, the compiler's depfiles)
wasn't checked for the stale copies; it builds with the new source list.

### Phase 5 harness (P0 gates, 2026-10-17)

The P0 exit gates (xmen2disasm LESSONS.md "Kickoff checklist") measured by `tools/bench.py` ->
`docs/bench.json`: **clean build 213 s (< 5 min), corpus check 860 s (< 15 min), two build dirs
at once OK: all three pass.** Machine: a 16-core / 32-thread desktop; normal
priority; engine 22ed7f6. Numbers before 14:40 had another agent's 33-`cl` build running for part
of the time (noted where it mattered).

- **Builds.** Clean, five runners: 213 s; `cl.exe` 33 at once (mean ~29 while compiling), none
  during the first ~60 s (configure, recompiler build, three generations) and the links. Two
  fresh `XMEN2_BUILD` dirs at once: 354 s each. Nothing changed: 16-21 s (`gate.py`), 39 s the
  first time. After the engine bump: 238 s; a comment in a header: 133 s (the hand C compiles in
  three targets); relinking all runners: 35 s.
- **Reproducible runners** (CMakeLists `XMEN2_REPRODUCIBLE`, default ON): `/Brepro` on compile and
  link (no PE/COFF timestamps; `__DATE__`/`__TIME__` become "1") and
  `game/runtime/reproducible/genesis_build_info.h` ahead of the engine's (whose `git describe` of
  both repos changed every runner at every commit). Same SHA-1 for all five runners after: a
  relink; a comment edited in `xmen2_mem.h`'s PC branch; a comment line added there (lines
  shift); that header rewritten with LF endings; a planted bug, reverted, with a build killed in
  between; the worktree's build vs a clean dir vs two dirs built at once (bench). The exes hold no
  absolute paths. So caches can key on runner SHA-1: a commit that changes no code reruns nothing.
  (New worktrees check out CRLF here, `core.autocrlf=true`, the main checkout's files are LF: no
  effect on the runners; it does change `cc.py`'s match-cache keys.)
- **pccheck --all**: 558 s serial (`cl` max 1; partly beside the other build) -> **78 s** (pool
  of 32, mean 30 `cl`), same verdicts (3,164 OK, 162 with warnings). ~0.75 CPU-s per file, nearly
  all parsing the headers; no PCH is possible (`-D<Name>=hc_<Name>` renames the file's own
  prototype in them). MSVC only.
- **Corpus check, phase 4's way** (engine 22ed7f6): per run stepped-gen then handc trace, 24 jobs:
  414 s; then `verify --jobs 24`: 503 s; **917 s in sequence: over the gate**. Before the engine
  bump the traces took 62 s (1,460 sync points/s per job; the frame-synchronous render now costs
  ~3x: 422-446/s per job at 24 jobs, 515-535/s alone).
- **Corpus check, bench**: one pool of 32 runners holding the 76 verify runs (`verify --runs R`,
  the same per-run test) and 76 trace tasks (stepped-gen reference rows, then `--mode native`),
  longest first: **860 s** with the reference rows made fresh (an engine change); with them cached (a C
  commit) not measured yet (the references are ~6,100 of the 26,920 job-seconds). Job-seconds: verify 14,622, references 6,139, native 6,159 = 26,920
  in 860 s, 31.3 runners busy on average: CPU-bound, no single run is the pole (longest: verify
  fuzz-55800-s2 345 s at 172 fps; trace task fuzz-55800-s1 154 + 159 s at ~340 fps).
- **Where the time goes (for the savestate step, LESSONS item 2).** Per job at 32 at once:
  verify ~172 fps (TAS alone 273 fps; the timed runner without shadow tests 356 fps), stepped-gen
  and native ~345 sync points/s. (1) verify is 54% of the work, and 62 of its 76 runs are fuzz
  runs that replay the TAS up to their branch point: of 2,273,389 verify frames only 62 x 3,600 =
  223k are fuzzed; states every 1,800 TAS frames on both sides would cut verify ~4x and the fuzz
  traces likewise. (2) The render in frame-synchronous mode is ~2/3 of every trace (12,300
  job-s); traces that compare no picture (P1; only P7 does) could skip it (an engine switch:
  done 2026-10-24, `--no-render` below).
  (3) Shadow tests cost ~25% of the TAS's verify speed (273 vs 356 fps).
- **verify branches from the TAS (2026-10-24, (1) above for verify).** A run whose input starts
  with the TAS's first N >= 600 frames (all 62 fuzz runs at their branch frame; 11 of the 12
  scenarios, mostly at 2,345) is played as a branch of a process playing the TAS: the engine's
  `--branch-plan` (main.c "Branch plans") snapshots the machine after frame N, plays the run's
  remaining frames, writes its results and restores. In-process only: the snapshot is the
  engine's rollback state (rb_state.c), whose `exec` section is the game fiber's raw stack (host
  addresses). (Since 2026-10-25 the default is a process per branch from a state file: "TAS state
  files" below; `--in-process` is this.) verify.cpp keeps its testing state across a branch (`GameSpec.branch_save/
  restore`; its per-run JSON at `branch_end`), so a branch reports exactly what the run reports
  from power-on. `xmen2check.py verify` groups the branches into processes (`verify_units`:
  latest first, bounded so that, longest first on `--jobs` workers, they finish soonest) and
  reports them as `processes`; `--no-branch` is the control (every run from power-on).
  - Two gaps, found on the way. (a) The rollback snapshot had none of the exact scheduler's state
    (`exact_sched.c`: the 68000 clock and slice, the VDP FIFO/status/DMA, pads, the Z80 clock,
    the YM timers): the engine's determinism probe (`GENESIS_RB_PROBE=500:64`) forked at the
    first replayed tick (bus, z80) on every pass. Now an `exact` section (digested as `sched`):
    the probe passes 57/57 over the whole TAS (period 997, depth 64), and fails again with the
    section left out (`GENESIS_RB_NEGCTL_SKIP=exact`: asymmetric + diverging every pass). (b) An
    open test's frame on the restored stack holds a reference to its function's `Stat`, so the
    restore assigns into the existing map nodes; replacing the map made the second branch of a
    process differ (interrupt-skipped and checked counts in 2-4 functions).
  - Proof: a TAS carrier's final `state_fnv1a64`/`audio_state_fnv1a64` after branches equal the
    plain run's (timed and verify runners), its own verify JSON byte-identical; the full corpus,
    both ways on the same runner: **all 76 per-run JSONs byte-identical** and the merged
    `functions` equal (3,160, 0 mismatches). Again on the engine pinned with it (three more fork
    commits): the control's 76 JSONs byte-identical to phase.py 5's branched verify, and phase.py
    5, 6 pass (7: M5 passes, M4 at its 40/46 of 2026-10-23).
  - Time (24 jobs, the same runner, back to back): **597 s from power-on, 317 s branched** (-47%).
    Frames played 2,273,389 -> 1,055,149 in 76 -> 20 processes; the longest is 59,400 frames, as
    before (fuzz-55800's own length), so the TAS-length pole stays. `tools/bench.py` still plays
    each run alone (`--runs R`: a fuzz run is then a one-branch process, same frames as before);
    `tools/gate.py`'s 6,000-frame runs branch where they share the TAS's start.
- **Traces without a picture skip the render (2026-10-24, (2) above).** `--no-render` (with
  `--benchmark`): the engine's frame-synchronous runners (XMen2Stepped, XMen2SteppedGen;
  `exact_set_render(0)`, `fsync_render` returns at once) and XMen2Native (`machine_render_off`,
  the rollback replay's path in `plat_sync_point`) render no frame at their sync points. The
  render changes nothing the game reads there (the status read shows no sprite flags; netplay's
  replays already relied on it natively), so only the framebuffer stays empty. `xmen2check.py
  trace` passes it whenever nothing looks at the picture or the platform's per-frame work
  (`picture_free`: not with `--fb`, `--options`, the present log, flips, game rows, sessions,
  scenes, digests, state probes, `XMEN2_SHOTS`/`XMEN2_CAPTURE`); `--render` keeps it (the
  control); the trace JSON says which (`render`). The runners refuse it with `--hash-frames` and
  the other picture options.
  - Proof, all 76 corpus runs both ways on the same runners (24 jobs, back to back): every
    `sync.csv` byte-identical, stepped-gen and native (2,042,653 sync points each; stepped-gen
    equal to the phase-4 references, native to stepped-gen; 0 misses, 0 interpreter
    instructions).
  - Time: stepped-gen 228 -> 92 s wall, 5,269 -> 2,108 job-s (-60%; TAS 392 -> 1,018 sync points/s);
    native 180 -> 60 s wall, 4,147 -> 1,358 job-s (-67%; TAS 498 -> 1,539/s).
  - Engine 6693d84 is `--no-render` on ab07262. The fork's master (9bcb006, its merge with
    232cd0a) crashed a branched XMen2Verify process (0xc0000005, 3 of 3 replays; ab07262 2 of 2
    clean), so this pin leaves 232cd0a out (the cause and the fix: next bullet but one).
    On 6693d84: phase.py 5 10/10, phase.py 7 as before (M1 = phase 6 all pass, M2/M3/M5 pass,
    M4 40/46, M6 the user's).
- **The rows' CRC-32 takes eight bytes a step (2026-12-26).** `game/runtime/crc32_fast.h`
  (slicing-by-8, the byte loop's values), in `platform/native/main.cpp` and `game/xmen2_spec.c`: a
  sync row hashes 131 KB, 262 KB with `--game-rows`. A played run hashes nothing.
  - Proof, old runners against new: `sync.csv` byte-identical on the TAS's first 20,000 frames,
    native plain, `--fb` and `--fb --game-rows` (`game.csv` too), timed (`frames.csv` too) and
    stepped-gen; `digest.csv` too in a session of scene 1. Control: one table swapped, and the plain
    trace's `sync.csv` differs. `gate.py --mode native` passes. No online or state change.
  - Time, ms a frame, old and new taking turns, median of 5, with other work on the machine (70-80%
    CPU, so read the difference, not the level): native plain 0.934 -> 0.595, with `--fb
    --game-rows` 2.834 -> 2.301, stepped-gen 1.307 -> 1.078.
  - Every runner's SHA-1 changed, so the cached reference rows are made again, once, by the next
    phase run.
- **Exact mode's returns nobody waits for and the C callers (2026-10-24).** The fork's 232cd0a runs
  an RTS on from its address when no call site awaits it (generated JSRs await their return
  address: XCALL_BEGIN/END). The verification runner calls one function from C (verify.cpp
  run_gen) and so does the hand-C runtime (handc_rt.cpp call_slots, call_raw, jump_raw); neither
  awaited, so a run that returned anywhere but its caller ran the game on from there. A
  synthetic case of $15F572 at frame 2 did, untimed (no slices, no interrupts) and for ever,
  logging every instruction until the host stack ran out: 0xC0000005 with nothing printed, the
  private memory at 1.7 GB, in every verify process. Engine 00074ae adds `XAWAIT_ANY` (an await
  that takes any return); both C callers push it, so their run ends at its RTS wherever it goes,
  as before. On it: the process that died plays its TAS and 4 branches (peak 218 MB), the full
  verify passes (3,160 functions, 0 mismatches, 306 s), the native TAS's framebuffers equal the
  engine's with 232cd0a's sprite rules, and phase.py's smoke stage passes.
- **Jobs by threads, memory by a gate (2026-10-24).** phase.py 7 had been run at `PHASE_JOBS=10`
  after running out of memory once, which put every corpus stage on 10 of 32 threads (phase.py 7
  took 2 h 1 min that way). Measured at 24 jobs: stepped-gen runners 1.6 GB together, native
  0.7 GB, the WSL VM of the Linux checks ~2.4 GB, a branched verify process ~0.2 GB over a full
  43,200-frame + 4-branch replay (the ~1.06 GB ones of that day ran the crashing 9bcb006 engine
  above). So the job counts follow the threads (phase.py: the cores less two, `PHASE_JOBS` still
  wins; verify `--jobs 24`; synccorpus `--jobs`), and each pool starts a job only while 3 GB is
  free (since 2026-12-22 `tools/room.py` decides: promised memory and CPU too), or when none of its jobs is running, or after
  2 minutes; the first hold of a stretch is printed. Verify's per-run JSONs are byte-identical
  held (one process at a time) and not.
- **The gate after the speed-ups (2026-10-25).** phase.py 7 with this batch (jobs by threads and
  the memory gate, E4's first-flip search, native traces branching from the TAS, the smoke stage,
  the crash report) and the engine pin 00074ae, every runner-keyed cache cold: ~75 min (phase 7's
  own stages 1,794 s, D1 references included; M1 = phases 6 and 5 2,691 s) against 2 h 1 min the
  day before at `PHASE_JOBS=10` (7,291 s), every verdict as before (M4 40/46, M6 the user's).
  Stages then and now: M2 1,267 -> 718 s, E3 386 -> 132 s, E4 3,325 -> 1,428 s.
- **A crash names itself (2026-10-24).** A verify process that died of an access violation (the
  fork's 9bcb006) left exit 1 and nothing else: no PDB, no debugger, the stack unknown. Every runner
  now installs `xm_install_crash_trace` (game/runtime/crash_win.cpp; the engine runners at reset,
  XMen2Native first thing): for an exception nobody handles it prints `[crash] exception CODE at
  module+RVA (symbol+off)` and the host stack above it, unwound with the x64 unwind tables and named
  from the linker map (`/MAP` for every runner, beside it; xmen2check.py passes `XMEN2_CRASH_MAP`,
  runner copies don't carry it; the exe's bytes don't change and nothing ships it). xmen2check.py's
  trace, trace-group and verify put those lines in their failure message; verify keeps a failed
  process's stdout as `<name>.stdout`. `XMEN2_CRASH_FRAME=N` faults at runner frame N, the test:
  verify reports `[crash] exception C0000005 at XMen2Verify.exe+0x2d903a (xm_crash_test+0x8a) |
  #1 (xmen2_on_frame_post+0xf6) | #2 (genesis_sim_step+0x18a) | ...` after its own tests-open line.
- **Native traces branch from the TAS (2026-10-24, (1) above for the native corpus).** Phases 6 and
  7 trace the native corpus about nine times (`--fb`, full_rate_2p, 120 and 144 Hz, three widescreen
  passes, the state probe), each run from power-on. `xmen2check.py trace-group` plays them as
  verify does (`pack_branches`): a run whose runner-frame pads (`stepped_pads`, from its input and
  D1 reference) start with the TAS's for 600 frames or more is a branch of a process playing the
  TAS, from a save at the last frame they share (73 of the 75 other runs, in 22 processes).
  - The runner: `--branch-plan` (main.cpp `run_branches`). After frame AT it saves, plays the
    branch's script to its last frame with its own files (each a copy of this run's rows so far,
    then its own), its counters and benchmark line, and puts back everything: the savestate with
    its counters, and what no section holds (present.cpp's frame-to-frame state, the widescreen
    counters' strings, the export's and the memory census's counts, the reported snapshot sizes,
    the stack's paint). A branch point inside a state probe's window moves to the probe's start.
    `--hash-out` puts the `[FBHASH]` lines in a file, so a branch can start with its prefix's.
  - phase.py `Traces.prefetch` runs a stage's traces as one trace-group before the stage (P1, E3,
    E4, E5, M2) and hands each `plain()`/`run()` call its result; cache hits are left out.
  - Proof, all 76 runs alone and as a group, every option set phase.py traces the corpus with:
    every file byte-identical (sync.csv with the fb column, present.csv, game.csv, probe.csv) and
    the JSON equal less timings and `fiber_stack_peak`; probe_snap.csv's saves equal their re-saves
    at the same points (its hashes hold host addresses, so they differ between any two processes).
    `fiber_stack_peak` can differ: the game's fiber also runs the host's allocator (high_fps's
    render-time vector), whose depth depends on the heap's history (fuzz-09000-s1 at 144 Hz: 12,408
    alone, 10,384 as a branch, the rows the same).
  - Time (24 jobs, wall, alone -> group): plain 67 -> 34 s, `--fb` 236 -> 115, full_rate_2p
    236 -> 115, 144 Hz 648 -> 310, widescreen 298 -> 144, state probe 290 -> 140: about half, the
    TAS's own process (its 51k frames) now the long pole. The phase 6/7 corpus stages: ~54 -> ~26 min.
- **TAS state files: branches in processes of their own (2026-10-25).** The branching above stayed
  in-process (a snapshot holds the game fiber's raw stack), so every branch replayed the TAS's
  prefix in some carrier process: verify played 1,055,149 frames in 20 processes, a native pass
  ~1,010,000 in 22. Now the TAS run saves a state file at every frame a corpus run branches from it
  (`--state-at FILE`: lines `FRAME PATH`), and each branching run is a process of its own that starts
  from its file (`--state-load FILE`) as soon as the TAS run has written it. `xmen2check.py verify`
  and `trace-group` do this by default (`state_units`, `StateFiles`); `--in-process` is the
  branching above (the control), `--no-branch` every run from power-on, as before.
  - What makes a state loadable in another process (game/runtime/state_place.cpp): (a) the
    executable at the same base: the harness's runner copies have DYNAMICBASE cleared
    (`xmen2check.py fixed_base`; the build's runners and the package keep ASLR); (b) the game fiber's
    stack at a fixed address (engine `fiber_set_placement`, `GameSpec.game_fiber_base`,
    `XM_FIBER_BASE`) and XMen2Native's arena too (`XM_ARENA_BASE`); (c) the same /GS cookie: a
    frame's cookie is the process's random `__security_cookie` XOR its stack pointer, so every runner
    enters at `xm_entry` (`/ENTRY`), which takes `XMEN2_GS_COOKIE` before the C runtime starts; the
    harness gives one random value to all processes of a group (without it each keeps its own);
    (d) nothing a saved frame holds live on the heap: verify.cpp's open tests (`Ctx`) and per-function
    counts (`Stat`, referenced from the stack while a test is open across a frame's end) moved to
    static storage. The file records (a)-(c) (`XmPlace`: the PE timestamp and size, the image base, a
    hash of the cookie, the stack's range, the arena) and a load refuses any difference.
  - What a file carries besides the snapshot: the engine runners, verify's whole testing state and
    the spec's counters (`GameSpec.state_file_save/load`; the per-frame and sync CSVs refuse to
    load: not needed yet); XMen2Native, everything `run_branches` keeps outside the savestate
    (presentation, widescreen strings, export and census counts, reported section sizes, the stack's
    paint as a peak), capture.cpp's song classes, the options (a load with other options is refused)
    and where each of the saving run's files stood: a loaded run's files start with a copy of those
    bytes, as a branch's do. trace-group adds the fb column to sync.csv only once every process has
    ended (the copies read the TAS run's file as written).
  - `XMEN2_STATE_SCAN=1` (2: also the values below 4 GB) lists a saved stack's words that look like
    addresses outside the executable, the stack and the arena (stale slots show up too). At the TAS
    frames tried: one `private` word below 4 GB in a callee's home area, system DLL addresses (one
    base per boot in every process), the rest 68000 values.
  - Found on the way: players.cpp and present.cpp each had a namespace-scope `struct Mark` (8 and 32
    bytes), so the linker kept one out-of-line `std::vector<Mark>::_Emplace_reallocate` (present's)
    for both, and players' owner marks grew with 32-byte elements: garbage entries after each growth.
    Deterministic from power-on, so the in-process proofs never saw it; a loaded run grew the vector
    at another frame and counted player 1 drawn once more (widescreen_gameplay, fuzz-25200-s1/s2
    loaded at 22,455; from power-on 16,765, loaded 16,766). Both now have internal linkage; the
    counts from power-on stay as they were (every corpus run's JSON equal to today's runner's).
  - Proof, verify (all 76 runs, 24 jobs, XMen2Verify unchanged since): every per-run JSON
    byte-identical between today's runner in-process, this runner in-process and from state files
    (3,160 functions, 0 mismatches). Native (all 76 runs, the nine option sets phase.py traces the
    corpus with: plain, `--fb`, `--fb` full_rate_2p, 120 and 144 Hz with the present log, 16:9
    presentation with game rows, widescreen_gameplay, widescreen=0 with game rows, `--fb` with the
    state probe): every file byte-identical (sync.csv with its fb column, present.csv, game.csv,
    probe.csv; probe_snap.csv's saves equal their re-saves), the JSON equal less timings
    (`render_us_p99` too) and `fiber_stack_peak` (54 runs at 120/144 Hz: 11,688 in-process, 10,384
    loaded, the allocator's depth as above). Three ways: today's runner in-process, this runner
    in-process and from state files, all equal; widescreen_gameplay also from power-on, equal
    (2,042,653 sync points a pass). XMen2Native's last build differs from the one proven only by the
    `XMEN2_STATE_SECTIONS` line below.
  - Cross-process loads with a negative control: `uv run tools/statecheck.py` (~40 min). A run
    saves at three frames; each state is loaded by a process of its own runner copy, then once per
    section left out (`--state-skip`, `GENESIS_RB_NEGCTL_SKIP`, `XMEN2_STATE_SKIP_TESTING`); native
    runs also save at a later frame, where each section's SHA-1 is compared (`XMEN2_STATE_SECTIONS`,
    the fiber's raw stack excepted). Four configurations: verify (the TAS to 9,000, states at 2,345,
    4,500, 7,200: JSON, counters, final state hash), the native TAS (stepped, to 15,000: 3,000, 7,200,
    12,600), the TAS in the session machine at 16:9 (to 8,000: 2,400, 4,800, 7,200) and scene 1 with
    `players=4 --session 1` (to 4,433: 1,200, 2,400, 3,600; the framebuffers too); native outputs
    sync.csv, digest.csv, counters. Every load the same as the run that saved it. Caught when left
    out: all ten native sections (sound only in the session machine, players34 and p34video only
    with four players, p34video from 2,400: nothing of it is drawn at 1,200), and exec, cpu, sched,
    exact, ram, machine, fm, psg and the testing state; not caught: evq (empty at every frame's
    end: 4 bytes, count 0), input (the pads, set from the script before every frame, and a tick
    count nothing reads), game (0 bytes: this game keeps no rollback state of its own). Refused:
    another cookie, the build's own (ASLR) runner. Loaded anyway (`XMEN2_STATE_PLACE_UNCHECKED`)
    with another cookie, verify dies of a failed cookie check (0xC0000409); the native runs play
    on (no frame with a cookie returned there).
  - Time (24 jobs, wall, back to back on the same machine; today's runner in-process -> this runner
    in-process -> state files): verify 295 -> 259 -> 215 s (frames played 1,055,149 -> 436,659,
    processes 20 -> 76; the TAS's own run, 57,465 frames in 208 s, is now the whole wall time).
    The native passes (sync points played ~1,010,000 -> 407,953, processes 22 -> 76): plain 34 ->
    35 -> 32 s, `--fb` 113 -> 122 -> 106, full_rate_2p 113 -> 121 -> 106, 120 Hz 266 -> 283 -> 247,
    144 Hz 303 -> 304 -> 277, 16:9 presentation 137 -> 133 -> 123, widescreen_gameplay 121 -> 127 ->
    105, widescreen=0 115 -> 117 -> 104, state probe 139 -> 152 -> 131; all nine 1,340 -> 1,393 ->
    1,230 s (-8%; the in-process pass of this runner had a negative-control run beside it). The
    native passes gain little: the TAS's own trace was already their pole (its 51,209 sync points in
    one process, at whatever the options cost), and what branching saves is only the other cores'
    replays, which competed with it. Splitting the TAS's own trace needs states it can't make for
    itself any faster: a cheaper producer (no render, no outputs) whose states a pass with outputs
    can load, so the counters, files and the fb column at a segment's start must not depend on the
    outputs the producer skipped (not true today: the export's counts, present.cpp's state, the
    frame the fb column hashes). verify gains more: its pole was a carrier of 59,400 frames
    (fuzz-55800's TAS prefix and its own), now the TAS's own 57,465, with ~620,000 fewer frames
    played beside it.
  - phase.py 7 at its default 30 jobs, this change against the run of the same morning (M4's, the
    runner caches cold in both but for this one's D1 references and part of M2, which a first,
    interrupted attempt had made): M2 742 -> 387 s, M3 533 -> 533, M4 129 -> 125, M5 233 -> 230,
    E3 128 -> 126, E4 1,420 -> 1,162, E5 399 -> 332 (E1 221 -> 528: its verify and stepped-gen
    references ran cold here, cached there); the corpus stages (M2, E3, E4, E5) 2,689 -> 2,007 s.
- **E4's latency runs from TAS state files (2026-10-25).** E4's latency search played 30 runs of the
  TAS's prefix from power-on (10 `--flip-scan` spans, 10 `--flip N` runs at 144 Hz and the same 10
  at 60 Hz: 760,855 frames). They differ from the TAS only from their first flipped frame on, so
  they now start from a state of it.
  - The runner: `--state-load` takes `--flip N` and `--flip-scan LO:HI:L` when the state is of a
    frame before N (LO): up to there the run is the unflipped one that saved it; a later state is
    refused (exit 2). `--state-at` still takes no flip.
  - `xmen2check.py trace` (native): `--save-states K` saves a state every K runner frames in
    OUT/states, with states.json (the frames, the /GS cookie the loading processes take, the
    runner's hash, the options, the script). `--load-states DIR` starts from DIR's last state
    before the run's first flipped frame or first differing pad; with none there, from power-on
    (`loaded_at` in the JSON). The saving run's files must stay where they are: a loaded run's
    start with a copy of their rows.
  - phase.py E4 (xmen2disasm): the 60 Hz and 144 Hz present-log TAS traces save a state every 600
    frames (85 each, 27 MB), in parallel with the `--fb` one (they ran one after another). The scans
    and the 60 Hz flips load the 60 Hz states, the 144 Hz probes the 144 Hz ones.
    `PHASE_E4_STATES=0` plays them all from power-on (the control); E4 logs each part's time.
  - Proof:
    - A producer's sync.csv, present.csv and counters equal the same trace's without
      `--save-states` (less timings), at 60 and 144 Hz.
    - phase.py 6 with `PHASE_E4_STATES=0`, then phase.py 7 with states, on this runner: all 30
      latency runs byte-identical to their power-on twins (flip_scan.csv, present.csv, sync.csv).
      The same probes were found, and the verdict text is the same but the render p99 (1,261 /
      1,241 us).
    - phase.py 7: 6/7 as before (M1-M5 pass; M6 the user's).
  - Time, E4's parts (30 jobs; control -> states):
    - the TAS traces: 209 -> 215 s;
    - the flip scans: 284 -> 225 s (the scan itself dominates: each flipped frame plays 41);
    - the probes: 294 -> 7 s;
    - together 787 -> 447 s.
    E4 was 1,258 s in the control (its corpus passes 470 s, cold), 448 s with states (those
    cached).
    Every verdict as before (M6 the user's).
- **Split runs: segments from a --no-pixels producer's states (2026-10-26).** With the branches
  in processes of their own, a native pass was still bound by the TAS's own trace (51,209 sync
  points in one process), and behind it by idle (33,001 frames) and scenario-continue /
  game-over (30,412 and 27,135 after their branch frame). A trace-group with pictures now
  splits every run longer than `--segment-frames` (4,000; `0` is the control, the run in one
  process). A line (the TAS's, or such a run) has:
  - a producer that plays its input with the runner's `--no-pixels`: everything a render does
    but its pixels. The sync point still sets up and puts back players 3-4's sprite chain and
    the widescreen shift, present.cpp still plans and counts its frames in between (without
    writing VRAM), and every picture hash is 0 (the [FBHASH] lines, present.csv, probe.csv). It
    saves a state at each of the line's segment starts (the TAS's: at every branch frame and
    every other line's start too). A long run that branches from the TAS loads the TAS
    producer's state first;
  - segments: segment k plays from its start to the next with the run's outputs, segment 0 from
    the line's start (power-on, or the TAS producer's state).
  - The state a producer saves is the drawing run's: nothing a state holds comes from pixels.
    The counters, present.cpp's frame-to-frame state and the export's counts all come from the
    game's memory and the VDP's. Only the render times differ: a producer notes none, so each
    segment's `XMEN2_RENDER_US` file has its own, and the run's `render_us_p99` is computed over
    all of its segments (as present.cpp does: index (n - 1) x 0.99). `fiber_stack_peak` is the
    deepest of any segment.
  - `split_finish` joins a line's files: segment 0's whole, then each later one's own rows. A
    loaded run's files start with the bytes it copied from the producer (the runner prints
    `[state] prefix KIND LEN` at a load), and the picture hashes in those rows are 0. Checked as
    the files are joined:
    - each segment's copied prefix is exactly as many bytes as the segments before it wrote;
    - the producer's sync, game and digest rows (no picture in them) are byte-identical to the
      drawing segments'. This proves the producer's game is the drawing run's at every sync
      point.
    A run that is not split but loads a TAS producer's state gets the TAS line's rows in place
    of the copied ones (`patch_prefix`), with the same two checks. A line from the TAS's state
    gets them in its segment 0 first. The run's JSON is built from its last segment's counters,
    which go with the states from power-on.
  - Not split: a pass without pictures (the plain pass: its producer would cost as much as the
    run), verify (its cost is the testing; a producer without it would give other testing state
    at each start, other sampling, other results), and the engine runners' D1 and stepped-gen
    references. Those are cached by runner hash and run cold only after an engine change; in the
    phase 7 log their stage is 20-190 s, cached. Their CSVs refuse to load from states anyway.
  - The other runs' `render_us_p99` now covers their own frames only (a run loaded from the
    TAS's drawing state also counted the TAS's renders before its branch). phase.py reads only
    the TAS's.
  - Proof, all 76 runs, 30 jobs, on this runner: split against `--segment-frames 0`, every file
    byte-identical (sync.csv with the fb column, present.csv, game.csv, digest.csv, probe.csv,
    fbhash.log) and the JSON equal less timings and `fiber_stack_peak`; each probe_snap.csv's
    saves equal their re-saves. The unsplit outputs equal phase.py's cached traces of the runner
    before the change, byte for byte (sync, present, game and probe files of all 76 runs). Option
    sets: `--fb`, `--fb` full_rate_2p, 120 and 144 Hz with the present log, 16:9 presentation with
    game rows, widescreen_gameplay, widescreen=0 with game rows, `--fb` with the state probe.
  - Time, wall per pass, unsplit -> split: 105 -> 52 s, 105 -> 52, 250 -> 105, 279 -> 115,
    127 -> 68, 111 -> 55, 102 -> 57, 128 -> 62; the eight passes 1,207 -> 566 s. A split pass
    plays 129 processes (11 producers, 53 segments). It ends close to its work on 30 jobs: `--fb`
    at 42 s (37 s), 144 Hz at 108 s (98 s); the harness adds ~10 s. The TAS producer takes
    32-39 s to frame 49,569 (54 s at 16:9, whose producer runs the widescreen checks too). It
    bounds the last branches, which load near its end, and the 16:9 passes.
  - phase.py 7 on this runner: 6/7 as before (M1-M5 pass; M6 the user's). The stages that
    are split, cold (a new runner hash), against 2026-10-25's phase 6 log: E3 128 -> 75 s, E5
    399 -> 234 s; E4's corpus passes ~470 -> ~270 s (its TAS traces 188 s, flip scans 238 s,
    probes 7 s, as before).
- **Phase 7's own stages (2026-10-26).** With phase 6 split, M2 and M3 were phase 7's longest
  stages after M1 (596 and 537 s cold). From the traces' file times:
  - M2's negative control played the whole TAS for each section (10 at once, 245 s each, after a
    163 s whole baseline and a scene1 one, in series), but every section is caught by sync point
    2,100: arena, machine and platform at 300, the four sound sections at 300 (snapshot bytes),
    fiber at 2,100 (snapshot), players34 and p34video only on scene1 (1,200 and 1,500). phase.py
    now plays every control run and its baseline to runner frame 3,000 first (`M2_CUT`), scene1
    before the TAS, and the whole input only for a section the cut runs don't catch: a cut run
    is the whole one's prefix, so the verdict is the same. P7-multiplayer.md's measurement says so.
  - Sessions play in real time, 4 at a time in plan order: om-linux (254 s) started last, and it
    spent 113 s of that in WSL's `native-build` beside three real-time sessions. phase.py now
    starts `native-build --wsl` (new here) and the D1 references of the runs other than the
    TAS's beside the smoke stage, starts a plan's sessions longest first (the offline run's sync
    points by the link: `bad` x1.45), and plays 8 at a time (`PHASE_SESSION_JOBS`). The 10-22
    lateness at 11 at once had the WSL build running beside the seats; at 8 every `mid` seat was
    as late as at 4 (at most 0.41% and 0.34% of its frames, the bound 1%; the same world seats
    ~11 late frames both ways). A second run at 8: at most 0.34%, M3 207 s, M5 141 s.
  - Cold (native traces, sessions, D1 and stepped-gen references dropped from the cache, as in
    the split runs' gate), against that gate: smoke and D1 404 -> 315 s, M2 596 -> 170 s, M3 537
    -> 430 s (4 at a time) -> 206 s (8), M5 234 -> 187 -> 141 s, M4 and M1 as before; phase 7
    without its build 3,324 -> 2,678 s at 4 at a time, ~2,400 s at 8. Every verdict as before
    (6/7, M6 the user's).
- **Disk.** A trace used to copy every runner (70 MB) to `OUT/runner` and keep it: 5.3 GB per
  mode over the corpus (phase4-decomp's `build/phase_traces` holds 27 GB, mostly these); the
  phase-4-way measurement above left 456 such copies, 31.9 GB. Now a trace copies its own runner
  and DLLs and deletes them after a pass (kept on failure, on a nonzero counter, with
  `--keep-runner` / `XMEN2_KEEP_RUNNER=1`; nothing in xmen2disasm's `phase.py` or the
  first-divergence tools reads `runner/` after a pass): 0 bytes per passed trace. verify's 24
  copies (1.7 GB left behind) are XMen2Verify only (~32 MB each) and go after a pass. The trace
  JSON's `exe` is now the build's runner, plus `exe_sha1`.
- **verify fails loudly** (LESSONS item 6: two full verifies ran on after a fatal had stopped
  testing, 498 and 416 functions checked). The per-run JSON has `stopped_early` (null or why),
  `frames`, `functions_tested`, `calls_checked`, `calls_refused`. Testing stopped when the run
  ended on `xm::fatal` (its message is kept), inside a C run or synthetic case (untimed: one open
  at the end never returned), or after >= 60 frames in which every call of a function under test
  was refused (a C run or case open, or MAX_DEPTH). `xmen2check.py verify` exits 1 naming the run
  and reason, also when a run played short of its frames or its runner failed, and kills the
  runs still going (`--keep-going` plays all). `calls_refused` is ~580k in a normal 6,000-frame
  run: callees inside C runs, cleared when the C run returns. Proof: `XMEN2_VERIFY_DEV_STOP=3000`
  on fuzz-01800-s1 + scenario-pause-cheats: exit 1, "fuzz-01800-s1: testing stopped early: no test
  could open from frame 3000 to the end (2400 frames ...) (475 functions tested)", the other run
  killed; without it: exit 0, 560 / 549 functions tested, 0 mismatches.
- **The worker gate**, `tools/gate.py` (own worktree and build dir; files = changed vs the merge
  base with origin/main, or `--files`): build, pccheck, MPW match of changed files that matched at
  the end of phase 4 (`docs/p4_mpw_matched.txt`, 3,034, from the D4 ledger), verify of the changed
  functions (all of them when anything but game/c, game/verify or docs changed) on tas +
  scenario-two-player/pause-cheats/options-menu/char-nightcrawler x 6,000 frames, and the TAS's
  first 6,000 sync points in `--mode native` against stepped-gen rows of this build (made once per
  XMen2SteppedGen hash, cached in `.git/xmen2-cache`). Fail-fast, independent steps at once.
  No change: PASS 58 s (verify: 663/3,160 functions checked, 1.16M calls). Two files: 32 s.
  Planted bugs: Obj_UpdateBox `boxRight + 1` (not matched) -> FAIL at verify, 44 s ("call 1: RAM
  FFEAFB: generated 7A, C 7B"; the trace step alone also fails, sync 247 RAM); Obj_GetLiftCarrier
  without `|| type == '#'` (matched) -> FAIL at mpw, 2 s, build stopped; a missing `;` -> FAIL at
  pccheck, 1 s. Reverted, every runner hashes as before. A header change re-matched all 3,034
  files (~2.4 s each, 8 at a time: ~15 min). Since xmen2disasm cc.py `mpw_view` (2026-10-17) the
  cache keys on what MPW compiles, so edits to the PC or native branches (and line endings)
  re-match nothing; whether MPW matching stays through phase 5 is P5-port.md R4.

### P3 and P4: no 68000 calls, the platform layer (2026-10-21)

`build --native` object scan of the game objects after this batch: **cpu68 0 (was 2,986), bus 0
(was 2,526)**, and no hardware address literal in game/c or game/include. emu_ram 3,702 and the
link-map categories (P5, P6) are next.

- **Calls through stored pointers (P3).** NATIVE mode's `fnp::operator()` builds `narg`s
  (xmen2_mem.h `make_narg`: a value as the slot call68 pushed; a pointer to host memory, a
  caller's local, as itself) and calls `xm::call_native`, generated by bridge.py
  (`native_calls`): one thunk per C function, typed by its prototype (`from_narg` converts like
  the slot entry's `from_slot`; a plain `short *` / `long *` parameter given a game-memory address
  gets the slot entry's host copy), the result into `xm::g_d0` with the slot entry's width (a
  `short` keeps d0's upper word, as `move.w` does), and the caller reads d0, as it read D0 after
  call_slots. The value goes through jt `jmp abs.l` and AI-script `jmp d(a5)` steps first (as
  call_slots), then a binary search; a value where no C function starts (a fragment, an interior
  label) is fatal, so no generated code can be reached silently (P6). The stack region moves by
  what call68 reserved (host-pointer copies, slots, return address), so escaping locals keep the
  original's addresses. Old-style calls with fewer arguments than the prototype get zeros and a
  one-time stderr line (none on the 6,000-sync TAS).
- **NO_RETURN_VALUE** is `return 0` in NATIVE (no flag): the macro's contract is that no caller
  reads the value (state functions), and a stored-pointer call then sets d0 to 0 where the slot
  entry left it. The 6,000-sync native TAS trace is equal; the corpus is the proof.
- **SR and A7 (P3)**: the 11 asm functions' `CPU_GetSR/SetSR` are the platform's interrupt state,
  `plat_sr()` / `plat_set_sr()` (the 68000 SR's layout: bits 8-10 the mask); `IRQ_WAIT()` is
  `plat_wait_vint()`. The escaping-local sites (9 files, PlayerSelect_Run's fixed frame,
  Sys_GetStackPtr, Scaler_BeginPass's never-reached `direct == 0` path that reads its caller's
  slots) use `xm::frame_mark/frame_alloc/frame_release`, the stack region of game memory: in the
  recomp runners A7 (handc_rt.cpp), in the native runner its own mark (P6). All of it is under
  `#ifndef XMEN2_MPW` or in asm functions, so no MPW match changes. `irq_vector` (asm_conv.cpp)
  saves and restores `xm::g_d0` as it does D0.
- **The platform layer (P4)**: `platform/xmen2_platform.h` holds the hardware names; in MPW they
  are the addresses (moved from xmen2_mem.h with their comments: MPW compiles the same text), in
  PC and NATIVE each is a port of a C API (`plat_vdp_data_write16`, `plat_vdp_status16`,
  `plat_io_read8(reg)`, `plat_z80_ram_write8(off, v)`, ...; reads and writes in the original's
  order and width). `platform/plat_engine.cpp` implements it for the recomp runners with
  `m68k_read*/write*` at the same address and width, so their logical positions, verify's
  hardware supplies and device effects are unchanged. The include path gains `platform/` in
  CMake, pccheck and the build snapshot; xmen2disasm `cc.py` copies `platform/*.h` next to the
  source too (`game_headers`) and keys its match cache on them.
- **The MPW toolchain was damaged** (2026-10-21) by gate runs that killed `mps` jobs mid-compile
  (the gate stops its other steps when one fails): `mpw-c-3.3.3/Tools/RESOURCE.FRK/C` was deleted,
  and every later compile failed "Unable to open the resource fork" (not a verdict on the C).
  Restored from `raw/Tools/C.bin` (MacBinary; the same extraction reproduces DumpObj's fork byte
  for byte). xmen2disasm `cc.py` now runs a private copy of the compiler in each job's temp dir.
- **Stale name tables**: the main xmen2disasm checkout's `build/recomp` (the handoff tables cc.py
  resolves references with: `ram_globals.csv`, `jumptable.csv`) was from 2026-10-15 (497 of today's
  549 globals); phase 4 had matched with a newer one in its own, since removed, worktree. With it,
  129 files that match reported NO MATCH (`A5 -$3A40 -> jt None`: g_ActionButtonMasks unknown).
  `uv run tools/handoff.py` refreshed it, and cc.py's match cache now keys on those tables too (it
  had kept the wrong verdicts).
- **Gate**: its MPW step goes through `cc.py --match-recomp --only` (cached by what MPW compiles),
  so a header edit outside the MPW branches re-matches nothing. The D1 references the gate and
  `phase.py 5` use are in xmen2disasm `build/phase_traces` (`*-recomp-sync`, regenerated by
  phase.py's D1 stage: 76/76 in 316 s; `inputs/` holds the exported inputs).

### P5, P6, P7, P8: the native runner (2026-10-21)

XMen2Native is now its own program with no 68000 in it (`platform/native/native.cmake`):
the hand C in NATIVE mode, `bridge.py --mode native` (C-visible wrappers that keep the
function-reference context, the function table, the typed stored-pointer thunks; no slot entries,
no dispatch), the memory layer `game/runtime/native_rt.cpp`, the exporter, and `platform/native/`
(the machine, the host side, the two ways into the game). From the engine only the video model
(`video/genesis_vdp.c`), the Z80 core (superzazu) and the sound chips with their mixer. Object
scan: cpu68, emu_ram and bus all 0 in the game objects, and the link map defines nothing of the
68000 (`link.forbidden` empty: no exact_sched, glue, interpreter, dispatch, generated code,
ram_views, handc_rt or asm_conv).

- **The machine** (`platform/native/machine.cpp`) is the frame-synchronous machine of the stepped
  runners, adapted from the engine's exact_sched.c (fsync mode), genesis_machine.c and
  genesis_bus.c (PolyForm Noncommercial, Matthew Stan; the notice is in the file and the package's
  LICENSES): the VDP ports with DMA done at once (sources read through the memory layer's 68000
  view), the status' alternating VBLANK bit, H/V counter 0, the pads (6-button protocol, as the
  runners' settings), the Z80 bus request/reset lines with the 8-line slice after a release, the
  Z80's frame with its V-int line, the YM2612 timers the driver polls. Accesses the game never makes
  (a YM2612 read or write from the 68000 side, Z80 RAM without the bus, the Z80 writing the 68000
  bus through its bank window) are fatal, not modelled. The sync point is `VDP_WaitVBlank`'s
  wrapper (depth 0): the row, the end of the runner frame (picture hash, present, benchmark), the
  next frame's pads and Z80 frame, the V-int, the render; `IRQ_WAIT` takes the V-int alone. The
  V-int moves the stack region by its 6-byte frame and the vector's 20-byte movem and restores d0
  around the handler, as the recomp runners did. Interrupt state starts at $2704 (the exact reset).
- **The host side** (`platform/native/main.cpp`): the user's ROM, SHA-1 checked (R2; a wrong ROM
  exits 2); the recomp runners' options (`--benchmark`, `--input-script` PADS/WAIT, `--hash-frames`,
  XMEN2_SYNC_CSV/SYNC_DUMP/STACK_LOW) and counters line, so `trace --mode native` drives it
  unchanged; sync rows from the export only. Without `--benchmark` it is played
  (`host_sdl.cpp`: SDL2 window, keyboard and controllers, the sound, paced to 59.92 Hz; F11
  fullscreen; `--quit-after N --screenshot F.bmp` for a smoke test). The frame's sound is mixed
  right after the Z80's frame (so the chip writes of one Z80 frame are drained together).
- **Host byte order (P5, R1 (b))**: in NATIVE every game-memory scalar (s8..u32, stored pointers)
  is `xm::mem<T>` (xmen2_mem.h): in the arena it is stored in host byte order and each byte has a
  store tag (0 a byte, or width << 4 | index for a byte of a word or long stored whole). A read at
  the width it was stored is a host load; any other read (a word of a long, a byte of a word, two
  bytes as a word) is assembled from the bytes as the 68000 sees them, and a store that cuts a unit
  turns its other bytes into bytes. So the arena always holds exactly the 68000's RAM, the export is
  a per-unit byte swap (`xm_ram_image`), and no source had to change. In the ROM image the same
  types read big-endian; in host memory (a C local of a game type) host order. Copying one record
  to another goes field by field through the value (ROM records into RAM convert). On the TAS's
  first 1,500 frames: 59,862 of 65,536 RAM bytes are host-order words/longs, 5,674 bytes; 868k
  reads and 31k writes took the slow path (layout-dependent code: byte loops over records,
  Mem_Copy). Corpus: equal everywhere, so P5's `copied_bytes` is 0 (every byte is the arena's).
- **The export** (`game/runtime/export.cpp`) is the arena's 68000 view, then every global of
  xmen2_globals.h by its declared type (a global not at its declared arena address is fatal), then
  the video model. `native_bytes` 65,536, `copied_bytes` 0.
- **Results**: TAS 51,209 sync points equal, the four CRCs and (`--fb`) every framebuffer (P7),
  with both the big-endian arena and the host-order one; the corpus 76/76 equal (big-endian arena:
  6 min 49 s at 12 jobs). Speed ~600-950 sync points/s per job (the stepped-gen reference ~345).
- **The package** (`xmen2check.py package`, P8): XMen2.exe, SDL2.dll, README.txt and LICENSES/
  (segagenesisrecomp's PolyForm license and third-party list, SDL2, ymfm, superzazu) zipped;
  `tools/romscan.py` finds no 256-byte ROM window in any of them (any shared window holds three
  aligned 64-byte blocks of the file; every 64-byte ROM window is indexed by a rolling hash; a
  300-byte ROM slice in random bytes is found, a 200-byte one is not); the unzipped package plays
  600 frames on the ROM and refuses a ROM with one byte changed.
- **Linux (P9)**: `package --platform linux` runs `xmen2check.py native-build` in this machine's WSL
  Ubuntu (GCC 15, CMake 4.2, Ninja; `libsdl2-dev pkg-config ninja-build` installed 2026-10-21, as
  R7 says), CMake `XMEN2_NATIVE_ONLY` (only XMen2Native: no recompiler, no generated code), build
  dir `~/xmen2-native-build` (WSL's own filesystem). GCC gets `-fwrapv -fno-strict-aliasing` on
  the native target. The package (`xmen2`, README, LICENSES; SDL2 is the system's) has no ROM
  window, plays and refuses as on Windows, and **its TAS trace in WSL equals the stepped-gen
  reference at all 51,209 sync points**. One fix it found: `g_snd_frame` was defined twice
  (chip_trace.c and machine.cpp); MSVC had linked two different variables (C++ name mangling),
  GCC refused. machine.cpp now uses chip_trace.c's.
- **Reads through a null reference** (P5-port.md "Platform layer": in the memory layer, not in
  scattered guards): in NATIVE a game-type read whose host address is within 64 KB of null reads
  the ROM image there, big-endian, which is what the 68000 reads (its vector table); a store there
  is fatal. `XMEN2_NULL_SELFTEST=1` proves it (a word at +4 and a long at +$78 through a null
  pointer equal the ROM's; GCC gets `-fno-delete-null-pointer-checks`). The six phase-4 guards
  (`grep -n Vectors game/c/*.c game/include/xmen2_macros.h`) stay: the MPW and PC modes need them.
- **Frame time (R5's work item: D8 chugged in the Sentinel escape on a slower Linux PC).**
  `XMEN2_FRAME_TIMES=path` logs each runner frame's wall time. The whole TAS headless on the
  16-core desktop (with `phase.py` running alongside): 636 fps, median 1.7 ms, p99 2.0 ms,
  p99.9 2.9 ms, worst frame 17 ms (single frames at scene loads, where the original lags too).
  So sustained play needs ~10% of a 60 Hz frame here; the D8 build ran the engine's stepped
  runner (68000 state, dispatch, ~345 sync points/s per job), the port about twice as fast. A
  played run no longer builds the export image every frame (it compares nothing): that was
  ~0.3 ms a frame.

## Phase 6: enhancements (options of the native runner)

Criteria, rulings and the measurement contract: xmen2disasm `docs/phases/P6-enhance.md`
(approved 2026-10-21, R1-R7). Checked by `uv run tools/phase.py 6` there.

### E2: the options (2026-10-21)

- `platform/native/options.cpp`: the table (`full_rate_2p` 0/1, `high_fps` 0 or a rate in Hz,
  listed 120/144/165/240, any of 61-1000 accepted; `widescreen` 0 / `16:9`), each off by
  default. `--options K=V,...` on any run, `xmen2.ini` beside the runner (`[options]` section,
  `K=V`; the runner's own directory, not the working one), the command line winning; an unknown
  option or value exits 2. `--options --json` prints the table, the effective values and the
  settings file path, and exits before the ROM is read.
- The game's C reads them through `g_opt` (`platform/xmen2_options.h`, included by
  `xmen2_platform.h` under `XMEN2_NATIVE` only), always in native-only branches.
- `xmen2check.py options --json` adds `from_settings`: the effective values a private runner
  copy reports with an `xmen2.ini` setting every option to its first non-default value.
  `trace --mode native --options ...` passes them on; its JSON adds `options` (effective) and
  `enhance` (the counters, from the runner's counters line). `package` adds the packaged
  runner's `--options --json`.
- `enhance` counters: `two_player_frames` / `two_player_step_frames` read `g_PlayersAlive`
  ($FFC920) == 2 / `g_TwoPlayerStep` ($FFC922) at every sync point (`plat_sync_row`);
  `frame_tick_waits` counts the V-ints `plat_wait_vint` (IRQ_WAIT) takes.
- **Which corpus runs have two players** (options off): only `scenario-options-menu`, 3,192 of
  its 6,070 logic frames (3,194 with the step flag; 746 frame-tick waits). The TAS and
  `scenario-two-player` never have two players alive in a level: each has one frame with
  `g_TwoPlayerStep` set and no wait: sync point 1 (see E3). Every other level: "Two players in every level".

### E3: two players at the full rate (2026-10-21)

- **Who sets `g_TwoPlayerStep`.** `Level_FrameLoop` (`1FA124`) every pass (`g_PlayersAlive == 2`),
  then waits for the frame tick (`IRQ_WAIT`) in stepped frames. `PlayerSelect_Run` (`0656B0`)
  never sets it: it inherits the last level pass's value (two players: it waits and steps by 2
  too). `Level_Load` (`1F98A8`) sets 1 and `SentinelsA1_LoadLevel` (`0E78F2`) sets 0 then 1: both
  hold only until the frame loop's first pass, in one-player games too (every run has the flag
  at sync point 1: the power-on `Level_Load`, before any frame loop). `BaniMazaA1_`, `SavageC1_`
  and `SavageB1_LoadLevel` (`0383DC`, `0C0E54`, `0C1258`) set 1 then 0 at once (no effect).
  `Cerebro_PlayIntro` paces itself by V-blank counts in every mode, not by the step.
- **The option** is one native branch in `Level_FrameLoop`:
  `g_TwoPlayerStep = g_PlayersAlive == 2 && !g_opt.full_rate_2p`. So the frame-tick wait and
  every `g_TwoPlayerStep ? 2 : 1` go with it, and `PlayerSelect_Run` inherits the 0. The loaders'
  1 stays (it is one-player behaviour too, and E3 requires one-player runs unchanged).
- **Logic frames** for the `enhance` counters are sync points inside the game's frame loops
  (`g_InLevelLoop`, $FFC942: `Level_Run` sets it around `Level_FrameLoop`, `PlayerSelect_Run`
  around its loop), not the loads and fades between them, where the loaders' 1 sits.
- **Result** (corpus, `--fb`): the 75 runs without two players have identical rows and frames
  with the option on; `scenario-options-menu` (3,192 two-player frames) has 0 stepped frames and
  0 frame-tick waits with it on, and runs to its end.
- **Played two-player speed with the option off.** The frame-synchronous machine (P5 R5) shows
  one frame per logic frame, so two players (logic stepping by 2) played at twice the speed. A
  played run (no trace) now gives each frame-tick V-int its console frame: the Z80's frame and
  its sound, and one more display period of the same picture (`plat_frame_repeat`). Two players
  play at the original's 30 logic frames a second with the music at its tempo. Traced runs keep
  the stepped runners' machine (no Z80 frame there), so the corpus is unchanged.

### Other shapes: 16:10, 19.5:9, 20:9 (2026-12-24, the user: the Steam Deck's and phones' shapes)

- **The option**: `widescreen=W:H` or `W:H-gameplay`, any shape from 16:10 to 20:9; `g_opt.ws_margin` is its px
  a side (16, 40, 80, 88; whole tiles). `auto` is the display's own shape, the picture only as before. At 4:3 and
  16:9 nothing changed: every frame, every frame in between (240 Hz) and every game row of 22 stages, 6,000 frames
  each, equal the build before.
- **Past 16:9 the hardware runs out** (`widescreen.cpp` "Wider than 16:9"). (1) A name table is 512 px round and the
  streamer keeps 92 px a side drawn; the render camera (R8) may move the 496-px view a whole margin. Columns not
  held come from the level's map, drawn into the line by the engine's plane hook (`gvdp_set_plane_hook`; it runs on
  the threads of the frames in between too). (2) Sprite x has 9 bits, the last at screen x 383, and the view ends at
  407: the renderer reads the whole word (`gvdp_set_signed_sprite_x`; players 3-4's sprites the same). Before both,
  at a 88-px margin: up to 48,314 sprites lost a stage, and needless bars at level ends on up to 10,803 frames.
- **How it is proved**: the game's rows equal 4:3's in every stage and shape (`tools/ws_warp.py --game-state`);
  `XMEN2_WS_FAR=all` draws every margin cell from the map, held ones too, and gives the same pictures in 21 of 22
  stages (CloneA5 rewrites tiles in the name table alone, the terrain check's known errors there);
  `XMEN2_WS_FAR=0`, the control, changes the picture in five. AvalonA3 (wide gameplay), SavageA4 and CloneA5 report terrain
  errors in every shape, as at 16:9.
- **Fixed distances in the game** that lay outside the 16:9 view but not outside a wider one move by the excess
  (`ACT_FAR_*`, `VIEW_FAR_*`, 0 up to 16:9): 035BE8, 09AF3E, 09B45E, 1117A0, 111E44, 112C9E, 112D9E, 121662, 1345A6,
  13518A, 141DE8, 142CD6, 183320. All still byte matches.
- **The HUD** stays at 16:9's place in a wider view, clear of a phone's camera hole and corners.
- **A background map narrower than the view** repeats past its end, as at 16:9 (Avalon, AvalonB2: 512 px).
- **The terrain and sprite checks are off in a played run** (`ws_checks`): nobody reads them there and they took the
  game thread's time after every picture. `XMEN2_WS_CHECKS=0/1` overrides; on and off give the same pictures and rows.
- Drawing (240 Hz, a busy machine): median 825 us at 16:9 (the build before: 823), 945-1,011 us at 20:9.
- **Online** (version 10): the host's page lists what its settings give every player, and each joiner sees the list
  for 8 s as the game starts (`options_shared`, `shared_notice`).

### E5: 16:9 (2026-10-21, first batch)

- **The view**: 400x224, 40 px beside each side of the 320 (square pixels as the host shows them;
  224 x 16 / 9 = 398). The renderer is the engine's VDP model with its margins
  (`gvdp_set_ws_extra(40)`) on a fixed 400-px canvas (`gvdp_set_ws_canvas`): 4:3 screens are
  centred with black bars. Unlimited sprites while the option is on (the native machine's status
  never shows the overflow flag, so it is the picture only). `platform/native/widescreen.cpp`.
- **Which screens** (R5, `game/widescreen_screens.toml`): levels wide, Cerebro screens 4:3. Drawn
  wide (`XMEN2_WS_ALLWIDE=1`), the Cerebro frame's machinery continues at the left but ends in a
  black strip at the right, and sprites placed off its left edge show. **The player select after
  a death runs under the stage's scene index** (`PlayerSelect_RunScene` restores `g_SceneIndex`
  before `Cerebro_Run`), so `Cerebro_Run` tells the platform (`plat_ws_cerebro`, native branch)
  and the screen is reported as `CerebroScreen PlayerSelect` (queued in xmen2disasm
  docs/QUESTIONS.md: the contract's screen id is the scene's name).
- **The game's width sites** (every `0x140` / `320` / `0x1C0` / `0x60` hardware x in game/c,
  classified; the macros are in `xmen2_mem.h`, each the original bound token for token in MPW and
  PC, so all 3,034 byte matches stay):
  - drawn, `VIEW_L`/`VIEW_R` (+-40): the on-screen culls of 017506, 01C282, 026AA0, 037BFE,
    039E94, 03A2F4, 04E3F6, 04E644, 05B65A, 05B98C, 05BD92, 077988, 081D08, 0ABF3A, 0BA8FA,
    0BEA74 (draw), 0BF680, 0BFE6C, 111BAA, 1182D4, 11BE72, 11E9CC, 1219FE, 1375DA, 13DBD8,
    13E14A, 13E6EE, 13EE20, 158AF8, 158C0E, 1CF432, 1E1604, 1F1A2E, and the sprite emitters'
    clipping (1FB592, 1FB8A2, 1FBB5E, 1FBCCE, 1FD520). `Spr_Draw` (1FB346) and `XPlayer_Draw`
    (1F1A2E) always clip in the wide view: Spr_Draw's "wholly on screen" test compares screen x
    with the camera position itself, and the player's pieces reach past its box test.
  - activation, `ACT_L`/`ACT_R` (R6): 0BF9EA, 11D2C6, 1340D0, and the eight horizontal spawn,
    despawn, activate and deactivate windows `Level_Load` (1F98A8) sets (every reader of them
    reads the globals: 15DB26, 15DBF2, 15DE1E, 15E18C, 106E14, 106EA8, 15A6FC, 01738E...).
  - camera: the clamps to `g_CamMinX`/`g_CamMaxX` (00FC12, 0AD674, 0FC78A, 10B7A0, 16136E,
    1F5788, 1F5F78, 1F60E4) become `CAM_LO`/`CAM_HI(g_CamMinX, g_CamMaxX)`: the limits less the
    margin, the middle when the range is under 80 px. The limit setters (`- 0x140`: 0820AE, 082176,
    09907A, 0FC8A4, 1F5F5A, 1F5788's `w - 0x28`) stay: they give the 4:3 camera's range.
  - left alone, behaviour that isn't the view: 06DB86 (a box around the object), 08827A and
    16136E/1F4334 (camera tracking with its wall margin), 0868F0 (boss logic on the players),
    0BEA74's shot removal at -128/448 and 112C9E/112D9E/142CD6 (removal 60 px or more past the
    screen, beyond the 40-px margin), 0E9B2E (a gate 320 px left of an object).
  - not widths: 006584 (a DMA length), 038BAC and 1FDAEC (loop counts), 0AD866 and 0B0484 (scroll
    factors), 0B62F2, 0B674E, 0B6824, 0B6916, 0B6B2A, 0B70B0, 0BA1B8, 0E9BCE, 0EA5FE (positions),
    133A40 (speeds).
  - `cc.py` substitutes the globals' names in the source text before MPW compiles it, so a header
    macro must not expand to a global (the first CAM_ macros did: "identifier not declared"): the
    globals are its arguments.
- **The streamer** (R7): with the wide view the streamer keeps the whole plane (64 columns, rows
  of 64 tiles) also for the levels that stream 44 (`g_MapStreamNarrow`, `g_BgNarrow`), and the
  drawn x from 40 px left of the camera to 184 - 40 behind it (Map_StreamColumns), so the 400 px
  stay drawn; `Map_RedrawBlock` redraws blocks across the whole plane. The initial fill
  (Level_LoadMaps) already starts 96 px left of the camera.
- **The HUD**: player 1's sprites at their x - 40, player 2's at x + 40 (Level_FrameLoop).
- **Bars** (R6): where the wide view would show past the camera's limits or the FG map's edges
  (Siberia's 320-px rooms, the arenas), black, the HUD's sprite rectangles kept on top
  (`ws_mask_line`, after each rendered row).
- **Wrapped sprites**: a sprite whose x word is outside 0-511 is off screen where the game put
  it, but the VDP's 9 bits put it 512 px away, which the wide view can show (in 4:3 it never
  could): ~60 functions write sprite entries directly, some without a cull (Spr_EmitFlicker...).
  For a wide frame those entries of the VRAM sprite table get y 0 while it renders, then their y
  back (`sprites_wrapped` counts them; `sprites_lost`, the contract's definition, counts x words
  in the wide view that the 9 bits can't hold, none at 400 px).
- **The terrain check** reads the block map, block definitions, tile attribute, stream position
  and scroll adjustments through the 68000's view, finds the cells each line shows (its
  horizontal scroll, the vertical scroll, the window plane excluded) and compares the name table
  with the map tile the streamer put there (both write paths: a row adds the tile base to pairs as
  longs, a column word by word). E5 checks the wide columns; `XMEN2_WS_CHECK_ALL=1` checks the
  whole view, and with `XMEN2_WS_MARGIN=0` (the 4:3 view) the TAS has 0 errors in 118M cells: the
  check agrees with the original everywhere.
- **What the corpus reaches in the native machine**: SiberiaB1, LogoAndDemo, the player select
  and the four attract-demo stages (BaniMazaA1, SentinelsB1, AvalonB2, SentinelsD1) only. The
  frame-synchronous machine (P5 R5: no lag frames) is not timed like the TAS was recorded, so the
  TAS's input stops fitting in the first stage (its sync rows differ from the D1 recomp's from sync
  1; P1 compares the native with stepped-gen, the same machine): at sync 3,000 the native TAS is
  still in Siberia where the recording is in the Sentinels stage, and it never leaves Siberia.
- **Results** (corpus, `widescreen=16:9`): 76/76 runs to their end, 0 terrain errors, 0 lost
  sprites, 0 misplaced HUD frames. `phase.py 6` E5 passes (2026-10-21, XMen2Recomp 79a85fa).
- **Every world** (a development test, beyond the corpus): `XMEN2_DEBUG_SCENE=n` starts a new
  game at scene n (Game_ResetPlayers, native branch); from each world's Cerebro briefing (scenes
  1, 8, 18, 24, 34, 38) a "walker" input (right held, B/C/A presses, a Start pair every 300
  frames) plays 30,000 frames with widescreen: SentinelsD1, AvalonB1, BaniMazaB2, SavageC1,
  SpaceB1 and CloneA1 (plus their briefings, player selects and the failure screen) all with 0
  terrain errors, 0 lost sprites, the HUD in place; the same with all three options on (15,000
  frames each). `uv run tools/ws_warp.py OUT [--frames N] [--options ...]` (headless,
  `XMEN2_SHOTS` every 1,500 frames; exit 1 on any terrain error, lost sprite or misplaced HUD).
  `--all` starts from the player select before every later stage too (22 stages; scene 7 for
  SentinelsB2): all wide, 0 lost sprites, the HUD in place; 0 terrain errors in 19 of them.
- **Known exceptions to the terrain check** (the definition's "tiles the game rewrites"): the
  same three stages fail it in the original 4:3 view too (`XMEN2_WS_MARGIN=0 XMEN2_WS_CHECK_ALL=1
  tools/ws_warp.py --all`), so their planes are not their map's to begin with:
  - **AvalonA3 Exodus**: plane B holds tiles the block map doesn't (the arena's own background
    drawing); 1.6M cells over 20k frames in 4:3.
  - **SavageA4 Chamber**: plane B shows rows below the BG map's last (tile row 56 of a shorter map).
  - **CloneA5 BroodBoss**: plane A's arena tiles differ from the map by small tile numbers (the
    boss's walls written at run time).
  Drawn wide they look right (screenshots checked: AvalonA3 with a bar where the arena ends,
  SavageA4 full width, CloneA5 the boss across the wide view); none is in the corpus.
  AvalonA2 Falling_Room is a 320-px shaft: barred on both sides, so nothing to check. 4:3 screens
  are not terrain-checked at all (no wide columns; their planes aren't a level's map).

### R8: the 16:9 view presentation only (2026-10-22)

The user's ruling (xmen2disasm P6-enhance.md R8): `widescreen=16:9` alone changes only the picture,
and is the default; `widescreen_gameplay=1` is R6's mode as above.
(2026-12-22: that mode is the value `widescreen=16:9-gameplay`, not an option of its own, since it never
meant anything without the 16:9 view. The old key still works wherever options are read, in either order,
and with `widescreen=auto` it is settled when the display is known: options.cpp `take_old_gameplay`,
`options_settle_old_gameplay`; `recordcheck.py settings` tries 9 combinations. NP_VERSION 9: the sealed
text changed. The notes below keep the old name.)
- **What the game sees** (`platform/native/widescreen.cpp`, `xmen2_options.h`): `plat_ws_act()`
  (ACT_L/ACT_R, and now CAM_LO/CAM_HI too) is the margin only with `widescreen_gameplay`, else 0,
  so activation windows and camera limits are the original's. `plat_ws_left()`/`plat_ws_right()`
  (VIEW_L/VIEW_R) are the drawn window's sides this frame; `plat_ws_view()` (WS) is how far the
  streamer keeps the planes drawn: the margin, or under R8 two (80 px: Map_StreamColumns keeps the
  drawn x 24 px wide, `184 - 2 * WS`, and the plane holds 512 of the 480 needed). `plat_ws_hud()`
  (new HUD_L/HUD_R in `Level_FrameLoop` and `players34.cpp`) is the view's margin.
- **The render camera**: the window starts at `clamp(camera - 40, L, R - 400)`; `[L, R)` = the
  camera's limits widened by 320 px, within the FG map. Applied to what the VDP renders, not to the
  game: `ws_frame_setup` shifts every horizontal scroll word (A and B, all 256 lines) and every
  sprite x of the VRAM table but the HUD's, `ws_frame_check` puts them back. present.cpp's
  in-between frames lerp the shifted words, so the shift interpolates with the camera. Players 3-4's
  sprites, drawn by the host, follow `ws_render_shift()` (their panels don't).
- **The HUD is written before the camera moves** (`Level_FrameLoop` draws it first, right after
  `Spr_BeginFrame`), so placing it by the frame's shift was one frame late: 170 of the TAS's
  51,179 gameplay frames had it misplaced. It keeps the view's margin and the render shift skips
  its sprites (by tile attribute, the same set `bars_now` keeps above the bars).
- **Siberia's FG map is 16x8 blocks, the 512-px plane, and scrolls apart from the camera**
  (`g_FgScrollX` 49-484 while `g_CameraX` runs 1,000-1,900; limits 0..8000). The bars compared the
  camera with the map's width, so R6's mode barred Siberia's right 40 px on every frame (the
  terrain check skips barred columns, so nothing counted it). The map's edges are now taken in
  its own x (`camera - g_FgScrollX` is where its x 0 is), and only for a map that isn't exactly the
  plane's width (that one wraps, as in 4:3). Both modes show Siberia full width now.
- **Sprite x under the shift**: the game's 16-bit x word, shifted, can come inside 0-511 from
  outside it (attract demos: 2,292 `sprites_lost` before), so the shift takes the signed word and
  hides only what is outside 0-511 after it; `sprites_lost` reads x the same way (the contract's
  definition, noted in the doc).
- **The game's state** (`--game-rows`, `main.cpp` `k_view_ram`): work RAM less the stack area and
  the ranges below, CRAM, VSRAM, VRAM less planes A, B and the sprite table. Each range was found
  by dumping the first differing sync point (`XMEN2_SYNC_DUMP`) of a presentation run against the
  4:3 run:
  - `$FFE21A-$FFE225`: `g_SprWritePtr`, `g_SprIndex`, `g_SprLast` (TAS sync 13: 13 vs 32 sprites).
  - `$FFE226-$FFE4AD`: `g_SpriteTable` and its stop slot 80 (walker CloneA1, sync 1045: the
    wide view filled the table to the stop).
  - `$FFC732`/`$FFC736`: `g_BgStreamX`/`g_FgStreamX`, the streamer's drawn x (80 px further left).
  - `$FFE98E-$FFE99B`: `g_BeamFlicker*` (idle sync 7735: `g_BeamFlickerSpr[3]`, the slot of
    Cyclops's beam splice).
  - `$FFC620-$FFC627`: `g_HoloFlicker*`, the hologram's splice of the same kind (walker,
    SentinelsA1, sync 295: `g_HoloFlickerLinks`).
  With those, the game's state equals the 4:3 run's at every sync point of all 76 corpus runs
  (TAS: 51,209), and differs from sync 1 with `widescreen_gameplay=1` (the control).
- **Screen tests that decide the game** (the "drawn" VIEW_ sites above, read again for what else
  their branch does; the walker runs found the first two): under R8 they take the game's bound,
  `ACT_L`/`ACT_R` (in R6's mode the same value as VIEW_, so nothing changes there):
  - `Gambit_UpdateCard` (1CF432): a card more than 50 px off screen is freed; the native branch
    frees by the game's bound before the drawn test (walker BaniMaza/Space, sync 457:
    `g_GambitCards[0].kind` -1 in 4:3, still flying wide).
  - `Boulder_StateBounce` (05B65A): the camera shake picked by "on screen".
  - `Boulder_StatePiecesFall` (05B98C): pieces on screen keep the boulder alive (and draw
    `Rand_Next`).
  - `CloneA2_FrameHook` (081D08): the quake starts when its point is on screen (it moves the camera).
  - `Boulder_Draw` (05BD92) and `XPlayer_Draw` (1F1A2E): their box test (40 px around the body)
    guards `Spr_Draw` / `Spr_UploadFrame18`, which upload the frame's tiles and set the instance's
    upload cache (`uploaded`, flags bit 5), and XPlayer's `sparkTimer`. With the drawn window a
    boulder in a margin left `uploaded` set where 4:3 didn't (walker BaniMaza, syncs 621-4185,
    down to stale bytes in the last level's object pool), so the whole test takes the game's
    bound; the 40 px still reach into the margins. Every other upload runs whatever the position
    (the emitters clip the pieces).
  The others only choose sprites (sprite-table writes, `Spr_*` emitters) or, as RetractFloor_Draw's
  `return`, stop emitting.
- **Map_StreamColumns past a narrow map** (15F1F8): SpaceA1's FG map is 480 px (15 blocks), under
  the plane; with the original camera range (up to 160) and the streamer's 80 px the right branch
  got a negative limit (`g_FgMapExtraW` = (60 - 64) * 8) and its `while (n-- != 0)` ran ~65,000
  columns: an access violation at its first frames. Native: `n` at least 0. R6's narrowed camera
  never reached it.
- **Results** (2026-10-22): the corpus, 76 runs in each mode: presentation's game state equals the
  4:3 run's at every sync point, 0 terrain errors, 0 lost sprites, 0 misplaced HUD frames, 0
  unneeded bars; gameplay mode the same counters. `tools/ws_warp.py --all --game-state` (every
  stage, 30,000 walker frames each): the game state equal in all 22, and the counters 0 but the
  three stages known to fail the terrain check in 4:3 too (AvalonA3, SavageA4, CloneA5), in both
  modes. Diagnosing: `--game-rows` with `XMEN2_GAME_DUMP=n,...` (+ `XMEN2_DUMP_DIR`) writes the
  state as compared at those sync points; `XMEN2_WS_CAM=n` prints the camera, its limits, the FG
  map and the shift every n frames.

### unlimited_sprites: no per-line sprite limits in the 4:3 picture (2026-12-25)

`unlimited_sprites=auto|0|1`, the picture only, each seat's own online. On by default (the user, the same day: "make
it default on"): `auto` is on in a played run and off with no window, as `full_rate_2p`, so the headless checks still
compare the original's picture. The VDP draws at most 20 sprites, or 320 px of them, on a line. The wide view and players 3-4
already lifted that; the 4:3 picture with one or two players kept it.

- **How.** `machine.cpp` `sprite_limits()`, before every render, sets the renderer's switch
  (`gvdp_set_unlimited_sprites`) from the option, the wide view and the number of players: the one place that sets
  it (widescreen.cpp and players.cpp did, each for itself). Link order, priority and x = 0 masking stay. The
  game's own stop at 80 sprites (`SPR_STOP`) is its memory, and stays.
- **The check.** `XMEN2_SPRITE_CHECK=1` (`sprite_check.cpp`) compares the sprite each pixel shows with a second
  reading of the sprite table that has no limit; it reads what was drawn, not the switch.
  `uv run tools/spritecheck.py OUT --against $XMEN2_REFS` plays the corpus with the option off and on.
- **One player, mostly: rare.** The corpus (76 runs, 407,950 frames): off, 1,240 rows on 79 frames lose sprites, 67 of
  the pictures change, in 3 runs (the attract mode 64 frames, fuzz-25200-s2 12, scenario-options-menu 3), none on
  the TAS. On, 0 rows, with the same 1,602 rows over the limits. All 2,042,653 sync rows are equal on and off, and
  only frames that lost sprites have another picture. x = 0 masks on 78 rows either way.
- **Two players: more.** The 22 stage inputs (`game/mp_inputs/scene*`, `players=2,full_rate_2p=1`, 66,929 frames): off,
  7,532 rows on 1,134 frames, in 7 stages; 790 of them in scene42 (41% of its frames), 216 in scene3, 98 in scene22.
  On, 0. The 22 digests are equal.
- **The game's own stop** left no piece out in any of these runs (`mp.sprites_dropped` 0).
- **Unchanged with it off:** every sync row and picture of the 76 runs equals the earlier runner's, and the three
  presentation references (144 Hz, 16:9, four players) are equal.
- **Online**: two seats, off at the host and on at the guest, `latency=200,jitter=50,loss=1`: 39 rollbacks each, the
  1,908 digest rows equal. It isn't in the host's sealed text, so `NP_VERSION` stays.
- **Looked at**: scene42's frame 1649 (the most pixels lost): the boss's foreleg is mostly missing with it off, whole
  with it on.
- **Not done**: gate.py (no game C changed) and a full phase run; nobody has played with it on. launcher_check 15/16:
  its pad self-test wants no real controller plugged in, and fails the same way on older builds while one is.

### E4: high frame rate (2026-10-21)

- **Timing** (R4: no added latency): `platform/native/present.cpp`. Runner frame k's picture R_k
  is rendered at sync point k-1 right after the V-int and shown at k x T (T = 16,688.9 us), as at
  60 Hz. With `high_fps` = H, n - 1 frames evenly between (k-1) x T and k x T (n = H x T
  rounded; "Even frames" below) are interpolated from R_(k-1) toward R_k right after R_k is rendered, before the logic of runner
  frame k: R_k's state is already there (its logic and its pads are those the 60 Hz build has at
  that moment), so the whole frames keep their times and the in-between ones only show earlier
  what R_k will show. A played run waits for each frame's time on the present clock
  (`host_present_at`); a frame more than 4 NTSC frames late moves the clock.
- **Even frames** (a player's report, 2026-10-30: "seemingly random slowdown" at 120 fps on
  Windows). Until then the in-between frames were the ticks of an absolute H Hz clock, with R_k at
  k x T on top: 120 presented 179.9 frames a second (`boot.input`'s present log: 7,202 over 40 s,
  1,167 gaps under 2 ms), and the 120.000 Hz ticks drift through the 59.92 Hz frames every 6.2 s.
  The renderer has no vsync, so a 120 Hz screen drops one in three, which one shifting with the
  drift: smooth, then seconds of stutter. A display model (the newest present at each refresh;
  refreshes whose content step is off by over 25%) gave 29% at 120 on 120 Hz, 24% at 144 on 144,
  14% at 240 on 240 and 0.1% on a 60 Hz screen. Now n = H x T rounded even parts of each span
  (two periods on a two-player step): 0.2% at 120 and 240; 144 presents at 119.8 Hz (17% on a
  144 Hz screen) and 165 at 179.8 (9%). Rates that aren't a multiple of 59.92 Hz can't be even
  with R_k at k x T (R4) and no vsync: that is the vsync follow-up. Nothing measured the spacing:
  E4 checks each whole frame's time and hash, the latency and the render time, `present.frames`
  is reported unchecked, and on a 60 Hz screen the bunching doesn't show.
- **An interpolated frame** is R_k's VDP state rendered with the horizontal scroll of every line
  (the camera, the parallax), the VSRAM and the matched sprites moved back toward R_(k-1), in a
  copy of the VDP since 2026-11-19 ("Frames in between on worker threads"; before, VRAM and VSRAM
  were put back after each) (presentation only: the corpus at 144 Hz has the reference's rows).
  A scroll step over 64 px or a sprite step over 48 px snaps. Not moved: the HUD's sprites, the
  palettes, the planes' tiles.
- **Matching sprites to their object**: the game announces each owner before it draws
  (`plat_spr_owner`, native branches): every draw-list node's object (DrawList_DrawAll), every
  timer (Timer_RunAll), and in Level_FrameLoop the scene's frame hook, the hits, the camera, the
  scroll and palette hooks and the draw hook; in PlayerSelect_Run its hooks, the portrait frames
  and the lives. The platform reads `g_SprIndex` at each mark; slots fill in order from 0, so
  each slot has its owner. The six sprite emitters (Spr_EmitPre/Stream, their Clip and Linked
  forms: 1FB592, 1FB75A, 1FB8A2, 1FBA0C, 1FBB5E, 1FBCCE) also announce the sprite instance whose
  pieces they write and its anchor (`plat_spr_anchor(spr, x, y)`, hardware coordinates; the linked
  raw-tile emitter gets x, y without the $80 and adds it). A sprite's step is its instance's anchor
  step, so a frame of animation that rearranges the pieces changes in place, as at 60 Hz; a shot
  that travels by animation frames at a fixed anchor (the Sentinels drones' laser) advances at
  60 Hz too. Pieces written by no emitter move with their owner, by the one step that lines up most
  of its pieces with R_(k-1)'s (the same size and tile word, else the same size; at least a third
  of them, of equal steps the shortest). A sprite written outside every owner (the pause screen's
  text) is matched with the same slot, tile and size in R_(k-1).
- **The playtest (2026-10-21) found the first matching wrong**: it paired each piece with the
  owner's piece of the same index and size, so when an animation frame changed, a piece slid from
  a different body part up to 48 px away: ghost limbs to the left and right of an idling Cyclops,
  and part of him gone in his charged blast (its dashes, which the game swaps between two places
  28 px apart every frame, also slid back and forth). Rigid steps per owner fixed the ghosts but
  left a whole-body animation change (the logo's tumbling figure) without a step: 91.8% on the TAS;
  the anchors give 99.3%. Repro: `XMEN2_DEBUG_SCENE=1`, Cyclops (Right at the select), idle, then A
  held 90 frames; `XMEN2_PRESENT_SHOTS=FROM-TO` + `XMEN2_DUMP_DIR` write the in-between frames.
- **Measured** on the TAS at 144 Hz: whole frames equal P7's (`--fb`) and at the 60 Hz times,
  99.3% of the non-HUD sprites on gameplay frames interpolated (96.2% with the first matching),
  render p99 0.76 ms in that trace (1.2 ms in phase.py's run, alongside other work). `--present-log` writes `present.csv`; `--flip N` inverts player 1's C in
  runner frames N to N+7. The `present` counters add `unmatched` (no owner, new piece, size,
  snap) and the fallback matches, for diagnosing.
- **The latency probes** don't see the flip on most of the native TAS (queued in xmen2disasm
  docs/QUESTIONS.md): the TAS doesn't play its recorded game in the frame-synchronous machine and
  keeps pausing (the pause screen is a gameplay frame by the definition); C does nothing there. Of
  the 10 probes, the 3 whose flip changes the picture show it one 144 Hz tick earlier than 60 Hz.
- **The probe search** (phase.py E4, since 2026-10-22: each window's first gameplay sync point whose
  flip changes the 60 Hz picture within 40 frames) used `--flip-scan` runs of 512 frames, each
  replaying the TAS from frame 0, and a window in a long pause needed them one after another
  (2026-10-24: 24 scans over ~13 min, 10 of them in series for one window). `--flip-scan-first`
  (2026-10-24) compares each flipped pass with the run's own unflipped rows as the run reaches them
  and stops flipping at the first gameplay N that shows; phase.py scans each window's whole rest in
  one run, all windows at once, and still picks the point from flip_scan.csv against the unflipped
  present log. Same 10 points (31, 6652, 10266, 16481, 21308, 25635, 30742, 40766, 40980, 46092),
  ~5 min (window 7, the pause: 4,951 flips in one run).
- **Keys** (R1, played runs): F9 turns `high_fps` off and back (144 if none was given), F10 asks
  for the 16:9 view on or off from the next screen (the camera, the streamer and what activates
  follow it, so it starts with a scene). The window opens 16:9 when widescreen is on at start.

### high_fps coverage: what the in-between frames left still (2026-11-18)

A player asked whether high_fps keeps CRT-like motion clarity at high rates. It does for whatever
the in-between frames move (each picture lit 1/H s while the eye tracks), so the question became
what they don't move. `XMEN2_PRESENT_AUDIT=FILE` (present.cpp) logs it per logic frame:
U rows (each sprite left where R_k has it, with its reason, owner and instance), A rows (an
instance whose pieces all line up with its R_(k-1) pieces by a step that isn't its anchor's: motion
by animation frames) and P rows (on-screen plane cells rewritten to hold what a cell 1-4 cells away
held: motion drawn into the nametable). `uv run tools/present_audit.py run OUT` plays the TAS and
the 12 scenario inputs with it at 144 Hz; `summary OUT/*/audit.csv` ranks the rows.

- **First audit**: 101,254 sprites left still on gameplay frames (TAS 0.42%, scenario-continue 5.5%).
  70% were players blinking while invulnerable after a respawn or continue: drawn every other frame,
  so their instance had no anchor in R_(k-1) ("new") and never moved between frames. Then a
  timer's particles (the ice shards Nightcrawler breaks, TAS 21153-21236, owner timer slot 1,
  $FFF12E) and the ninja's ring of seven fire orbs (scenario-char-beast 486-526, 32 px apart, up to
  14 px a frame): owners without anchors whose pieces each move their own way, so no one step got
  the third of the votes. A rows: 326, one-piece effects off by 1-6 px (BrainRocket's), left alone.
  P rows: none of them motion. Every hit was the level streamer writing the next row or column of
  32 px blocks at the screen's edge (41 cells = one row across; the "steps" of exactly 4 cells are
  repeating blocks); with the two edge cells left out, 3 single frames remain (the ice wall
  breaking at 21151). Nothing in the game moves by rewriting tiles.
- **Fixes** (present.cpp): (1) `s_seen`, each instance's anchor when last drawn, up to 9 frames
  back: an instance absent from R_(k-1) moves from there by step / g per frame (g frames since; a
  blink that slows to every 9th frame, scenario-continue 11893-11995, set the reach). (2) an owner
  whose vote fails, with as many on-screen pieces in both frames, each the size of the one in its
  place in slot order and within `PIECE_STEP` (16) px of it: each piece moves by its own step
  (`pieces_per_logic_frame` in the `present` counters). (3) Spr_EmitFlicker (15AE48, the stun
  effect over a BIONPC and Blast_Draw's zap) announces an anchor keyed by the object (its body's is
  the instance): the flicker shows other pieces each frame, so its owner's vote can't line them up.
  No corpus run was seen to exercise (3).
- **After**: 17,660 left still (TAS 3,872 -> 985 of 917,399, 0.11%; scenario-continue 39,224 ->
  3,830). The rest are cuts and arrivals: sprites written outside every owner at scene changes,
  Nightcrawler's teleport (a snap, rightly), objects that appear. Whole frames are unchanged (a
  clip of both builds: every whole frame equal, only in-between pictures differ).
- **Not moved, by design**: animation frames, palettes and the HUD change at 60 Hz (a pose
  changing in place is not motion the eye tracks); steps over 64 px of scroll or 48 px of sprite
  snap. CRT-like clarity without in-between frames (black frame insertion, a rolling-scan CRT
  simulation) would be a presentation option needing `pacing=display`'s refresh timing.

### Frames in between on worker threads, the BATCHED renderer (2026-11-19)

A player asked whether high_fps runs at 1000 Hz at the game's speed. The game's speed never
changes (R4), but every in-between picture was a full VDP render on the game's thread, each made
right before its time: on the TAS at 1000 Hz (17 a logic frame) a render took 634 us median, 1,149
p99 (the 1.4.0 runner), against 1 ms between pictures, so the slow ones ran late. The logic is
~0.15 ms a frame; the render is the whole cost.

- **BATCHED** (native.cmake `XMEN2_NATIVE_VDP`, default BATCHED; SCALAR the control): the engine's
  tile-row plane spans, eight-pixel sprite rows and table-driven compositor, an exact optimization
  (the engine's renderer differential; docs/ENGINE_VDP_BATCHING.md there). 447 us median, 794 p99.
  Only XMen2Native: the recomp runners keep the engine's default, so every `--fb` comparison of the
  port with their references checks BATCHED's pixels.
- **Workers** (present.cpp "the frames in between, rendered on worker threads"): each frame in
  between is a job rendering a copy of the VDP with the frame's moves (and, three or more players,
  a copy of the region's sprite tables, which players.cpp's host sprites read through a
  thread-local pointer) into its own picture (`machine_render_copy`); the live machine is never
  written, so all of a span's frames render at once, and the game's thread waits for each only at
  its time. The engine's sprite line buffers became thread-local for this (engine fork
  `vdp-thread-scratch`). `XMEN2_PRESENT_THREADS=N` (default the cores less two, at most 8; 0 = each
  on the game's thread at its turn, the control).
- **Measured** (3,000 TAS frames at 1000 Hz, headless): 34.6 s (old) -> 24.5 s (BATCHED, no workers)
  -> 6.1 s (8 workers). Pictures: every present-log row (whole frames and the frames in between,
  their hashes) equal to the old runner's on the TAS at 240 Hz (17,994 in between), 16:9 at 240,
  four players in scene 1 at 240 (8,994) and the TAS at 1000 Hz (39,968), and with no workers.
  Negative control: the workers drawing the live sprite tables instead of their copies changes
  1,794 of the four-player case's rows.
- Not measured: a played run's present lateness at 1000 Hz (the desktop was locked, which skews
  presents: CLAUDE.local.md). `XMEN2_PRESENT_TRACE` + `tools/presenttrace.py` is the check.
- **Found on the way: the sprites never moved vertically between frames** in any release. The
  engine's sprite attribute cache (pinned 2026-10-24, three days after E4) gives the renderer each
  sprite's y, size and link from the VDP's internal copy; present.cpp wrote the moved y into VRAM
  only, so a sprite slid sideways and jumped to R_k's height at the first frame in between. The
  frame's moved entries now go to the cache too (`gvdp_sat_byte`, as a port write does). Of the
  TAS's 17,994 frames in between at 240 Hz, 5,215 change (5,182 gameplay); no whole frame does.
  Repro: the TAS, sync 286 at 240 Hz (`XMEN2_PRESENT_SHOTS=286-286`): the player's jump. E4's
  "sprites interpolated" counted planned moves, not pixels, so it passed; the playtests at 120-144 Hz
  didn't notice. The coverage audit above counts plans too.

### How the vertical-motion bug was missed, and what else was (2026-11-19)

**Why nothing caught it.** Every check of a presentation-only picture checks intent, not pixels:
E4's "sprites interpolated" counts planned moves, its "on time" and "frames even" the planned
times in the present log (a headless run presents nothing), E5's counters come from the game's RAM
table and VRAM. The one pixel check, `--fb`, compares whole frames with the recomp runners, which
is why the whole frames stayed right while the pixels only the port makes (the frames in between,
the 16:9 margins, players 3-4) had no reference. The engine's sprite attribute cache (pinned
2026-10-24 for the exact-mode work) changed where the renderer reads a sprite's y; the pin bump's
gate passed because nothing it compares had changed.

**The same mistake elsewhere** (platform code editing the sprite table in VRAM only):
- widescreen.cpp `shift_vram`: wrapped entries get y 0 to hide them in the wide view; since the
  cache that hid nothing. None in the corpus (`sprites_wrapped` 0 in the TAS and every scenario,
  whole frames equal with the fix), so the ghosts it guards against weren't seen.
- machine.cpp's VRAM copy and fill DMA skipped the cache (the engine's own mirror it). The game
  doesn't copy or fill into the table in the corpus (whole frames equal with the fix).
- players.cpp's chain end at slot 80: dead since the cache, harmless (the engine ends the chain at
  a link of 80 or more by itself).
All three now write both. **The check that would have caught all of them**: `sat_check`
(machine.cpp) compares the table's y, size and link in VRAM with the renderer's copy at every
render, whole and in between; `enhance.sat_cache_mismatch` in the counters. 0 in the TAS and the 12
scenarios at 240 Hz, the TAS in 16:9 and four players in scene 1; 27,596 on the TAS with the
in-between fix taken out (the negative control).

**Checked and clean** (a throwaway diagnostic, the TAS and 12 scenarios at 240 Hz, ~700,000 frames
in between): no frame in between has a line over the 20-sprite or 320-pixel limit that neither
whole frame around it has (moved sprites never make sprites vanish between frames); no moved sprite
lands on 9-bit x 0 (a mask sprite) and none of the game's moves one; the hardware's masking is in
effect in no whole frame. The 16:9 view's x-0 sprites are x words of $200 (64 px past the right
edge, which the 9 bits wrap): the camera shift puts them in the right margin, as meant. The
renderer's other 2026-10-24 changes (the reference's sprite rules: the pixel limit, masking, the
collision border) can't change a frame in between or the 16:9 view in a way the earlier checks miss:
the limits are off in 16:9 and with three or more players, the border is collision state only.

**The gate since** (the user's approval, 2026-11-19; xmen2disasm tools/phase.py "pictures only the
port makes"): E4, E5 and M4 want every run's `sat_checks` over 0 and `sat_cache_mismatch` 0 (the
counts are each process's; xmen2check adds a split run's segments up), and three runs' pictures
equal to `docs/presentation_ref.json`: `tas-144hz` (the TAS's present log at 144 Hz, every frame in
between with its hash, 102,416 rows), `tas-16x9` (the TAS's whole frames in 16:9, `--fb`) and
`scene1-4p` (scene 1 with four players, `--fb`), digests per 1,000 rows, so a failure names the
first sync that differs. E4's negative control: the TAS's first 6,000 frames at 144 Hz with
`--sat-selftest` (the runner leaves the frames in between's moved sprites out of the renderer's
copy: the 2026-10-24 bug) must show mismatches and pictures unlike the reference's. A change is
accepted with `phase.py accept-presentation --reason` (CLAUDE.md). Windows only.
**Still checked by nothing but people**: a played run's present timing (`XMEN2_PRESENT_TRACE` by
hand; a headless run presents nothing) and `pacing=display`.

### Present trace: what the display showed (2026-10-30, the vsync work's first step)

- **The trace.** `XMEN2_PRESENT_TRACE=FILE` (played runs, host_sdl.cpp): a row per picture shown, its
  content time on the present clock, when it was due, the performance counter before and after
  SDL_RenderPresent, and on Windows DWM's last V-blank and refresh period
  (`DwmGetCompositionTimingInfo`). `uv run tools/presenttrace.py FILE` takes each picture as shown
  from the first refresh after its present returned (a later one before that refresh replaces it:
  dropped) and counts **judder**: pictures kept on screen for over half a refresh more or less than
  the game time they cover (60 on a 240 Hz display, 4 refreshes each, is smooth; 180 on 240 is not).
  `--display-hz H` puts the same present times against an H Hz display's refreshes (an estimate).
  `XMEN2_FULLSCREEN=1` starts fullscreen (as F11). The renderer has no vsync (direct3d11, no
  `SDL_RENDERER_PRESENTVSYNC`): pictures go out on the timer (`host_present`, `host_present_at`),
  and a present in fullscreen can tear, which the trace can't see.
- **This machine** (SDL and DWM: 240 Hz; the driver's WMI entry says 170), scene 1 with its stage
  input, 1,500 frames after a 2 s start-up, judder:

  | high_fps | windowed | fullscreen |
  |---|---|---|
  | 0 (60 a second) | 27.8% | 19.7% |
  | 120 | 4.9% | 0.8% |
  | 170 (179.7 a second, n = 3) | 33.9% | 33.5% |
  | 240 (`auto` here) | 1.1% | 0.14% |

  At a rate that divides the display's, what is left is the beat between the NTSC clock and the
  display (239.67 a second against 240.004 refreshes: a slip every ~3 s, a few pictures doubled and
  dropped around it). A rate that doesn't divide it can't be even on a timer (170 on 240).
- **high_fps=0 presents when the logic is done.** `host_present` draws, then waits for the next tick,
  so each picture goes out 1-7 ms after its tick (the frame's logic and render: 1,379 of 1,445 over
  1 ms, at most 6.7 ms), and on a 240 Hz display it lands 3, 4 or 5 refreshes after the one before
  (`host_present_at`, high_fps's, waits first: 0 late over 1 ms at 120, 170 and 240). With
  `--display-hz`: 60 Hz 1.4% (a burst at each 12.5 s slip of 59.92 against 60), 59.94 Hz 0.2%,
  144 Hz 42.8% (most of it 60 on 144 itself). So the default on a 60 Hz display is close to even;
  a fast display with high_fps off is where it shows.
- **Open (the user's call):** presenting on the display's refresh instead of the timer (vsync), with
  the pictures interpolated to each refresh's time, gives every rate even frames (144, 165, 170) and
  removes the beat, with up to one refresh of added latency; it changes R4's "every whole logic
  frame appears when the 60 Hz build shows it". With high_fps off it means either the logic at the
  display's 60.00 Hz (the sound's rate control follows; 0.13% fast) or the 59.92 Hz clock with a
  doubled refresh every 12.5 s, as now.

### pacing=display: the first build (2026-10-31; not yet measured on a live display)

The user (2026-10-30): "I agree this should be an option". `pacing` = `timer` (the default until the
user rules, today's pacing) | `display` | `auto` (= `display`); presentation only, each seat's own.

- **What `display` does (way A: real vsync).** `SDL_RenderSetVSync(1)`; the refresh grid is DWM's
  `qpcVBlank` / `qpcRefreshPeriod` (the trace's) on Windows, else the last vsync'd present's return
  and the display's rate. A whole frame goes to the refresh nearest its time on the present clock
  (`host_present_refresh`: drawn half a refresh before it, so the blocking present lands there; a
  refresh after the last picture's at the earliest). With high_fps the frames between R_(k-1) and
  R_k are the refreshes between them (not the two nearest t0 and t1), every m-th when the display is
  faster than high_fps (m = its rate over high_fps rounded up), each interpolated to its own moment.
  The logic keeps its 59.92 Hz clock (the present clock). Not built: the logic following a 60.00 Hz
  display with high_fps off; way B (no vsync, aimed at DWM's grid).
- **A locked session holds vsync'd presents back.** The first runs (the user away, the session
  locked: LogonUI running, 219 minutes idle) took 260 ms a present (p50) with vsync, windowed and
  fullscreen, with or without the waits and with vsync set at the renderer's creation instead: the
  game, paced by its presents, ran at 4 frames a second, and a 1,500-frame run passed 10 minutes.
  Since then a present held over two NTSC frames turns vsync off and the timer paces for 5 s
  (`s_vsync_off_until`), then vsync is tried again; one line on stderr. Locked, 600 frames: 59.0
  presents a second (high_fps 0) and 118.4 (120), the hold's present 67-139 ms each 5 s.
- **Timer pacing measured in the same locked session** (scene1.input, 1,500 frames, windowed, DWM
  240.021 Hz): judder high_fps 0 12.8%, 120 5.9%, 240 2.2%, 170 34.4%; dropped 0 / 0 / 123 / 25
  (2026-10-30, unlocked: 27.8%, 4.9%, 1.1%, 33.9%). Whether DWM's grid means anything on a locked
  desktop isn't known, so these are not a baseline.
- **Not measured:** `display` on a live display (every setup of the task: windowed and fullscreen
  at 240 Hz, high_fps 0/120/240/170, then FreeSync off at 144/165 and 60, FreeSync on), its present
  times (queueing: rising block times), the latency; the R4/E4 amendment's draft waits for them.

### Cheat options (2026-10-21, the user's request; not phase-6 criteria)
- `lives`: `0` (the original: 9 each at a new game, Game_ResetPlayers), `1`-`99` (the start count;
  the select screen shows two digits), `inf` (never spent). The game has no continues: a player
  spends a life at each select of a character (PlayerSelect_* 067FCA/068078/068126, the join
  006242/0062E4) and Game_SceneLoop (005CC6) spends one for a player out of a stage with a
  character, else the game is over. Native-only macros in xmen2_mem.h: `START_LIVES` at the two
  starts, `LOSE_LIFE(g_P1Lives)` at the 12 decrements (MPW/PC: `9`, `--(v)`; 3034/3034 matches
  kept). The game's own cheat code (15C42A) still sets 99.
- `magneto=1`: PlayerSelect_Run uses Tbl_PlayerSelectSlots7 (seven portraits) from the start;
  the original from the Bani Maza briefing (`g_ScnCerebroBaniMaza <= g_SceneIndex`). Checked: the
  select shows Magneto, LIVES 9 with `inf` and 2 with `lives=3` (8 originally), and Magneto plays
  Sentinels. A death with `inf` was not played through.
- `start_char` (`beast` .. `magneto`, g_P1CharIndex's order): player 1's character when
  Player1_StartLife (006242) would pick one at random: at power-on and at each new game the game
  starts in SiberiaB1 with no player 1 (the power-on demo, 1200 frames, until Start), and
  SiberiaB1_InstallHooks seeds Rand_Next from the V counter + g_AttractDemoNum before it. A native
  `case 6` gives Magneto, whom the original never picks there; without `magneto=1` the selects
  before Bani Maza still have six portraits (a player who was Magneto gets another at random).
- **The V counter in played runs** (machine.cpp `vcounter_now`): the native machine returned 0 (no
  beam without time), so the seed was only g_AttractDemoNum and the power-on character the same
  every time. Played runs now read the line the beam would be on from the wall clock (traced runs
  keep 0, so every trace is unchanged): four played starts gave Cyclops, Wolverine, Wolverine,
  Nightcrawler. It is the only V-counter read in the game.
- `start_stage` (2026-11-17, GitHub issue #2 "Level Select"): the development `--scene N` /
  `XMEN2_DEBUG_SCENE` start made an option by name. Game_ResetPlayers' native branch asks
  `plat_first_scene` (options.cpp; was `plat_debug_first_scene`): `--scene`, then the variable,
  then the option, then SiberiaB1. The names map to tools/ws_warp.py's starts: a world's Cerebro
  briefing (it runs the player select) or the select registered before a later stage
  (k_start_stages, Scene_RegisterAll's order; SentinelsB2 7, whose select Game_ResetPlayers puts
  first). Game_ResetPlayers runs at power-on (Game_SceneLoop) and at each new game (LogoAndDemo's
  Start, Credits, Failure), so power-on goes straight there instead of Siberia's demo. A game
  option, so sealed into netplay sessions with the others; capture headers carry it in `# options`.
  Checked (headless walker, 3,000 frames, widescreen=16:9 for the screen counters): each of the 22
  values gives game rows equal to `XMEN2_DEBUG_SCENE=n` and reaches its stage
  (`CerebroScreen PlayerSelect` then e.g. `AvalonA4 Throne_Room`); `start_stage=0` equals no
  option; two netplay seats with the host's `avalon_a4`: both sealed it, digests identical.

### Gameplay tweaks (2026-10-22, the user's balance prototype; not phase-6 criteria)
- `magneto_flight=1`: hovering (air A, Tbl_MagnetoAnim) with Left/Right held, Magneto_AirSteer
  (1CDB32) runs Magneto_HoverDamp(0, 1) (the bob and the facing, no x stop) and then
  XPlayer_SteerFacing with his walking speed and acceleration (walkMaxVx 706 = 2.76 px/frame,
  walkAccel 80: 9 frames to full speed; the opposite direction zeroes vx at once, as air
  steering does). Let go, the original damping brakes him (-vx/8 a frame, stop under $40). The
  hover stays unlimited, vertical stays the bob, and air shots still damp him (StateAirShot /
  StateAirShotEnd, untouched). Native-only branch: 1CDB32 still byte-matches.
- Checked (start_char=magneto, Siberia, headless): option off, x stays put while Right is held in
  the hover (the original); on, 2.76 px/frame right and left with the same bob (y equal frame for
  frame); an air shot fired at full speed slows him to 0.44 px/frame over its 15 frames, then he
  accelerates again; the bolt flies. Gate passes (TAS 6000 sync points equal, verify 0 mismatches).
  The user played it ("magneto fly feels good"); landing, walls and the two-player tether while
  flying were not tested on purpose.
- `select_idles=1` (the user, 2026-10-27, from mock-ups; any number of players). What the original
  does: every character's pick on the player select (PlayerSelect_PlayPickAnim) is one of its
  standing ground attacks from its CharRecord with that record's attackSound (Beast, Gambit,
  Nightcrawler, Psylocke combo1; Cyclops, Wolverine combo2), except Magneto's, which is his idle
  (the crackling energy pose, frames 5-19) with no sound (no record there); a standing portrait
  only ever loops its standing animation (CharRecord.walkAnim). Standing in a stage,
  XPlayer_StateStand draws Rand_Next (0-$FFF) whenever an animation ends: above the record's
  idleChance the idle plays, else the standing loop again. Magneto and Cyclops $3E8 (75.6% a draw;
  Magneto idles 90% of the time, Cyclops 23%: his standing animation is 16.5 s), Beast,
  Nightcrawler, Psylocke, Wolverine $DAC (14.5%; only Nightcrawler's idle differs from his stance:
  20% of the time), Gambit $1B58, above anything the draw returns: his idle (frames 12-21, 3.7 s)
  never plays while standing. It does play as his look-up (Up held a while: XPlayer_StateStand,
  XPlayer_StartLookUp): his record's idleAnim (+$44) and lookUpAnim (+$48) are the same script,
  $1CEC6E (2026-10-31; so are Beast's, Wolverine's and Psylocke's, whose idles play standing too).
  With the option: (1) Magneto's pick is his standing level shot (Tbl_MagnetoAnim5, then the flux
  bomb's explosion sound $7C where the globe would leave, then Tbl_MagnetoAnim6; no globe; the
  portrait's steps -1/-2 carry it through PortraitActor_StateIdle; his frames are in his third bank,
  67-79 tiles, within the portrait's 100). (2) Each portrait draws as XPlayer_StateStand does
  (P34_SelectIdle). (3) Gambit's idle is drawn at GAMBIT_IDLE_CHANCE $ED5 (298 in 4096, 7.3%: half
  the others' 595, the user's choice; 22% of the time, one every 16.5 s on average) on the select
  and in the stages, for whatever stands with his record. Considered and dropped: the upward shot,
  the other Magneto sounds ($78 the globe, $7F his record's unused attack sound, $7A the bomb
  charge, which loops until stopped, $83 the clone's blast), and a fixed energy/standing pattern.
  Checked: Gambit standing 60 s in Siberia: four idles (1290-1470 and on), none with the option off
  and the two runs equal until the first; the select (scene 1, four players): Magneto's shot with
  the explosion (the only sfx difference, 1.05 s), every distinct idle seen (Gambit's shoulder
  rest, Cyclops', Nightcrawler's, Magneto's energy pose); M2's state probe (300:60, --fb) over that
  select with the option: rows and frames equal, 9 save points equal after the restore.
- **Native window across monitors** (e443f28): moving the game to another monitor froze and garbled
  the picture while the game and music ran on (SDL 2.28's default Direct3D 9 renderer loses its
  device). The renderer is now direct3d11 on Windows, rebuilt on SDL_RENDER_DEVICE_RESET or 30
  failed draws in a row. Checked only that it opens and draws on direct3d11: the monitor change
  itself has not been re-tried. If it freezes again, stderr's `[native] renderer:` line says which
  renderer it had.

### Magneto's last phase with widescreen_gameplay (2026-11-07)

- **The bug** (the user's playtest, `widescreen_gameplay=1`): in AvalonA4 (Throne_Room, scene 17)
  Magneto reached his last phase, then hovered in his box and never attacked again.
  MagnetoBoss_StateWaitCamera (0377D6) waits for `g_CameraX >= $750` and only then holds camera
  zone 5 (AvalonA4_SetCameraZone, bit $20 of `g_SceneVar3B02`) and goes to the final fight
  (MagnetoBoss_FinalSetup / _StateFinalFight). The stage's camera limit is `g_CamMaxX` = $760,
  so the threshold is 16 px inside it. With the gameplay margin the camera stops at
  `CAM_HI(g_CamMinX, g_CamMaxX)` = $760 - 40 = $738 at 16:9, and the test never passed.
- **Measured** (the user's recording, now `game/test_inputs/magneto_final.input`: 6,389 frames
  from scene 16, Wolverine, RAM dumped every 30 syncs): with the option on, the boss's state is
  StateWaitCamera from sync ~3150 to the end; `g_CameraX` peaks at $738 and the zone mask stays 0.
  The same input with the option off: the camera reaches $750 at sync 3330, the mask gets $20,
  and the boss goes to StateFinalFight. The earlier zones (StateZone0 $1A4, StateZone2Approach
  $39F, StateZone4Approach $600) are all well inside the narrowed range: zones 1, 2 and 4 were
  held at the same syncs in both runs.
- **The fix** (NATIVE-only branch; MPW and PC still byte-match): the threshold and the zone's x
  are $750 or `CAM_HI(g_CamMinX, g_CamMaxX)`, whichever is less. With the option off `CAM_HI` is
  the limit itself ($760), so it is $750 as on the cartridge. The pan target is clamped too, so
  the camera locks where it is. That isn't needed to finish the pan: Cam_PanStep moves the
  camera's own x, which nothing clamps (zone 0 pans to x 0 while the clamped camera sits at 40,
  and it completes).
- **Checked** (`tools/magneto_check.py OUT --ref-exe OLD`): option on, the fixed build holds zone
  5 at sync 3270 (camera $738) and the beam later catches Magneto (the next stage, scene 18, at
  sync ~3900); the build without the fix never does (the control: the test catches the bug).
  Option off, both builds reach zone 5 at sync 3330 and their `--game-rows` are identical. At 4:3
  (`--options widescreen=0,...`: no margin) both builds reach it at 3330 with the option on or off,
  and their game rows are identical in both cases (6,390 rows). `NP_VERSION` 6: the game differs with the option on.
- **Other fixed camera thresholds** (the C swept for `g_CameraX` compared against constants, and
  every Cam_PanTo caller): only MagnetoBoss_StateWaitCamera's $750 can lie above CAM_HI; the
  other three MagnetoBoss thresholds ($1A4, $39F, $600) are far inside it. BigAcolyte_ActWaitPlayers,
  BigBio_StateWaitPlayers, BroodClaw_StateDropClone and Hologram_LockArena wait for the players'
  positions, then pan to a fixed x and lock: no stall, whatever the target. Players 3-4: the
  camera keeps the group in view (Cam_TrackBoth with P34_Extents), and the fix compares against
  the same clamped limit, so the margin doesn't add a stall there. A player hanging back still
  holds the camera, as player 2 does on the cartridge. Not run with a four-pad input.

### Shader presets (2026-11-24)

`shader_preset=PATH` (a player's Reddit request, 2026-11-22: "support for RetroArch's .slangp shader
presets ... for dithering treatment"): the played picture through a RetroArch preset, with
[librashader](https://github.com/SnowflakePowered/librashader) v0.12.0, on Windows (Direct3D 11,
v1.5.0) and Linux (OpenGL, after it). Presentation only, each
seat's own online (not sealed, not in the digest, no `NP_VERSION` change), default empty = the plain
picture. Players bring their own presets (libretro's slang-shaders have mixed licences): none
bundled. F8 turns it off and on (a reserved key now, as F9-F11).

- **Where the game dithers** (the first step: every 120th frame of the 22 stage inputs, scanned for 4x4
  areas of a two-colour checkerboard or vertical stripes; the TAS never leaves Siberia, where only
  snow speckle matches single pixels): Savage Land A2/A3 (scenes 28, 30: the whole background a
  checkerboard), Savage Land A4 (32: checker areas and striped pipes), Avalon (8: the pillars' vertical
  stripes), Bani Maza A2 (22: some). Siberia, Sentinels and the Cerebro screens hardly at all.
- **No preset picks in what players read** (the user's ruling, 2026-11-24): the README, the package
  README and the launcher say the feature exists, that it is off by default and where presets come
  from; which presets suit the game is the user's call to sign off, and v1.5.0's text that named some
  was taken out. The findings below are the engineering record, not advice.
- **Stock presets on those frames** (librashader-cli 0.12.1, D3D11, 4x output):
  `dithering/sgenpt-mix` (Genesis pseudo-transparency) and `gdapt` blend checkerboards and stripes;
  `mdapt` and `checkerboard-dedither` only checkerboards; the NTSC/composite presets
  (`ntsc-320px-composite`, `crt-guest-advanced-ntsc`) blend both with the rainbow bands composite gives
  a fine checkerboard; `crt-royale` blends nothing at 4x (its mask wants 4K); `ntsc-md-rainbows`
  desaturates the whole picture. The mock-up sheets were shown to the user before the build.
- **How it draws** (platform/native/shader.cpp): SDL 2.28 gives out its D3D11 device but neither its
  textures nor its back buffer. The frame goes into an input texture of ours on SDL's device (w x h,
  made again when the view changes: 320 or 400 wide); the output is the back buffer's render target
  view, which SDL binds when it draws (a black fill over the cleared window, flushed, then
  `OMGetRenderTargets`); the chain runs in a device context state of its own
  (`ID3D11DeviceContext1::SwapDeviceContextState`), so SDL's cached pipeline state (input layout,
  shaders, blend, samplers) is as it left it. SDL's device is single-threaded, so the state object
  needs `D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED` (without it the create fails). The
  hotkey messages are a second, blended texture drawn over the shaded picture, so they stay sharp.
  `libra_preset_free` in 0.12 panics on a preset the chain already took (null): freed only when still set.
- **Failures**: no librashader.dll, a preset that doesn't load or compile, no D3D11.1: one stderr line
  and the plain picture (checked with a preset naming a missing .slang: the back buffer equal to the
  plain run's pixel for pixel). Three failed frames in a row turn it off for the run. Device loss
  (`s_rebuild`) remakes the chain with the renderer (not exercised: no way to force a reset here).
- **Checked** (played windows, `--no-launcher --input-script game/mp_inputs/scene30.input --scene 30
  --session 1 --quit-after 2500`, `XMEN2_BACKBUFFER_SHOT` = the window as presented after the chain):
  sgenpt-mix, crt-guest-advanced-ntsc (multi-pass, feedback) and crt-royale each differ from the plain
  run at the same pictures and look right (the checkerboard blended, sprites and HUD sharp); the
  message over the shaded picture (`XMEN2_OSD_TEST`); `widescreen=16:9` (400-wide input);
  `high_fps=240` (the chain per presented picture: 17,958 of them in 2,500 runner frames).
- **Cost** (GPU timestamps around the chain, `[native] shader:` at exit; a current desktop GPU, a
  960x672 window): sgenpt-mix p50 9 us, crt-royale 98 us, crt-guest-advanced-ntsc 161 us (also at
  240 Hz: 161 us, about 4% of a 4.2 ms refresh). Not measured: fullscreen at 4K, a slower GPU.
- **high_fps**: presets that keep earlier frames (feedback, history: the CRT ones' afterglow, motion
  blur, interlacing) get every presented picture, the frames in between included, and the frame count
  counts pictures, not game frames. A preset that alternates by frame count (interlacing, some NTSC
  phases) therefore alternates at the display's rate, not 60 Hz.
- **Linux** (2026-11-24, after v1.5.0): librashader's OpenGL runtime on SDL's "opengl" renderer
  (make_renderer asks for it when a preset is set; otherwise SDL's own choice, as before), a context of
  3.3 or later (checked; older: one line, the plain picture). The GL runtime draws into a texture, not
  the window, so the chain's output is a texture of ours the size of the picture's place, blitted into
  the default framebuffer (turned over: GL counts rows from the bottom). SDL's GL renderer caches the
  state it set, so `GlState` reads and puts back what the chain can change: program, VAO, the array
  buffer (SDL's vertex arrays are client memory, so it must be 0 again), texture and sampler bindings
  on SDL's units 0-2 (a sampler left bound would override its nearest filter), framebuffers, viewport,
  scissor, blend, colour mask, clear colour, unpack row length. librashader publishes no Linux library:
  `tools/librashader_linux.py` builds the C API from the v0.12.0 tag's source (commit 87e8a97b checked,
  `--locked`, upstream's own build script and profile, default features) with cargo in WSL, once per
  version, into `~/.cache/xmen2/librashader-0.12.0/` (12.7 MB; needs glibc 2.38 and GLIBCXX 3.4.29, no newer
  than the game's own 2.43 and 3.4.30). `native-build` runs it before CMake; native.cmake copies the .so
  beside XMen2Native and sets its RUNPATH to `$ORIGIN`, so the loader's `dlopen("librashader.so")`
  finds it there. The Linux zip carries it and its licence.
- **Checked on Linux** (WSLg, Mesa's OpenGL 4.5 over Direct3D 12; the same scene-30 runs as Windows,
  `XMEN2_BACKBUFFER_SHOT`): `nearest.slangp` (one pass, no change) equals the plain window pixel for
  pixel, the 16:9 view too, so orientation and placement are right; sgenpt-mix and
  crt-guest-advanced-ntsc (multi-pass, feedback) equal the Windows D3D11 pictures within 5 levels a
  channel (rounding); the hotkey message over the shaded picture equals Windows' within 3; a broken
  preset and a missing librashader.so each give the plain picture pixel for pixel and one line;
  `high_fps=120` put 13,570 pictures through the chain. The plain Linux and Windows windows are equal.
  Cost there is not a Linux figure: WSLg's GL runs on a translation layer (sgenpt-mix p50 3.1 ms,
  crt-guest-advanced-ntsc 62 ms, too slow for `high_fps` there). Not checked: a real Linux GPU driver
  (Mesa radeonsi/iris, NVIDIA's), Wayland, the Steam Deck, a played session by eye.
  Headless runs open no window, so traces, digests and `docs/presentation_ref.json` never meet it.
  `host_screenshot`/`XMEN2_SHOTS` stay the raw frame; `XMEN2_BACKBUFFER_SHOT=N,...` reads the window.
- **Packaging**: native.cmake fetches the release zip by SHA-256 into `build/_deps` once and copies
  `librashader.dll` beside the runner; the Windows package carries it and
  `LICENSES/librashader-LICENSE-MPL-2.0.md`, NOTICE.md names the source. The vendored headers
  (`platform/native/external/librashader`, MIT) are 0.12.0's. The zip grows to 7.8 MB.
- **P8's ROM scan and the DLL**: the scan found 357 bytes of librashader.dll in the ROM, a single
  $08 byte then 356 zeros (the window starting at the $08 was not "a run of one byte value"). The
  user amended P8 (2026-11-24, xmen2disasm P5-port.md): a window that is one byte value but for at
  most 8 bytes counts as a run (`romscan.py` RUN_SLACK). `romscan.py --selftest` is its negative
  control: a planted mixed ROM window is still found, the ROM's own near-run is not, and the edge
  is at 8 vs 9 other bytes, together or spread out.

### Scaling (2026-11-25)

A player's report (Reddit, 2026-11-24): the 16:9 view at 1080p looked "stretched vertically", and a shader
preset seemed to fix it. Their screenshot and video (an image-compare tool zoomed on two screenshots)
measured square pixels on both sides: 4.800 x 4.801 screen pixels per game pixel in the screenshot,
6.932 x 6.929 (plain) and 6.932 x 6.937 (shaded) in the video. What they saw is nearest-neighbour at a
non-whole scale: at 1920x1080 the 16:9 view is 4.8x, so 320 of the 400 columns get 5 screen pixels and
80 get 4 (179 and 45 of the 224 rows), and the bands move with the scroll; 4:3 at 1080p is the same
(4.82x). A preset's sampling hides it. The user saw mock-ups of the three ways (scratch frames of v1.6.0,
1920x1080) and ruled: offer all three with a key to switch, "for now make C the default".

- **`scaling`** (options.cpp; presentation only, each seat's own online, not in the seal): `sharp_bilinear`
  (the default), `integer`, `nearest` (before this option, the only way). host_sdl.cpp `draw()`: the fitted
  scale s = min(window / picture); `integer` uses floor(s) (when at least 1), centred, black around it;
  `sharp_bilinear` between whole multiples draws the frame nearest to k = floor(s) times into a target
  texture (`s_pre`, remade when the size changes, freed with the renderer) and that, linear, into the
  fitted rectangle: each game pixel is k screen pixels plus at most one blended one (at 1080p 16:9, 1.2 of
  4.8 columns mixed: a third 92/8, a third 75/25, a third about 58/42). At a whole multiple (the 3x window)
  and with no render targets it is drawn as nearest, so all three are the same there.
- **With a shader preset** the preset samples the frame itself: `integer` still sets the rectangle it
  draws into (whole-number size, even scanlines in CRT presets), and the other two give it the fitted one.
- **F4** goes to the next of the three and says so ("SCALING: EVEN PIXELS", "WHOLE NUMBER", "SHARP"); it is
  a reserved key now (controls.cpp: Esc and F4-F11). The launcher's Picture group has it.
- **Checked** (played windows, `XMEN2_WINDOW_SIZE=W,H` sets the window, `XMEN2_BACKBUFFER_SHOT`; scene 8,
  16:9 and 4:3): the game frame read back from each window and each mode's model drawn from it (PIL) vs
  the window: `integer` exact at 1200x672, 1440x810, 1280x800 and 4:3 1440x810; `sharp_bilinear` within 2
  levels (GPU vs PIL rounding); `nearest` (unchanged) off at only 11-366 pixels where the GPU picks the
  other texel at a boundary; at 3x the three windows identical; the borders black. `XMEN2_KEY_TEST=N:F4,...`
  (a key press through the event queue at the Nth picture) cycles sharp_bilinear, integer, nearest,
  sharp_bilinear, each shot fitting its own model, the message on the picture. With `nearest.slangp`:
  `integer` equals the plain integer window, the other two the plain nearest window. Linux (WSLg,
  OpenGL renderer): the same six windows equal the Windows ones (the shots at 3x differed only where two
  runs caught the select's PRESS START blink apart). Online: two seats, `integer` and `nearest`, 4,433
  frames on a lossy link, equal digests. launcher_check 15/15, the pad selftest, `options --json`.
  Not checked: a played session by eye, fullscreen at 1080p on a real 1080p display, the Steam Deck.

### Options switched mid-run (2026-12-26)

- **Why.** E4 and E5 give `high_fps` and `widescreen` on the command line, on from power-on. A player gets them from F9,
  F10 or `auto`, and nothing compared those pictures: an option whose setup ran only at power-on would have passed
  every check (F10 was pressed only online, digests compared; F9 never).
- **The check**: `uv run tools/lateoptioncheck.py OUT` (~3 min on a shared machine), 6 cases. After each switch every
  picture, the ones in between included, is that of a run that had the option all along: F10 to 16:9, 20:9 off and on
  again, F9 to 144 Hz, off and on again, F9 and F10 in one run, and a played run (dummy video, `XMEN2_DISPLAY_TEST`) whose
  `auto` picks both. The game's rows are equal throughout. An input script takes `F9` lines as it takes `F10`.
- **Controls** (`XMEN2_LATE_FAULT=1`: the wide view's setup in `ws_frame_setup`, and the sprites' marks in present.cpp,
  follow the option's value at power-on): 1,138 of 1,143 wide pictures differ after F10, and the pictures in between of
  213 of 2,401 frames after F9. Each case also counts the frames that tell on from off (300 at least).
- **It passes: no fault in what a player switches on**, but for one blemish. `g_SceneIdx` changes as the old screen
  starts to fade out, so F10's change lands there and not on the new screen: for the 28 frames of the fade the old level is
  shown in the new width with its HUD placed for the old one (20:9 to 4:3: the health bar is off the left edge). The
  check leaves the fade out and says how many of its pictures differed. Not fixed: with `16:9-gameplay` the change is
  part of the game, so moving it changes what recordings with an `F10` line replay.
- **Not covered**: the wide game (`16:9-gameplay`) switched on late has no reference, as it plays differently from its
  first screen; the TAS's first new screen is at 9,218, so the cases play scenario-options-menu (1,203 and 3,058).

### Two builds' pictures (2026-12-26)

- **Why.** `docs/presentation_ref.json` says that a run's pictures changed and from which thousand rows. Once a change is
  meant, `accept-presentation` takes the whole new reference: a second difference in the same run, one nobody meant,
  would go in with it, and nothing compared two builds' pictures frame by frame.
- **The tool**: `uv run tools/picturediff.py OUT --old <the previous release's zip>`. The old program and this checkout's play
  the TAS and the 23 stage inputs (four players), in 16:9 and in 4:3, `high_fps` off, and every frame's picture is hashed.
  It lists the frames that differ by run and screen, the box of the changed pixels and four dumps for each (old | new |
  what changed), the dumps' hashes checked against the ones compared. Its last line goes in the `--reason`.
- **Control**: `--control SCENE` (`XMEN2_PICTURE_FAULT`: 16 pixels of the wide margin off by one in each colour on that
  screen, each such frame logged by the program): the frames that differ must be exactly the logged ones. Scene 2 over
  the stage inputs in 16:9: exactly its 3,000 of 70,430 frames (3 min); with a program that plants nothing the control fails.
- **Measured**: v1.11.0 against bf1c512 (and the control's code): 0 of 243,278 frames differ. v1.7.0 against it on
  scene 1: 2,238 of 4,433 in each view, all on SentinelsD1 (among them players 3-4's place in the draw order, meant, 2026-12-22).
  A program
  against itself: 0 of 26,756. The two halves (TAS, stages) took 7 and 11 min side by side on a busy, memory-short machine, 7 jobs each.
- **Not covered**: `high_fps`'s pictures in between (`tas-144hz`), 16:9-gameplay and other shapes unless given
  (`--modes`), the played window (scaling, shaders). The TAS here stays on scene 0 (SiberiaB1).

## Phase 7: online play and four players

Criteria, rulings (R1-R10) and the measurement contract: xmen2disasm `docs/phases/P7-multiplayer.md`
(approved 2026-10-21). Checked by `uv run tools/phase.py 7` there.

### M2: the game on a fiber, savestates (2026-10-21)

- **The host owns the loop** (`platform/native/machine.cpp`). The game runs on a fiber of its own
  (the engine's `runner/fiber_compat.c`: minicoro in assembly mode, a fixed 1 MB stack under a 64 KB
  guard, the Windows TIB stack fields switched; `/CETCOMPAT:NO` on MSVC, `-fcf-protection=none
  -fstack-clash-protection` on GCC). `plat_sync_point` yields to the host; the host does the row, the
  end of the runner frame (present, benchmark), the next frame's pads and Z80 frame (`machine_tick`),
  then resumes the game, which takes the V-int and renders. A session machine's frame-tick V-int
  (`plat_wait_vint`) yields too, so the host shows the repeated display period. No trace changed:
  TAS 51,209 rows and framebuffers, `scenario-options-menu` 6,070, `scenario-two-player` 4,914, equal
  to the runner before the change.
- **Fiber stack**: the deepest the game went (painted stack) is 7-8 KB (TAS 8,328 bytes, options menu
  7,160): the game's C has no deep recursion; 1 MB is ample.
- **Sections** (`platform/native/state.cpp`, registered by each module): `fiber` (its context and live
  stack, `fiber_snapshot_save`), `arena` (work RAM in native storage, the store tags, the stack
  region's mark, the bridge's d0), `machine` (`g_machine`: VDP memories and registers, the bus with
  Z80 RAM and pads, the Z80; host pointers zeroed in the saved bytes, kept on load), `platform` (the
  machine's statics: VDP port latches and DMA, the Z80's clock and bus lines, the YM2612 timers and
  the chips' register shadows, I/O and pads' protocol state, the interrupt state, the frame numbers,
  the sound frame; widescreen's Cerebro flag, the 16:9 option and an F10 request), `sound` (ymfm,
  the PSG and the event queue, `*_rb_save`: only in the session machine, where they run). Derived
  state is rebuilt after a load (the ARGB palette from CRAM, widescreen's screen cache). The
  options are configuration, not state (constant within a run except F10, whose request is in
  `platform`). About 225 KB a snapshot (TAS: 225,454 bytes; 225,643 with the sound).
- **Counters** (the trace's measurements: sync rows, two-player frames, frame-tick waits, the `ws`
  counters) are not state: a snapshot carries them besides the sections, outside its hash, and a
  restore puts them back, so a probe's first pass (or a rollback's replay) is counted once.
- **The probe** (`--state-probe P:L`, main.cpp `plat_at_sync`): every P-th sync point with L more in
  the run: save, L ticks (pass 1: no row, no frame end, no presentation), restore, save again (the
  SHA-1 of both in `probe_snap.csv`), L ticks again (pass 2: the run goes on). Both passes' rows with
  the picture's hash in `probe.csv`. Results: `scenario-options-menu` 20 save points and
  `scenario-two-player` 16, both passes equal and the resaved snapshot equal at every one, and the
  live `sync.csv` equal to the run without the probe; TAS in the session machine with 16:9 (played
  by runner frame, 57,465 frames): 191 save points, all exact.
- **Negative control** (`--state-skip NAME`, same TAS run): every section is caught. `fiber`: 75
  resaved snapshots differ, 2 save points with different passes (sync 20,101: RAM); `arena`: all 191
  (every CRC and the picture); `machine`: all 191 snapshots, 112 passes (VRAM, the picture);
  `platform`: the frame numbers stay at pass 1's end, so the run ends 11,460 frames early;
  `sound`: all 191 snapshots (it never changes the game: 0 passes differ).
- **The session machine** (`--session SEED`; played runs take a seed from the clock): each
  frame-tick V-int gets its Z80 frame and sound, the sound chips run (headless too: the mixer drains
  each frame, nothing is heard), and the V counter is a pure function of the seed and the runner
  frame (`vcounter_now`, a splitmix of both). Before, a played run read the line from the wall
  clock. Traced runs without `--session` are the stepped runners' machine as before (V counter 0).
- **The canonical digest** (`--digest`, `machine_digest`): the 68000 view of work RAM (all 64 KB),
  VRAM, CRAM and VSRAM masked as the rows take them, Z80 RAM, and a fixed field list written at fixed
  widths, little-endian (VDP registers, address and code, the port latches and DMA; Z80 registers
  with the flags packed, its cycle count's low 32 bits (MSVC's `unsigned long` is 4 bytes, GCC's 8),
  the Z80 clock and bus lines; the YM2612 timers and register shadows (512 bytes), the PSG's; I/O and
  pads; SR and the runner frame; widescreen's three). Not in it: host pointers, padding, the sprite
  flags the renderer sets. A word-wise FNV-1a-style 64-bit hash.
- Input scripts take up to four pad columns (`PADS p1 p2 p3 p4`); pads 3 and 4 are `g_pad34`.
- `--scene N` (as `XMEN2_DEBUG_SCENE=N`): a new game starts at scene N.
- `phase.py 7` (snapshot at c29d681): **M2 passes**: 76/76 corpus runs restore exactly (rows, frames,
  snapshots), the negative control catches 5/5 sections.

### M3: two players online (2026-10-22)

- **The glue** (`platform/native/netplay.cpp`): `recomp-net` (session, LAN / LAN hub, the rollback
  episode driver) and `rbengine` (the snapshot ring) linked into XMen2Native (native.cmake adds both
  subdirectories; ICE's libjuice comes from recomp-net's pinned FetchContent, on Windows and in
  WSL). XMen2Native's own `RNetRbHost`: snapshots are state.cpp's (a blob per tick in the ring,
  depth 64, every tick), a tick is `machine_tick`, INLINE replays (see the costs below), digests are the canonical digest folded to 32 bits (partitions: RAM, VDP, the
  rest), pads 12-bit active high. Tick t = runner frame t+1; the snapshot keyed t = the state at sync
  point t (key 0: right after power-on, the fiber made but not run: `machine_start`, and runner frame
  1 now begins in the first tick rather than in `machine_power_on`; frame 1's Z80 frame skips the
  pads' timeout refresh as before, when the 6-button type was set after it: no trace changed).
- **Rows of the final timeline**: a seat keeps each sync point's row and digest, overwritten when a
  replay runs it again, and writes them at the end (`main_np_write_rows`). Replays are quiet (no
  present, no frame end, the chips run but nothing is queued to the device).
- **The input delay** is the session's (`rnet_session_committed_delay`), which the session changes
  at run time (DELAY_SYNC): a seat samples its script at tick t + D + 1 (the session plays a sample
  taken at sim tick t at t + D; ticks 0..D-1 are neutral). First runs sampled at the configured D and
  desynced at sync 2,951 on `mid` (both seats equal, both off the offline run): the scheduler had
  raised the session's D. D starts at 5 (the driver's rollback floor: it raises any lower D to 5)
  and the scheduler's auto-delay is off (`RBE_RB_AUTO_DELAY=0` unless set): on `mid` it ratcheted D
  to 9 (150 ms of input lag) and no prediction was ever corrected. With D fixed, a link slower than
  83 ms is predicted and rolled back.
- **Pacing and late frames** (headless harness seats; a played seat is paced by its window): live
  frames on the NTSC clock, a stall over 4 periods moves the clock; a frame is late when it comes
  more than one period after the one before (two periods between them: a visible hitch). The first
  version counted lateness against an absolute schedule and slept with Windows' default 15.6 ms timer:
  the host seat carried 11-16 s of the scheduler's time-sync debt over the session (paid as short
  admission stalls), and every 1 ms wait became a hitch (986 late of 8,346 on `mid`).
  `timeBeginPeriod(1)` and the absolute clock: 10 and 2.
- **R10, the seal**: before tick 0 the host sends its configuration as a pre-match state transfer
  (`RNET_STATE_OP_SRAM`, the engine's SRAM barrier): the game options but high_fps, the session seed
  and the start scene (`xmen2-native-netplay-1;full_rate_2p=...;seed=1;scene=-1`); a guest adopts it
  (options.cpp `options_adopt_game`; an option or value it lacks refuses the match) and the driver's
  mod-set handshake then checks every seat runs that text (a different one refuses), and it is the
  identity's content fingerprint. F10 is refused in a session; F9 stays local.
- **The end** (the harness): a seat runs until it is 60 ticks past the input's end with every
  remote seat's input tip 30 past it and no correction open, then asks for the coordinated stop
  (`rnet_rb_driver_request_quiesce`: the match drains), writes its rows through the input's end and
  leaves. (Ending on the digest watermark left a seat 10 ticks short: the peer leaves first.)
- **`xmen2check.py netplay`** (the contract): N private runner copies (or the WSL build for
  `--linux-seats`), UDP ports picked free, seat 0 hosting (`--options`, `--session`, `--scene` only
  on its command line: the guests get them from the seal), `RNET_SIM_*` per seat (the seed + seat),
  each seat's `seat.json` (effective options, replays, the longest, late frames, frames, episodes).
  A Windows/WSL pair: WSL's address and its gateway (NAT mode); the 2-seat host dials its guest too,
  so its first packet opens the firewall's path back.
- **Results** (`scenario-options-menu`, 8,346 runner frames by runner frame, session 1; against the
  offline `trace --session 1 --digest`): `clean` 0 desyncs, host rows equal, 0 replays; `mid` 0
  desyncs, rows equal, late 10/2; `bad` 0 desyncs, rows equal, 6 replays (1 tick each); sealed (the
  host's `full_rate_2p=1,widescreen=16:9,lives=inf`, seat 1's own `high_fps=144,widescreen=0`): 0
  desyncs, seat 1 ran `widescreen=16:9` with `high_fps=144`; **Windows (MSVC) host against a Linux
  (WSL, GCC 15) seat under `mid`: 0 desyncs, host rows equal**: the canonical digest is the same on
  both compilers.
- **Costs** (`bad`, with `phase.py` loading the machine): a snapshot save (state.cpp's copy, its blob,
  the ring's store) 114 us; a replayed tick 2.9 ms with the frame rendered, 1.5 ms (max 2.4) without:
  a replay renders nothing (`machine_set_render(0)` between resim_begin and resim_end; the renderer
  changes nothing the game reads, the status never shows sprite flags), the probe's first pass still
  renders (it compares pictures). Under `bad` the corrections were 14-15 one-tick replays; late frames
  13-14% there (no criterion: R7's `mid` is the bound).

### M5's transports (2026-10-22)

- **ICE** (R8: libjuice, the default public STUN server `stun.l.google.com`, no lobby): the two seats
  exchange their signals through files (`--ice-signal-dir`: seat i appends `sig<i>.txt`, "type flag
  text" a line, as the engine's `ice_manual_signaling` example; an SDP's lines travel as `\n`). The
  peer's LOCAL_SDP / LOCAL_CANDIDATE are pushed as REMOTE_SDP / REMOTE_CANDIDATE (the agent takes only
  those: the first try pushed them unchanged and seat 1 never answered). On loopback ICE picked a host
  candidate (an IPv6 address of this machine). `scenario-options-menu` under `clean`: 0 desyncs, the
  offline rows.
- **The LAN hub**, four seats (seat 0 relays, `rnet_session_start_lan_hub`), `scenario-options-menu`
  under `mid` (pads 3-4 unused until `players`): 0 desyncs on all four seats, the host's rows, late
  45/8/1/2 of 8,346.

### M4: four players (2026-10-22, first batches)

- **`players`** (options.cpp: 2, 3, 4; default 2; sealed online, R10). With 2 no four-player code runs
  (every branch is `g_opt.players > 2`).
- **R5, the region** (xmen2_mem.h `xm_region`, 64 KB at the addresses $00FExxxx the game never forms):
  big-endian storage (the `mem<T>` path the ROM image takes, writable), so byte-wise code reads it as
  the 68000 would; `xm::host`/`addr`/`in_game_memory` know it, a DMA reads it (machine.cpp). Layout in
  `game/include/xmen2_players34.h`: players 3-4's objects ($F0 bytes), their `PlayerX` (player 2's
  per-player globals, field for field), the select slots, their sprite tables, the owner tags. In the
  snapshot (section `players34`, the 8 KB used) and the digest with three or more players.
- **Players 3-4 run the game's own player code as player 2** (`game/runtime/players34.cpp`): their
  objects have pad 1 and aren't `g_Player1`, so every `self == &g_Player1 ? <1's> : <2's>` choice
  takes player 2's side, and while their code runs (`P34_Enter`/`P34_Leave` around their timer
  (Timer_RunAll), their draw (DrawList_DrawAll), a hit by or on them (Collide_ObjVsList), their Init
  and Activate) player 2's globals hold theirs: the pads, the character, the meter, the VRAM area,
  carried health and lives, the start record, the splash, the sprite table's index, write pointer and
  last. Swapped both ways, nested Enters of the same player only count. That spares the 107 files
  that read `!self->pad ? g_Pad1X : g_Pad2X` and every `g_P2VramTile`/`HasMeter` choice.
  Objects made while their code runs (shots, cards: Obj_FindFreeSlot) are tagged theirs and run and
  draw in their context too.
- **Lifecycle**: pads 3-4 read with 1-2 in the V-int in the game's format (6-button: plat_pad34) and
  edged in Pad_Update; Game_ResetPlayers, Cerebro_Run (character from class, health back),
  Game_SceneLoop (health carried, a life spent or out; one of them standing counts), the player
  select (their slots and cursors: Start to join (a life), Left/Right among free characters, Start to
  confirm; the unique-character rule over four (FREE_CHAR); the end when every player with a
  character confirmed; its screen: "The player select with three or more players" below),
  Players_PlaceAtStart (60 and 90 px right of player
  1), Pause_Check (their Start joins in SiberiaB1's opening, else pauses: a dead player waits for the
  next select everywhere else, as players 1-2 do), the development switch's start at a stage with no
  select before it (SentinelsB2, after SentinelsA1): Game_ResetPlayers runs the select first and resumes
  the stage, as after a death (names: neither the stage nor the scene before it a "CerebroScreen"), the
  object table (two slots past the pool's: no level loop sees them; Obj_FindFreeSlot's
  kept one-past-the-end read would have taken player 3's object: stopped at the pool with players 3-4),
  XPlayer_Init's index, Level_FrameLoop's count (all four, clamped to the original's 0-2: R9) and Start.
- **The group** (R7): the camera's two-player track takes the extents of everyone in play
  (Cam_TrackBoth), its one-player target falls back to a player 3-4 (Cam_FollowPlayer), Cam_Init counts
  them; the tether holds each player within $11A px of the farthest other in x and $E0 of the lowest /
  highest in y (XPlayer_TetherToPartner), PushingTetherEdge / DeathDone (the scene ends when nobody else
  is in play) / StateRejoin (at another player in play); enemies' Player_Nearest / NearestLive (71
  callers) take the nearest of the four. Enemies hurt them through the generic hit lists (no change:
  XPlayer_Activate lists any player). The enemy files that tested players 1-2 by name take players
  3-4 too since 2026-10-25 (R11 (c) below).
  The stage cameras with their own tracking do the same: XClone_CamArenaUpdate (the clone arenas) and
  SavageA4_CamUpdate take the group's extents (P34_Extents), SpaceA1_CamUpdate stays active while a
  player 3-4 is (and its lift's crash takes their health too), CloneA5_CamUpdate pushes them with
  Brood's arena scroll (P34_ScrollPush). CloneA2's teleporter (Teleporter_StateWait/Teleport/Hold/
  Arrive) sends and holds all of them; the loops over the players go through GROUP_N / GROUP_P
  (xmen2_players34.h: the original's `i < 2` loop and its `i == 0 ? (p = &g_Player1) : (p =
  &g_Player2)` token for token in MPW/PC, players 1-4 natively).
- **R6, video** (platform/native/players.cpp): in a player 3-4 context `g_SpriteTable` is that
  player's own 82-entry table in the region (a macro switch in xmen2_players34.h; with g_SprIndex,
  g_SprWritePtr, g_SprLast swapped), so their sprites never take players 1-2's 80, and nothing is
  dropped for them; the game's own sprite code fills it (Spr_InitLinks/BeginFrame/EndFrame run in
  their context each frame). A DMA (VDP_QueueDma: copied at once) or VRAM port write in their context
  into player 2's character area or HUD area ($FA00-$FCFF) goes to their own tiles (`s_chr`, `s_hud`:
  snapshot section `p34video`). The VDP model's host-sprite hook draws their tables after the hardware
  sprites (so behind them), each tile from their own tiles or VRAM, palette and priority as the SAT's;
  their HUD pieces (tiles $7D0-$7E7) go in front of everything drawn before them instead, as the
  game's HUD is in front of the main table's sprites (it is written first). Before 2026-10-27 they
  went behind like the rest: player 1 walking past covered player 3's strips. Check: the scene-1
  four-player run, runner frames 1460-2290 every 5th, players 3-4's portrait boxes against their
  usual picture: 0 frames covered (one fade-in frame differs); the control (HUD behind) 49 and 45.
- **R6a, the HUD** (amended by the user 2026-10-27; it was numbered X discs, "3"/"4" drawn into
  players 1-2's art from the game's font): with three or more players every player's panel is its
  character's select-screen portrait (Tbl_CerebroVdp frames 0-6: raw tiles, a 3x4-tile piece whose top
  24x28 are the card, palette line 1 like the HUD) with a 1 px black outline, no digit, and the HUD is
  in the players' order, 1-2-3-4 from the left: players 1-2 as player 1's panel (strips left of it),
  players 3-4 as player 2's (strips right of it), at the four places the original's two and R6a's two
  were (P34_HudP2, P34_HudSprites; player 2's strips mirrored, the strip art being symmetric). The
  portraits reach players 1-2's panels at render time only (players_frame_setup puts them in the
  panel tiles while a 4x4 panel sprite is in the table, players_frame_restore puts the X discs back),
  so VRAM and the digest have the game's own; players 3-4's are made in their own HUD tiles when
  their character changes (plat_p34_hud; the characters come from P34_HudSprites, plat_hud_char,
  in `p34video`). Health and meter strips as HUD_UpdateHealthBars draws them (Art_HUDTiles2/3), every
  frame. Player 2's panel showing "PRESS START" tiles in SiberiaB1 with a player 3-4 present (backlog)
  is hidden by its portrait; the tiles are still wrong in VRAM.
  Decided against by the user 2026-10-27 (the portraits alone are enough; the black outline kept):
  each portrait's outline in its player's select-screen colour (green, red, light blue, yellow) with
  the player's digit on the corner of its side, as the select's cursor boxes. Mocked up at 1 px (the
  outline's place) and 2 px (the select boxes' bright/dim pair, the panel's full 28x32), and as the
  black outline with only the coloured digit; at 1 px it identifies the players at a glance, player
  2's dark red is the weakest on dark cards and floors. Building it: the HUD is
  palette line 1, which has the red, the yellow and a near light blue but no green, so the border and
  digit colours would be host-side at render time (as players 1-2's portraits are), not CRAM.
- **The player select with three or more players** (the user, 2026-10-27; before, players 3-4 had a
  cursor in players 1-2's box colours and no portrait, their text two rows above players 1-2's):
  four fixed columns, players 1-4 from the left as the HUD (with three players the fourth is empty).
  Every player's portrait is a SCALINGACTOR as players 1-2's were, flying out of and into the portrait
  frames: players 3-4's slots (P34_SelectStart) take their tiles in players 1 and 2's character areas
  (unused on a Cerebro screen; a portrait needs PlayerSelect_AllocCharBuffers' tiles, 100 =
  g_PlayerTiles for this ROM, checked), so they are ordinary main-table sprites; the Cerebro screen
  gets two more objects per player 3-4 for their cursors and portraits (Cerebro_Run's
  CEREBRO_OBJECTS: the pool was 6 with 4 in use). The portraits stand in their columns
  (P34_SelectHomeX, x $44/$82/$BF/$FD), players 3-4 facing left (SELECT_FACES_LEFT), 8 px higher
  (SELECT_HOME_Y) for two text rows: "PRESS"/"START" ($15/$16) or "READY" ($15; "SELECTED" is 8
  cells and four of them need 32 of the window's 30), columns 6/14/21/29 (P34_SelectText). Lives in
  the frame's two boxes, "L n" (n up to 99) for players 1-2 left, 3-4 right, each in its half
  (P34_SelectLives). Players 2-4's cursor boxes are built at VRAM $F800 (BOX_TILE $7C0: past the line
  scroll table at $F400, which looks empty but isn't free) from the ROM's two (Tbl_CerebroVdp frames
  7-8): player 2's "2" moved left, 3 and 4 with "3"/"4" (Art_RegionFont) on the right, each player's
  digit on its side of the screen. Colours: players 1-2 as the original (line 3, whose colours 8-11
  glow: Cerebro_AnimatePalettes); players 3-4 in line 2 (black and unused on a Cerebro screen) in
  light blue and yellow, the same font banks and box art, line 2's 8-11 following line 3's glow each
  frame (P34_SelectFrame). The flight keeps the original's one-at-a-time rule (every slot's busy
  blocks every cursor: the scaler's buffers are one set), but a Start pressed while a slot is busy
  waits until none is (P34_TakeStart, g_P34StartWait) instead of being dropped: with four players a
  portrait is flying much of the time. Check: a Start of player 4's only during player 2's flight
  joins player 4 once it lands; with the original's drop (control) player 4 stays out.
- **R6, the raised stop**: with three or more players the main sprite table moves to the region
  (P34_SPR_MAIN, 160 entries) and the game's stop is SPR_STOP = 160 (xmen2_mem.h; 80 in players 3-4's
  own tables and with one or two players, the original); every emitter compares against it and counts
  what it leaves out (plat_spr_dropped: `sprites_dropped`). The VDP gets the main table's first 80 as
  the hardware's (links past 79 cut to 0 around each render: players_frame_setup / restore) and the host
  draws entries 80 and on with players 3-4's tables.
- **R9, the second sound machine** (platform/native/sound2.cpp): its own Z80 with the GEMS driver
  (copied from the ROM as Z80_LoadDriver does), YM2612 timers as machine.cpp's, and its own YM2612 and
  PSG (the engine's chip wrappers compiled a second time under snd2_ names: snd2_chips.cpp,
  snd2_psg.c). It hears the first machine's commands at the ring: machine.cpp hands every Z80 RAM byte
  the game writes to snd2_ring_write, which parses the bytes the write index ($36) moves past ($FF, the
  command, its arguments). It takes Snd_Init's addresses, play / stop of the songs with dispatchers
  ($27, $25, $48, and $5E/$5F, which start $64), stop all, pause, resume and the variables, with $B/$C
  = players 3's and 4's voices (P34_MusicVoice) and $A = 2; no sound effects. Every track slot whose song
  isn't a part song is muted (+6 bit 1) whenever the driver writes the slot, so only the parts sound.
  It runs while a player 3 or 4 is in the game (their character set; g_P34InPlay once the region is
  set up), started then with the driver, the init, the variables and the song playing (late, if the
  song began before), stopped when none is. On the first machine $A counts players 3-4 too, at most 2
  (Music_SetPlayerParams: P34_MusicCount). Key-ons (YM $28 with operators; a PSG channel's volume from
  silent) are counted by the song of the track owning the voice (the pools at $1772 / $179D / $17B3:
  +3 the track). Measured on the stage inputs (players 4): $27 685 part key-ons, $25 1,457, $48 911,
  $64 643 (CloneA1) and 138 (CloneA2), 0 base key-ons on all; with pads 3-4 emptied `frames` is 0 on
  every input. The host adds its samples to the first machine's (snd2_mix, saturating). Snapshot
  section `snd2` (the machine as one struct, its queued chip writes, the chips), and with three or more
  players in the canonical digest (snd2_digest_fields).
- **The mp counters** read the game's state as the 68000 sees it (objects' flags and positions, the
  camera, the sprite table, players 3-4's tables in the region); `drawn` from the draw list's owner
  marks (players 1-2) or a non-HUD entry in their table (3-4); `hud_missing` only while the HUD is on
  (g_HudOn); `XMEN2_MP_LOG=1` logs scene / level-loop / in-play changes by frame.
- **Stage inputs** (`tools/mp_inputs.py`, game/mp_inputs/): a probe presses each pad's Start in turn
  (boot.input: pads 3-4 before 2, as SiberiaB1's opening ends when player 2 joins) and reads the log;
  the input keeps the presses up to the select's end, then plays (three patterns, each with the pads
  on their own phases or all four in step; the one meeting M4's shares kept, else the one whose
  worst-off player does best). A dead player stays out until the stage ends, so where enemies kill
  players early the full 3,000 frames of play can't keep everyone in: there the longest of 2,000 / 1,400
  / 900 frames that does (avalonA3, banimazaA2, savageA4, space, spaceA1: 1,400-2,000; cloneA2: 900).
  A candidate is judged by both runs M4 makes of it, players 4 and players 3 (the enemies play
  differently with three: avalonA4, spaceA1 and clone made for four left one player under 50% with
  three; remade, 2026-10-22: 62-83% in play with both). 20 of 23 meet every bound with both. Not met:
  boot (SiberiaB1: player 1 in play 44%, every
  player 3-4% off view: feet below the view's bottom in the snow; hud_missing 106: 102 are the
  original's own, player 1's panel absent in frames 300-401 of the opening as with `players` 2, and 4
  are join frames, the HUD being drawn before the pads are read), avalon (AvalonB1's opening pan:
  191 frames off view for players 1-2, the same 191 with `players` 2, the original), cloneA5 (Brood
  kills players 1-2 in under 500 frames: 35% in play; its attacks aim at players 1-2 by name).
  xmen2disasm docs/QUESTIONS.md asks about all three. Diagnostics: XMEN2_MP_HUD=1 prints each frame a
  player's panel is missing.
- **Late frames online** (M3: at most 1% of a seat's frames under `mid`): XMEN2_NP_LATE=1 prints each
  late frame's gap and what the loop did before it. On w-clone they are one-period holds by the
  scheduler's stall-before-invent grace (polls that admit nothing for ~31 ms, no replays, a 2 ms tick):
  1-24 of 3,512 per seat with the session alone; RBE_RB_INVENT_GRACE_MS=0 (invent at once) is worse
  (11-122, rollbacks up to 11 ticks). phase.py's 11 sessions at once made it 38/3,510; it runs 4 at a time.
  The cause was the loop's pacing: it asked for a frame right after showing the one before and slept
  after the tick, so the scheduler's holds (timesync's <=6 ms shaves on the seat that runs ahead)
  vanished into the sleep, the ahead seat never slowed, and kept so little cushion that a lost packet
  meant a grace hold (w-clone 71 late on seat 0, 2 on seat 1). Now the seat waits for the frame's
  time, then asks, and a hold moves the clock (the played window's too: host_slip): alone, w-clone
  0-1 of 2,508 per seat (was 3-28) and w-sentinels 0-1 of 4,433 (was 17-41), no rollbacks left
  under `mid` (the seats line up inside the 83 ms delay; om-bad's 120 ms still rolls back).
- **The cushion after a correction** (2026-12-17): after a rollback recomp-net's scheduler predicts
  nothing until the remote's inputs lead by enough again (its cushion rebuild, a "hold"), and meanwhile
  the seat runs at the pace they arrive. "Enough" is D-1 or, less, what the link's transit leaves
  ("ACH", the achievable lead). With auto-delay off (our fixed D = 5) the library never estimated transit
  (`transit_est=0.00` in every log), so it waited for D-1, which a link with real transit reaches only by
  chance. Our own sessions had shown it all along, in `runner.log`, and nothing bounded it: om-bad of the
  2026-12-14 phase run held 54.9 s, om-f10 21.4 s.
  - **Fix**: the fork `crabsmack/recomp-net`, branch `fixed-delay-transit-upstream` (8021a9f): the
    estimate is made with the controller off too (D still never moves), on top of upstream's main of
    2026-12-15 (66 commits past the old pin 2103d5e: safer rollback baselines and repairs, a lost
    peer noticed per seat, boot digests recovered). Its opt-ins (telemetry, strict corrections) stay off.
  - **Measured**, two seats on `bad` (120 ms, 40 ms jitter, 10% loss), old / new library, the same inputs
    side by side: longest hold 15.6 / 0.59 s (scenario-options-menu), 27.5 / 0.59 s (scene 1),
    11.0 / 0.48 s (scene 12), 2.7 / 0.75 s (scene 22); holds over 3 s 9 / 0; the new one's medians
    0.42-0.48 s. 0 desyncs in all eight. Corrections 6 -> 12, 7 -> 12, 14 -> 11 and 26 -> 25: predicting
    resumes sooner, so more is predicted.
  - **A hold isn't a stutter by itself.** It costs time only where inputs come late: in the same day's
    phase run w-clone held 21.6 s (its link leaves lead 2, the play sat at 0-1) at full speed, 1-2 late
    frames of 3,508. So old / new were measured again by what a player sees, four stage inputs (1, 12, 22,
    34) a link, two seats, side by side: late frames 0.16 / 0.02%, then 0.02 / 0.02% with each of two more
    seeds (50 ms, 10 jitter, 2% loss); 0.51 / 0.71% (70, 25, 5%); 10.9 / 11.0% (120, 40, 10%). Speed on
    the last two 52 / 52 and 29 / 29 ticks/s (60 is full), no slower inside holds than outside. The long
    holds are gone (14 over 3 s on the worst link -> 0); **no run shows the play smoother for it**.
  - Open: past ~83 ms one way (D) the game slows on both libraries. The late frames' logs show the
    scheduler's wait before it predicts (20-50 ms a frame), which is a setting of its own
    (RBE_RB_INVENT_GRACE_MS; 0 was worse in an earlier test, above). Not looked into further.
  - `xmen2check.py netplay` reports each seat's `cushion` (`full`, `held`, `median_ms`, `max_ms`, `over`
    = holds over 3 s, and each of those in `long`: `ms`, `lost`, `slow`). Phase 7's M3 and M5 name the longest.
  - **What fails a session** (the user's choice, 2026-12-26): a hold over 3 s in which the game ran slow, more than 1%
    of its ticks lost (`lost`; not shown = slow). One at full speed is reported, with its seat and length. A harness
    seat logs each live tick for it (`[netplay] tick N at T ms`, among the library's lines): the time from the
    correction's commit to the first tick after the hold, less the ticks shown in it. The library's own once-a-second
    `rbe: runway sim=` lines are off by up to 1.7% (59 ticks in 1,000 ms and 60 in 1,016 look alike), so they judge
    only a log from before the tick lines. A hold still open when the game ends logs nothing and isn't seen.
  - **The new library still holds past 3 s, at full speed** (2026-12-25's phase run): of 22 sessions one, m5-sentinels
    seat 2, 5,984 ms. The seat ran 59-69 ticks a second through it, 2 late frames of 4,436: its lead sat at 0, the
    achievable one was 1. So a bound on the length alone fails a session nobody could tell from a perfect one.
  - NP_VERSION 7: the library's episodes and repairs changed, so older versions are refused.
  - rbengine stays at 2a03e73 (upstream has moved; nothing here needs it).
- **A seat far too slow, and a seat that stopped correcting** (2026-12-25; recomp-net fork, branch
  `lost-corrections`, a3f0085; no message changes). A correction the driver can't apply before its tick leaves the
  snapshots (64) is LOST: this seat ran the tick on a guess, and the games part when the game read that pad. Our online
  checks ran every seat at full speed, so none had shown it. Three causes, all in the shipped v1.11.0:
  - **The refusing seat has no pads that far yet.** A correction reaches up to the last tick of the seat that opens it.
    A seat at 6-10 ticks a second is up to 9 ticks behind, more than its input delay (5), so it must refuse, and did so
    at every retry, 30 ticks on. Now the seat that was refused runs no new tick until the others' pads reach it, then
    corrects at once (at most 4 waits a tick, 5 s each; `XMEN2_RB_RETRY_HOLD=0`: off).
  - **A seat's corrections refused for the rest of the match** (3-4 seats; nobody had reported it). A seat with an
    unsettled tick makes the others load no later than that tick. Only an episode whose span held the tick lifted that
    cap; when the seat settled it by itself the cap stayed, aged out of the snapshots, and each later correction was
    "refused ... no snapshot in reach" with its tick well inside them. No slow seat needed: 2 of 8 four-seat sessions at
    50 ms with forced wrong guesses had such seats (67-83 refusals). Any episode agreed past the cap lifts it now.
  - **The back-off outlasts the snapshots** (seen once, 4 seats): with the load 21 ticks before the mismatch, the retry
    after a lost packet and the 30-tick back-off came one tick too late. Now retried through the back-off when the load
    is about to leave the peers' snapshots (`XMEN2_RB_URGENT_RETRY=0`: off). It fired in 5 of 24 sessions, all equal; no
    live run shows the difference by itself, the library's unit test does.
  - **Measured**, stage input 1, one seat slowed from tick 280 (`--slow 0:140@280`: 6-7 ticks a second; the desync is at
    tick 300, the first press after it):

    | Seats, slow one, link | Before | Now |
    |---|---|---|
    | 2, host or guest, clean | desync, 16 / 12 lost | equal, 1 wait, 1.4 / 1.3 s |
    | 2, host, mid | desync, 12 lost | equal, 1 wait, 0.9 s |
    | 2, host, bad | desync, 12 lost | equal, 3 waits, 1.3 s at most |
    | 3-4, bad | 1 of 5 sessions lost 2 | 20 sessions equal, none lost; 1.3-3.9 s at most |

    With the first fix alone, 15 sessions of 3-4 seats on `bad`: one desync (32 lost), one more with 2 lost.
  - **A confirmed tick is final**: the driver called a tick confirmed on the agreed digests alone, also while it ran on a
    guess, and the achievements read confirmed ticks. One of 2 four-seat sessions (the old driver, forced guesses; none of 4 with two) had a tick
    confirmed on a guess and two that ended in another state; it now stops before a guess, a correction owed and
    an open episode: 0 in 53 sessions.
  - **With released versions**: v1.11.0 as host and as guest against this one, clean, mid and bad links, forced guesses,
    and as host of four seats: equal. The old driver on the slow host and this one on the guest: equal (one side having it
    is enough for the corrections that side opens). So this change alone doesn't need a new NP_VERSION.
  - **Left out**, because it never cost a correction here: ending the hold after a commit when another seat of more than
    two opens a correction ("busy in tiphold" refusals happen; none ended LOST).
  - `xmen2check.py netplay`: `--slow I:MS@T` (XMEN2_NP_SLOW), `--seat-env I:K=V` (`*`: every seat), `--seat-exe I:EXE`
    (another build's seat). Each seat reports `lost`, `refused`, `holds`, `urgent`, `longest_wait_ms`, and
    `confirmed_guess` / `confirmed_changed`: ticks whose pads / state at the end aren't what they were when confirmed.
    (Compared at each rerun instead, it blamed the driver for ticks confirmed on real pads and run again on a guess.)
    `desyncs` stayed 0 in every desync above: only the digests of the seats against each other or the offline run tell.
    Phase 7's M3 has the slow host and its control (the wait off: a desync).
  - **"Desync at sync point N" against the offline run need not be one** (2026-12-25, phase 7's m5-avalon on a machine
    another project had filled; seen with v1.11.0's driver too). A seat behind the others is carried past its own last tick
    by an episode; the pads it never sampled (input delay ticks after each skipped one) repeat the next one it does sample
    (recomp-net's `rnet_session_prepare_local_tip`, "hold-current"). All seats play them, so the match is one match, but it
    isn't the script's: a press up to ~80 ms early. Compare the seats' `digest.csv` with each other first. The proof:
    the script with those pads held (13 of them, from the "RESIM" lines' tips) gave the session's 3,633 digests exactly.
- **Sprites the 16:9 view's shift puts on x 0** (checked 2026-12-17, no change): the VDP takes a sprite
  at x 0 as a mask for its lines, so shift_vram moving one there would hide others. A probe over the whole
  TAS, two late fuzz branches and the 23 stage inputs in 16:9: 0 such sprites, and the game itself uses
  no x-0 masks (1 entry a run, the empty table at power-on).
- **Recording a capture** (video with sound, for showing the port): a headless run of a stage input
  (`--benchmark N --input-script game/mp_inputs/sceneS.input --scene S --session 1 --options ...`)
  with `XMEN2_SHOTS=first,...,last` + `XMEN2_DUMP_DIR` (fNNNNNN.bmp per runner frame) and
  `XMEN2_WAV=out.wav` (223,721 Hz stereo from runner frame 1, so frame F starts at
  (F-1)/59.9227 s), `SDL_AUDIODRIVER=dummy`. Then ffmpeg: `-framerate 59.9227 -start_number F -i
  f%06d.bmp -ss (F-1)/59.9227 -i out.wav`, `scale=iw*3:ih*3:flags=neighbor`, audio
  `aresample=48000:resampler=soxr`. With `full_rate_2p=1` the picture is 60 Hz (two or more players
  are 30 Hz in the original). scene20.input frames 1300-2500 with `players=4,widescreen=16:9` shows
  all four apart in the wide view (2026-10-22).
- **Capture (2026-10-24, platform/native/capture.cpp, tools/capture.py):** recording the port to
  look at it frame by frame or to show it. Nothing the game sees:
  - `--record-inputs F`: each runner frame's four pads, kept per frame number (a frame run again,
    by a rollback or a savestate load, drops what followed), written at exit as an input script
    whose header replays it (`# session SEED`, `# scene N`, `# options` = options_game_text). Netplay
    cuts it to the final timeline: `frames` in harness sessions, and in a played one (it ends at the
    window) the lowest remote input tip less 60 frames. Checked: a scripted run vs its recording's
    render, digests equal over 2,400 frames; 2 seats on loopback at 150 ms/50 ms jitter/10% loss
    (25 replays, up to 8 ticks): both recordings byte-identical, the render's digest = the
    session's; played (windowed) solo with a clock seed, equal over 1,200 frames; played 2-seat,
    both recordings identical (1,139 of 1,200 frames kept).
  - `XMEN2_CAPTURE=F.mkv`: every shown frame piped to ffmpeg (FFV1, 53693175/896040 fps) on a fixed
    canvas (`XMEN2_CAPTURE_W`, 400 with widescreen, else 320, x 224; narrower screens centred).
  - `XMEN2_STEM=music|sfx`: the other kind's FM key-ons (sent as key-offs), DAC samples (as $80)
    and PSG volumes (as silent) are changed on the way to the synthesis (plat_audio_write); the
    driver, Z80 RAM and the YM timers (machine.cpp ym_write) are untouched, so the game is the
    same: full/music/sfx renders of a Savage take have equal digests over 3,000 frames, and
    music + sfx = the full mix to -30 dB (rms 22 of 669, without the chips' DC bias of ~380, which
    a silent stem keeps). A voice is its owner's song's (voice pools +3 -> slot +$0E, as sound2.cpp);
    a channel written after its voice was freed (PSG releases) is its last owner's.
  - Music or effect: GEMS plays both as songs. Music = a song started in the same frame as a
    stop-all (`$16`: Music_Play, Music_PlayStage, Cerebro_Run, the stage scripts), or one of the 25
    a survey of every stage + the title and attract found that way (some, the Brood's $30 and
    Avalon's $00, also start without one); a song the game never started (a part the driver starts)
    is music too; everything else is an effect. Stop-then-play is no signal: the game does it for
    almost every sound. `XMEN2_SND_LOG=F` lists each play with its class.
  - The TAS can't be captured on the port: the frame-synchronous machine has no lag frames, so its
    input stops fitting in Siberia (xmen2disasm LESSONS.md, phase 6); takes are played from stage
    starts.
  - Two players at the original 30 Hz show each frame for two display periods
    (plat_frame_repeat): the capture writes it twice, so the video keeps the sound's time (a 2P
    take: 3,524 video frames = 58.81 s, its WAV 58.79 s; before the fix the video ran at twice
    the speed).
  - Music beds (before `music_voices`, which removes the contention: Phase 7 "music_voices";
    with `music_voices=0` this still holds): the music stem still has the original's voice contention: GEMS steals voices by
    priority, and a stage song with two player parts wants more FM voices than the chip has
    (P7-kickoff.md section 4), so parts lose notes (the user heard Wolverine's part cut in the
    Siberia bed). `XMEN2_SOLO=27` (hex song ids) keeps every other song's track slots muted in the
    driver (+6 bit 1, forced and released per slot as sound2.cpp does), so a layer plays with the
    chip to itself: render the base song and each part alone from the same input and mix them.
    The slots are not game state: work RAM CRCs equal in all passes (9,500 frames). `XMEN2_BED=1`
    turns effects' play commands into stops in the ring before the driver reads them (one
    publish per byte: followed byte by byte), for a bed that no effect touches (3 more base notes
    in Siberia); the game may then differ, so it is for beds only. The Siberia bed (P1 Gambit
    via start_char, P2 joining as Wolverine: session 3 with game/mp_inputs/boot.input; $1B 0B/0C =
    4/5 at frame 477) is the base $27, $2B and $2D mixed.
- **R4, the cost of keeping the byte matches** (35 game files so far, the first batches): 444 lines
  added, 8 changed (`git diff --stat`), all in `#if defined(XMEN2_NATIVE)` blocks, most
  `if (g_opt.players > 2) { ... }` next to the original line they extend, the logic in
  game/runtime/players34.cpp (~500 lines of C++: the context swap, the select's and the game loop's
  helpers, the group, the sprite frame and HUD) so most branches are 2-6 lines. Macros: FREE_CHAR in the
  three free-character files (the original condition token for token in MPW/PC), the g_SpriteTable
  switch (a header). Readable: each branch says what players 3-4 add, the original stays untouched
  above or below it. The MPW gate checks every one still byte-matches.

### R11 (c): enemies choose among all four (2026-10-25)

With three or more players nothing in game/c picks players 1-2 by name any more where an enemy, a
hazard or a stage object chooses, hits or waits for the players. Natively only (`#if
defined(XMEN2_NATIVE)`, R4's pattern); with `players` 2 every addition is a loop over no players or
sits under `g_opt.players > 2`, so the TAS stays the original's. Helpers (xmen2_players34.h,
players34.cpp): `P34_Each(fn)` runs fn for each player 3-4 in play **in that player's context** (as a
hit list's hit, Collide_ObjVsList: a TakeDamage, a pad read, a climb state take player 2's globals);
`P34_Any(fn)` the same as a test (stops at the first true); `P34_EveryLive(test)` every live player
1-4 (no context); `P34_HIT(p, call)` a call on a GROUP_P loop's player in its context; `PLAYER_LIVE`,
`P34_CopyLiveLayer`, `P34_SetLayer` for the sprite layer; `P34_IS_PLAYER(obj)`. Code already in a
player 3-4's context (its own objects) calls the other one's as is. By how each now chooses:

- **The group loops** (the original's `for (i = 0; i < 2; ++i)`, GROUP_N / GROUP_P, now with the hit
  in the player's context, P34_HIT): BigBio_SpitUpdateAll, BigBio_UpdateOrbRing,
  Brood_StateWalkToPlayer, DropBomb_StateExplode, FlyBrood_StateWaitPlayerInRange,
  HornetBullet_Update, Mine_Explode, PowerUp_Update, GaussBullet_Update, SmallBrood_StateExplode,
  SmallBrood_StateWaitForPlayer, SporeMine_RecExplode, TechWallGun_UpdateBullet,
  Deathbird_UpdateBurst.
- **Player 2's test repeated for each player 3-4** (P34_Each, in context): BroodBoss_Update,
  BroodBossDamage_Update (the Brood's body and attacks: NOTES M4's "kills players 1-2 in under 500
  frames"), BioFlame_Update, EvilBeam_Update, CoreZap_Update, Launcher_Draw (P34_Any: a shot stops at
  the first player it hits), SavageBigBio_Draw/Update (the tentacle: bits 4 and 8 of its hit mask,
  their hit points in the region, `g_P34A4Hit`), YoyoAcolyte_Draw, RollingDiscs_UpdateScroll,
  Water_DrawHook (the hurt; their splashes aren't drawn), Exodus_Update / CheckFloorHit,
  AvalonA3_PsiFlashStep, RetractFloor_StateDrop, TrapDoor_StateSag / Spring / Open,
  XClone_LockArena / UnlockArena (the arena flag), XClone_TileHookOpenWall (a Magneto among them),
  Tusk_StateStartFight, the AvalonB1 intro's five camera hooks (held still, their pads cleared in
  their context as player 2's), BaniMazaA2_DrawHook (their shadows, drawn outside their context: the
  main sprite table), Tusk_Update and BigAcolyte_ActWaitPlayers (their layer), SentinelsB2_FrameHook
  (the escape's end takes their health too).
- **Hooks the players' own code runs** (a floor segment or map tile under them, already in their
  context): `obj == &g_Player1 || obj == &g_Player2` gains P34_IS_PLAYER: CloneA5_SegHook17,
  SentinelsB_HazardSeg, SegHook_HurtPlayerStop, SegHook_HurtPlayer, PerimeterDoor_TileHit (its hit
  cooldown).
- **Waits for "every live player" / "any player"**: BroodClaw_StateDropClone (and with players 1-2
  out it clones a live player 3-4), BigBio_StateWaitPlayers, BigBio_InActivateWindow, BigBio_Draw
  (the scene ends when nobody is alive), BigAcolyte_StateCheckPlayersLow, Barrier_StateWatch,
  XClone_StateWaitPlayers, PerimeterDoor_StateWaitExit (alive or not, as the original),
  BanimazaDoor_StateWaitRespawn, TrapDoor_StateWaitPlayer, Hologram_WaitPlayersInArena,
  CoreElevator_WaitAtTop / CarriesAllPlayers, BeamScooter_StatePickUp (and freezes them),
  Tusk_StateBoulderRain / WaitP1Platform / WaitP2Platform (the fight starts once every live one is
  on the floor; either wait state then waits for all).
- **Picks**: Barbarian_StateWatchP2 (then players 3-4), EvilNightcrawler_ActTeleport (with two or
  more alive the farthest, which with two is the original's "the other one"), XClone_ActKeepDistance
  (every live player near: turn away when all are on one side), Spark_StateStart (the nearest each
  lap, Player_Nearest, instead of always player 1), Boulder_SpawnerTick (the highest live one limits;
  the sequence index picks among the live ones, with two as its bit 0 did), Platform1_StateRide (a
  player 3-4 riding steers with its own pad).
- **The sprite layer** (a new object takes the live player's: players 1-2 out, a live player 3-4's;
  the stages that move players 1-2 in front of / behind the foreground move them too): the 22
  three-way inits (BabyBio, Barrier, Brood, CapedAcolyte, CoreElevator, EvilDrop, FireWall, FluxBomb,
  FlyBrood, HoloBolt, Hornet, EvilMaker, BioFlame, BioBalls, HornetBullet, MagneticGlob_Activate,
  Ninja, SmallBrood, Tank, ToxicCan, BigAcolyte, XClone `_Init`), BioSentinel_Init (set only),
  PLAYER_LIVE in MaintRobot_Init, Platform1_Init, PowerUp_Init, TechWallGun_UpdateBullet;
  P34_SetLayer in BaniMazaA1/A2/B2_PlacePlayers, SavageJungle_PlacePlayers, CloneA1 / SentinelsA1 /
  SpaceA1 / SpaceB1_InstallHooks, CloneA5_RunScene.
- **Left as they are**: SmallBrood_ActWaitCooldown (its player 1 read is compiled out),
  SpaceA1_SwitchTileHit (keeps the player in a register it never reads), SiberiaB1_FrameHook (the
  intro's music: player 2 is in play whenever 3-4 are), the per-player helpers that take the player
  as an argument (Exodus_HurtPlayer, Tusk_PlayerOnPlatform, Barbarian_TargetPlayer, ...), player
  code (Beast_StateUpAttack's partner, Cyclops_ResetBeams, Player2_*), the cameras' look clamps and
  SpaceB1 / CloneA5_InitCamera (R7's camera, not a choice of target), the HUD and the pause (R6).
- **Checked**: tools/gate.py in handc and native mode (pccheck 3164/3164, MPW 3047/3047 still
  byte-match, the TAS's 6,000 sync points equal, verify 0 mismatches); four-seat hub sessions
  (`players=4`, session 1, the `mid` link) on boot, scene42 (cloneA5), scene38 and scene24: every
  seat's digests equal the offline run's (3,479, 1,408, 2,508, 3,533 sync points; no rollbacks
  happened). cloneA5 with four players now takes all four alike: in play 456, 471, 419, 434 of 1,261
  gameplay frames (before, the Brood went for players 1-2 only). The stage inputs change who dies:
  part 2 regenerates them.

### R11 (a), (b): M4 against the original; the stage inputs remade (2026-10-25)

- **The counters** (players.cpp, P7-multiplayer.md's counter table): next to `hud_missing`,
  `hud_missing_at` lists `[frame, player, join]` for each player in play with no panel (runner
  frames, the first 256) and `hud_panels` the stretches `[player, first, last]` where a player in play
  has its panel (both on gameplay frames with the HUD on; `hud_lists_full` when either list was cut,
  which fails the check). In the snapshot's counters, not in the state or the digest.
- **`join`** is 1 on the first *game* frame of the player's stretch in play (`g_LevelFrame` at the
  stretch's first sync point), not its first sync point: a join that makes two players in play turns
  the game to 30 Hz, so the join frame, whose HUD was drawn before Pause_Check read the Start, is
  shown on two sync points. That was boot's player 3 (the first to join: missing at 425 and 426,
  the panel from 427); players 4 and 2, joining at 30 Hz already, miss one.
- **The check** (phase.py M4, and mp_inputs.py's `problems`, the same rules): each input also runs
  with `players=2`; off view passes at up to the larger of players 1-2's shares there + 1%; a
  missing panel counts unless `join`, and for players 1-2 only where the players 2 run has that
  player's panel at that frame. Players 3-4 have no panel in the original, so theirs count wherever
  they miss (join frames aside): the strict reading, as R11 (b) names no reference for them.
  Measured: boot's 106 missing (105 with three) count 0 (102 are player 1's, frames 300-401 of the
  opening, which the players 2 run misses too; 4 are join frames); boot's players 2 run has player 1
  off view 15.5% of its in-play frames (the snow drifts), so up to 16.5% passes (players 4: at most
  8.6%); avalon's opening pan 6.4% in both runs; spaceA1's player 2 1.6% against 1.2% + 1%.
- **The stage inputs, remade** (`tools/mp_inputs.py`, the R11 (c) enemies): 23 of 23 meet every
  bound with players 4 and 3 (`--check`). boot: player 1 in play 100% (was 44%), the others 87-89%.
  cloneA5: the Brood aiming at all four killed all four within ~450 frames whatever the walker,
  fight or careful patterns did (36% in play at 900 frames, 44% at 600: the select's frames count as
  gameplay too); a fourth pattern, `retreat` (left, an attack now and then, away from the boss), tried
  only where none of the three meets at any length (FALLBACK), keeps them in: 1,400 frames of play,
  54-63% in play with four, 52-70% with three. Every other input comes from the three patterns (the
  scoring prefers survival, so retreat among them won sentinelsB1 and avalon while exploring nothing).
  14 of the 23 files are unchanged; boot, cloneA5 and seven others changed with R11 (c). Regenerating takes ~13 min (23 inputs, 12 at a time).

### Player 2's character with players 3-4 (2026-10-25)

- **The bug**: Player2_StartLife's random pick (game/c/0062E4.c) avoids only player 1's character,
  as in the original, and in SiberiaB1's opening pads 3-4 may join before pad 2 (boot.input has 1, 3,
  4, then 2, and the opening ends when player 2 joins), so player 2 could take player 3's or 4's
  (P34_StartLife already avoids every other player's). Two players with one character also play one
  part song (music_voices), so a part was missing. boot.input with `players=4,start_char=gambit`:
  16 of seeds 1-40 had a duplicate (e.g. seed 1 P2 and P3 both Psylocke, seed 10 P2 and P4 both
  Psylocke).
- **The fix** (native only, `g_opt.players > 2`, the original loop untouched): after it,
  `P34_Player2Pick` (players34.cpp) draws again while the pick is also a player 3-4's, in the same
  Rand_Next sequence, so a lineup with no clash is the one it was, and `players=2` draws exactly as
  before. Measured with the digest dump at runner frame 600 (`XMEN2_DIGEST_DUMP`), boot.input,
  `start_char=gambit,lives=inf`, seeds 1-400: duplicates 153 -> 0 with `players=4`, 84 -> 0 with
  `players=3`.
- **The stage inputs' lineups change with players 3-4**: boot.input's runs with three or four
  players give player 2 another character wherever the old pick clashed (session 1 with `players=4`:
  the digests part at sync 475, player 2's join; `players=3` session 1 had no clash). The scene
  inputs (`--scene`) start past the opening and are unchanged; with `players=2` every stage input's
  digest is byte-identical to the build before the fix (sessions 1). `mp_inputs.py --check`: 23 of
  23 meet M4 (boot with four: in play 100%, 87%, 89%, 88%); loopback four-seat sessions of
  boot.input (session 1, and session 5 with start_char=gambit over a 30 ms / 10 ms jitter / 2% loss
  link) agree on every seat.

### R12: each seat's own 16:9 view (2026-10-23)

The user's ruling R12 (P7-multiplayer.md) follows phase 6's R8 and R10's note: online, a
presentation-only `widescreen` is each seat's own, like `high_fps`, and F10 works; with the host's
`widescreen_gameplay=1` it is sealed as before and F10 is refused.
- **The seal** (options.cpp): `options_game_text` leaves `widescreen` out unless
  `widescreen_gameplay=1`; `options_adopt_game` reads the text's `widescreen_gameplay` before it
  classes the rest, and refuses a text with a presentation option without changing anything. A
  guest's own view survives adopting the seal. Netplay version 2 (`NP_VERSION`): the digest changed.
- **The digest** (machine.cpp `machine_mask_picture`, `mask_picture_p34`): R8's `--game-rows`
  masks, now shared, plus what the first measurement found the view moves:
  - the VDP data port's address, last word and FIFO, which hold where the last write went (the
    widened streamer writes more; at frame 2 of `scenario-options-menu`);
  - with three or more players, the players 3-4 region's sprite tables (`P34_SPR_TABLE(3/4)`,
    `P34_SPR_MAIN`) and each `g_PX` fill state (sprite x 40 px apart: the margin);
  - the view and its F10 request (`ws_digest_fields`: only `s_cerebro` now).
  Measured with the session machine (`trace --session 1 --digest`), the view 0 against 16:9:
  digests equal at every sync point on `scenario-options-menu` (8,346) and all 23 stage inputs
  with `players=4`. Control: with `widescreen_gameplay=1` 8,346 of 8,346 differ (from sync 1).
- **F10 online** (widescreen.cpp): the request (`s_pending`) is in the snapshot, so a rollback's
  load would forget a press after the save point. Online and seat-owned, the seat's latest request
  is kept outside the snapshot (`s_seat_*`) and put back after every load; it stays until the
  view is what it asks (a replay crossing the screen change makes the change again). Offline the
  old behaviour, unchanged (cleared when applied). `XMEN2_NP_F10=SEAT:TICK,...`
  (`netplay --seat-f10`) presses it headless; `XMEN2_WS_DBG=1` logs each load's view and request.
- Sessions (`scenario-options-menu`, two seats, against the offline digests of the host's options):
  host `full_rate_2p=1,widescreen=16:9,lives=inf`, seat 1 `high_fps=144,widescreen=0` under
  `mid`: 0 desyncs, seat 1 plays 4:3. The same with `widescreen_gameplay=1`: seat 1 takes the
  host's 16:9, 0 desyncs. Host `widescreen=16:9` under `bad` with seat 1 (own 4:3) pressing F10
  before tick 600: its view turns 16:9 at the next screen (frame 1203), 7 rollbacks after it keep
  the request, 0 desyncs.

### music_voices: the music on sound machines of its own (2026-10-24)

The user (2026-10-24): "fix these sound issues in the game itself, not just our renderer. as an
option (default on)". The first option on by default. The issues: GEMS takes a voice per note
and, with none free, steals the lowest-priority one or drops the note (P7-kickoff.md section 4),
so a stage song with two players' parts (up to 7 FM voices of 6) loses notes, and effects take
voices from the music. The capture's `XMEN2_SOLO`/`XMEN2_BED` only worked around it in renders.
- **How** (platform/native/sound2.cpp, now three instances of one audio-only machine): with the
  option on, in the session machine (where the chips run), a *music* machine and a *parts*
  machine (each its own Z80 + GEMS driver + YM2612 + PSG, chips compiled again as mus_/prt_)
  get every command the game writes into the first machine's ring, as it is, effects included.
  The music machine keeps the effects' and the part songs' tracks muted in its slots (+6 bit 1,
  as R9's second machine); the parts machine everything but the part songs. A muted track takes
  no voice but still does what it does besides notes, which matters: some "effects" are music
  changes (`$45` = stop SavageA4's `$42`, start `$43`; `$46` = stop `$43`, start `$44`; `$73`
  stops the Brood's `$30` and starts `$72`; `$D1`, `$21` stop songs), and the variables and the
  tempo stay the first machine's. So the three drivers run the same songs and each sounds its
  own. The first machine runs as always (RAM, registers, timers: the game and the digest), and
  `capture_audio_write` drops its music voices (key-ons sent as key-offs, DAC samples as $80,
  PSG volumes silent: the `XMEN2_STEM` filter), so it sounds the effects. Music vs effect is the
  capture's class (capture.cpp `is_music`); `$42` (SavageA4's music, started the frame after its
  stop-all) was added to its list. A first version sent the music machines only the music
  commands: the stage sweep below found `$43` lost in SavageA4 with four players (started by the
  "effect" `$45`), and `$42` would have kept playing beside it.
- **The digest and the seal** (R12's precedent for presentation-only state): the two machines are
  not in the canonical digest and `music_voices` is not in the sealed options
  (`presentation_only`): each seat's own. They are in the snapshot (`snd_music`, `snd_parts`), so
  rollbacks and savestates keep them in step. The traced runs (not the session machine) never
  start them. R9's second machine is unchanged (its snapshot bytes, digest fields, counters).
- **Counters** (the counters line's `"sound"`; every machine and the first): per song, FM key-ons
  and PSG notes the driver wrote, its voices stolen by another song's note (a pool entry's +3
  owner rewritten while busy, with no free in between) and stolen from others, and the time its
  FM channels were keyed / PSG channels loud (ms).
- **Measured** (session 3, 2026-10-24; references: the option off with `XMEN2_SOLO` of the
  base or of the parts, so each layer has the chip to itself):
  - Siberia, P1 Gambit + P2 Wolverine (`boot.input`, `start_char=gambit,lives=inf`, 3,400
    frames, song `$27`, parts `$2B` `$2D`): off, the base loses 3 of 481 FM notes, 15 voices
    stolen, 135.1 s of 156.3 s FM time; the parts lose ~0.3 s. On: base 481 notes / 156.3 s,
    `$2B` 72 / 60.5 s, `$2D` 114 / 11.8 s, 0 stolen: the solo references (key-ons exact, times
    within 0.1%).
  - BaniMazaB2 (`scene18`, `$25` + `$28`/`$2F`): off, the base 959 of 1,053 FM notes and 392 of
    435 PSG; on 1,053 / 435, parts exact, 0 stolen. SavageB1 (`scene26`, `$47`/`$48` +
    `$49`/`$4E`) and CloneA1 (`scene38`, `$64`/`$6C` + `$65`/`$6A`: off, `$6C` 18 voices stolen,
    51.3 of 62.0 s): on, the solo references, 0 stolen (times within 1.2%).
  - Effects: with the option on, the first machine's heard FM key-ons per effect equal the
    original's `XMEN2_STEM=sfx` stem, and the effects-only WAV is sample-identical on and off.
    The full mix on = its music stem + its effects stem (AC residual 0.3; the -380 is one chip's
    DC bias counted twice). Loudness: AC rms 843 on, 834 off. Each extra chip adds its DC bias
    (~360 a chip in the mean).
  - Every stage input + boot, `players` 2 and 4 (46 runs): every song the first machine keys on
    is an effect (heard there) or plays on a music machine, but one `$51` blip (one 2 ms note in
    scene26 with four players: the game stops and restarts it within a frame, which the first
    machine, a frame ahead, catches). That checked only that each song plays somewhere, not how
    much of it: a part with none of its tracks started was missed ("Track slots" below has the
    note-for-note check).
  - The game: canonical digests equal with the option on and off (3,400 sync points). Two seats
    on loopback, one with `music_voices=0`: 0 desyncs against the offline digests under `mid`
    and under `bad` (8 rollbacks).
  - Savestates: `--state-probe 300:60` passes; leaving `snd_music` or `snd_parts` out of the
    restore is caught at every save point (11 of 11).
  - Cost: two more machines ~0.5 ms a Z80 frame (a headless 3,400-frame two-player session
    4.5 s -> 7.6 s).
- **The capture** with it on: `XMEN2_STEM=music` = the music machines (the first machine silent),
  `sfx` = the first machine's effects (the others muted); `XMEN2_SOLO` mutes the music machines'
  other songs too. A music bed no longer needs `XMEN2_SOLO` layers or `XMEN2_BED`.
- **Track slots** (2026-10-25; the user heard player 2's part missing in a four-player Siberia,
  P1 Gambit, P2 Wolverine, P3 Nightcrawler, P4 Psylocke). The driver has 16 track slots, and a song's
  tracks beyond the free ones are not started (P7-kickoff.md section 1). A muted track takes no voice
  but holds its slot, and with four players' effects the parts machine's slots were full of the
  effects' muted tracks when Siberia's dispatchers started the parts at tick 480: boot.input, session
  40, `players=4,start_char=gambit,lives=inf,full_rate_2p=1`, `$2B` got three slots and Wolverine's
  `$2D` none of its four. The first machine loses it too in that run (the original's limit: `$2D`
  got one slot there, a track without notes), and so did the old reference (`music_voices=0`,
  `XMEN2_SOLO=2B,2D`: `$2B` 80, no `$2D`), so it is not a copy's error but the slots. Now the music
  machines don't start an effect that only plays notes: `song_controls` (sound2.cpp) scans the
  sequence bank (GEMS 2.8, `$1641BE`) for any command that acts beyond its own track, decoded from
  the driver's dispatch at Z80 `$0537`: `$68` tempo, `$6B` start a song, `$6E` the DAC rate, `$70`
  store a variable, `$72` 0-4 (stop a song, `$0CAA`/`$0B50` on a song, the master volume at `$15AE`
  that every note adds; `$72 5` is the track's own volume). 78 of the 256 songs have one, among the
  effects `$20`, `$21`, `$45`, `$46`, `$73`, `$D1`, `$F6` and `$F7`; the other effects start no
  tracks on the music machines. All 256 songs' tracks parse to their `$60` with the driver's argument counts, and no
  song has a goto. `XMEN2_BED` lets those effects through too (muted under `XMEN2_SOLO`), so a bed
  with a solo is the first machine's reference for the music machines.
  - The failing runs: session 40 with `full_rate_2p=1`, parts `$2B` 38 + `$2D` 60 (were `$2B` 75,
    no `$2D`), and session 78 at 30 Hz, `$2B` 74 + `$2D` 121: both the references' (the bed and
    `XMEN2_SOLO=2B,2D`; session 78's plain solo too). The lineups of the backlog's seeds have moved
    with boot.input's remake (a0fd6f9): session 40 at 30 Hz is now P2 Beast, and its parts play.
  - The check, `uv run tools/soundcheck.py` (every stage input; `--players 4,3`, `--seeds 1,40,78`,
    30 and 60 Hz: 276 cases, 6 min at 30 jobs): each part song's notes on the parts machine and the
    second against the first machine and the second in a bed with a solo of the parts, note for note
    within 8 frames (`XMEN2_KEYON_LOG`, every note counted: machine, frame, song). 273 pass; the
    three others are scene42 (cloneA5) with `players=4` at 30 Hz, where the game itself differs run
    to run from sync 1649 (two bytes at `$FF6B4E` first, then everything), with the option on or
    off and without this change: no reference there (fixed since: "scene42" below). The same sweep before the change fails on the
    parts (`$2D` 0 vs 60, `$2B` 75 vs 38, `$28` 350 vs 351). `--players 2` on the four part stages:
    24 of 24. The music machine's other songs are compared too, and printed, not counted: a driver
    polls its command ring between tempo ticks, so a command lands up to a few frames before or after
    the first machine's (a stop-all three frames late: five more notes of `$08` before scene10's
    briefing ends), and PSG notes (a volume on a silent channel) merge or split with the timing.
  - Canonical digests on and off equal (boot sessions 3, 40, 78; scene18, 26, 38 four players,
    scene24 three); `--state-probe 300:60` on session 40 at 60 Hz: 11 save points exact, and with
    `--state-skip snd_parts` all 11 resaved snapshots differ; `tools/gate.py --mode native` passes.

### music_voices=full: every player's part in full (2026-10-27)

The user, after A/B previews of two- and four-player Siberia and Savage Land, thinned against full:
"let's make this an option. default on", as a third value of `music_voices` rather than a second
option (full parts need chips of their own: on the one chip they have no voices, and its RAM is the
game's). Every part song's track 0 mutes the part's second (doubling/harmony) track when the driver's
`$A` is not 1 (P7-kickoff.md section 3): the game's arrangement for two players, so that the cartridge's
chip has voices for both parts (two full parts with the base song want up to 7 FM / 6 PSG voices).
- **Values:** `full` (the default) = `1` with each part as one player hears it; `1` = the music and
  parts machines with the game's thinned parts (the default 2026-10-24 to 10-27); `0` = the cartridge.
  `g_opt.music_voices` is 2, 1 or 0. Presentation only like `1`: each seat's own, not sealed.
- **How** (sound2.cpp): the parts machine gets `$A` = 1 where the game sends 2 (param_value; its live
  `$1B` commands now go through send_param, as its replays at a start did), so players 1-2's parts
  play in full. Players 3-4's machine (R9's second) is in the canonical digest, so it runs as always
  (`$A` = 2) and is silent, and a fourth machine, the full-parts machine (`ROLE_P34_FULL`, chips
  `p34_`, snapshot section `snd_parts34`, counters `"parts34"`), plays their parts with `$A` = 1:
  R9's commands and variables, wanted while players 3-4 are in and the option is `full`. The
  counters' `"sound"` keeps `"music_voices": 1` for `1` and `full` and adds `"full_parts"`.
- **Measured:** boot.input, session 8, `players=4,start_char=gambit,lives=inf,full_rate_2p=1`,
  3,400 frames (P1 Gambit, P2 Nightcrawler, P3 Cyclops, P4 Psylocke): canonical digests of `full`,
  `1` and `0` equal; FM key-ons `$29` 335 -> 670, `$2B` 37 -> 73 (parts machine), `$2F` 352 -> 691,
  `$2C` 157 -> 227 (second -> full-parts machine), 0 voices stolen.
  - `tools/soundcheck.py --players 4,3,2` (every stage input, seeds 1 and 40, 30 and 60 Hz): 276 of
    276. Each case now also runs a `full` take, whose game rows must equal the others' and whose part
    songs on the parts and full-parts machines must have every note of the thinned reference within
    8 frames, notes more where parts play, and no voice stolen (e.g. scene18 four players: `$28` 471
    -> 942, `$29` 951 -> 1902, `$2B` 103 -> 206, `$2F` 986 -> 2009 FM). The thinned take keeps the
    note-for-note check.
  - `--state-probe 300:60` on the run above: 11 save points exact; with `--state-skip snd_parts34`
    10 of 11 resaved snapshots differ (the first is before players 3-4 join).
  - Netplay, four seats on loopback (hub), the host `full`, seats 1-3 `0`, `1`, `full`: 3,480 digest
    rows equal, 11-12 rollbacks a seat.

### sample_retime: the DAC samples at a steady rate (2026-10-31)

The user, after the prototype's A/B clips (2026-10-30): "1/2 yes unless there's a cost, let's have
it, and default on": its own option, sound only, every sample (music and effects) on every sound
machine. `platform/native/sample_retime.cpp`; `sample_retime=0` is the original.

- **What it does.** The GEMS driver writes each sample's values to the YM2612's DAC (`$2A`) from its
  Z80 loop; in this machine they reach the chip unevenly. Per machine a phase-locked loop gives each
  value a time: the sample's spacing is its last values' span over their count (up to 128), each
  value goes out one spacing after the last, pulled 1/256 of the way towards 2 ms after it was
  written, never earlier than written or more than 4 ms later; a gap over 30,000 master clocks starts
  a sample. Values and order are the driver's. The first machine's FM writes wait for the frame's end
  (`g_fm_m1`), each machine's in its own list (sound2.cpp); at the frame's end the samples due before
  the next frame go in among them by time, as a select of `$2A`, the value and the address the chip
  had (so a write that relied on that address still lands there); the rest wait for the next frame.
  No frame of latency is added (the prototype held every write back a frame).
- **The prototype's estimate didn't hold.** Its spacing was the mean of the gaps within 40% of it,
  starting from the sample's first gap. That gap is often a burst (~3,360 master clocks against a
  true 9,045), and once it was taken every real gap was "a dropout": the values ran ahead to the
  never-earlier bound and kept the driver's jitter (scene7.input, `music_voices=0`, two players, got
  worse: 91.9% of the gaps within 5% -> 89.9%). The span over the count has no such lock. With it and
  the prototype's pull of 1/64, 97.7% / 79.7% of the first machine's gaps were within 5% / 1%; with
  1/256, 98.0% / 88.9% (the table).
- **Measured** (`XMEN2_DAC_LOG`: each sample's write and out time; each gap against the median of the
  64 around it within its sample, the prototype's measure), the 23 stage inputs, `players=4`, default
  options:

  | machine | gaps | within 5% | within 1% | gaps over 2x |
  |---|---|---|---|---|
  | first (`m1`) | 3,727,788 | 70.1% -> 98.0% | 36.9% -> 88.9% | 20,927 -> 71 |
  | music (`snd_music`) | 3,653,936 | 68.9% -> 98.8% | 36.0% -> 93.9% | 9,043 -> 5 |

  Lateness: median 1.88-2.00 ms per run, at most 2.64 ms. No sample dropped (`sound.dac` counters:
  `retimed`, `dropped`, `pending_max`; at most 201 waiting, of 1,024). The parts machines play no
  samples on these inputs. With `music_voices` on, the first machine's music samples are `$80`
  (capture.cpp) and its effects' are the real ones.
- **Checks.** `sample_retime=0` gives the old runner's sound byte for byte (`XMEN2_WAV`, scene1 and
  scene5 with `players=4`, scene5 and scene14 with `music_voices=0`). On, `--state-probe 300:60` gives
  the plain run's sound (the same four cases); with `--state-skip sound` or `snd_music` it differs,
  and so does a build that doesn't load the retimer's part of `sound` (`music_voices=0`) or of the
  music machine's section (the defaults). That last check found the frame's writes waiting in
  `g_fm_m1` at a snapshot (the Z80 also runs between frames, when the 68000 hands its bus back): they
  are in `sound` too. Netplay, two seats, `latency=200,jitter=50`, the host on and the guest
  `sample_retime=0`: 47 and 42 rollbacks, the 3,509 digest rows equal; the option is each seat's
  own (not sealed), like `music_voices`.
- **Not done:** nobody has listened to the built option (the A/B clips were the prototype's); the
  smoothing (ramps between values) and the FM chip model are their own options (backlog). The next
  release's notes should say the default sound changed and that `sample_retime=0` gives the original.

### sample_smooth: straight lines between the DAC values (2026-10-31)

The user (2026-10-30): "likewise, default on, separate option": linear ramps between DAC values at
the chip's sample rate (the prototype's `XMEN2_PROTO_DAC=2`). In `sample_retime.cpp` with the
retimer; `sample_smooth=0` holds each value, as the cartridge.

- **What it does.** At a frame's end, besides the values due (sample_retime), the merge writes the
  steps of a straight line from the last value written to the next one waiting: one every chip
  sample (1,008 master clocks), each step's value rounded towards the last value; none across a
  gap that starts a sample (30,000 master clocks). A step due in this frame whose value is in a later frame is written
  in this frame, so a line never waits; the next value is known by then (it went out about 2 ms
  after it was written). The option applies with `sample_retime=0` too (my reading: it was open, not
  asked): the values then go out at the driver's times through the same merge, and a line toward a
  value written in the next frame lands at that frame's start.
- **Measured** on the DAC alone (its output rebuilt from `GENESIS_AUDIO_APPLIEDDUMP`: the last value
  written at each chip sample, the 0.5 s windows where samples play; `music_voices=0`, so the first
  machine plays every sample), the share of its energy (20 Hz-20 kHz) above 4 kHz / 8 kHz:

  | stage input | original | sample_retime | both (the default) | sample_smooth alone |
  |---|---|---|---|---|
  | scene5 | -21.4 / -25.9 dB | -21.4 / -26.0 | -26.5 / -35.9 | -26.4 / -35.2 |
  | scene14 | -17.8 / -22.4 | -17.8 / -22.4 | -23.4 / -33.4 | -23.3 / -32.6 |
  | scene20 | -16.2 / -19.1 | -16.4 / -19.2 | -25.2 / -31.3 | -24.4 / -30.3 |

  In the whole mix (FM and PSG too) the share above 4 kHz drops by 0.3-1.2 dB on the same stages
  (both on against `sample_retime` alone).
  The 23 stage inputs (`players=4`, defaults): 7,406,274 values, 37,522,339 steps, none dropped, at
  most 201 waiting.
- **Found on the way: the restore wrote to the data port.** Keeping the address as one latch for both
  parts (ymfm's `m_address`: port 0 sets it, port 2 sets `$100 |` it, a port-1 data write is ignored
  while it has `$100`), the restore first took its port from bit 7 of the address: an address of `$80`
  or more (here `$B0`) went to port 1, so `$B0` was written to the DAC and the driver's next data
  write landed on `$2A` (the applied writes of scene20 showed a second stream of values). The port is
  bit 8's now. With the address followed for both parts, `sample_smooth=0` gives 09ca375's sound
  byte for byte (scene5 and scene14, `music_voices=0`): on these runs that change changed nothing.
  Leaving out the select of `$2A` when the address already is `$2A` gave the same sound with
  `sample_retime` alone, but other sound with `sample_smooth` (cause not found), so the select is
  always written, as before.
- **Checks.** Both options off: the old runner's sound byte for byte (`XMEN2_WAV`, scene5 and
  scene14, `music_voices=0`). `--state-probe 300:60` gives the plain run's sound with both on, with
  `sample_smooth` alone (`music_voices=0`) and with the defaults; with `--state-skip sound` /
  `snd_music` it differs. Netplay, two seats, `latency=200,jitter=50`, the host with both on and the
  guest with both off: 40 and 38 rollbacks, the 3,509 digest rows equal (each seat's own, not sealed).
- **Not done:** nobody has listened to it (the prototype's clips only). The release notes duty is
  sample_retime's (both change the default sound; `sample_retime=0,sample_smooth=0` gives the
  original).

### fm_chip: the YM3438 (2026-10-31)

The user (2026-10-30): "yes add the option as well", default `ym3438`: "if ym3438 is the cleaner
version and we don't have any reason to think the composers wrote around ym2612 limitations
intentionally, I'd default to 3438". `fm_chip=ym3438|ym2612`, sound only, each seat's own.

- **How.** ymfm's `ym3438` is its `ym2612` with another `generate()` (no DAC ladder), not virtual,
  so the engine's wrapper (`runner/audio/ym2612_ymfm.cpp`, engine fork) keeps a second pointer of
  that type and calls its `generate()`; `ym2612_set_model(0|1)` (in `audio/ym2612.h`; 0, the
  YM2612, by default, so other games using the engine are unchanged) picks it, a change after the
  chip exists making a new one. Each machine's chip copy renames it (`snd2_ym2612_set_model` ...),
  and `snd2_state_init` sets all five before any sounds (the first machine's chip already exists
  then and is made again). A temporary print in the wrapper's init showed all five chips as the
  option says, both ways.
- **Measured** (`XMEN2_WAV`, `players=4`, defaults otherwise), 1 s windows over -60 dBFS: the
  difference of the two renders against the YM2612's, median -14.2 dB (boot.input), -21.7 (scene5),
  -22.9 (scene14), -21.9 (scene36); the largest in quiet passages (-1.3 dB in a window at -40 dBFS,
  the first seconds after a stage warp, the same screen on these three), as crossover distortion is.
- **Checks.** `fm_chip=ym2612,sample_retime=0,sample_smooth=0` gives the old runner's (8ce0374)
  sound byte for byte (scene5, default `music_voices` and `0`); `--state-probe 300:60` gives the
  plain run's sound with the YM3438 (both), and `--state-skip sound` / `snd_music` changes it.
  Netplay, two seats, the host `ym3438`, the guest `ym2612`, `latency=200,jitter=50`: 44 and 40
  rollbacks, the 3,509 digest rows equal (the chips' state is not in the canonical digest).
- **Not done:** nobody has listened to it. The release notes duty is sample_retime's: all three
  change the default sound; `sample_retime=0,sample_smooth=0,fm_chip=ym2612` gives the original.
- **Default `ym2612` since 2026-10-31** (the user: "make the ym26 the default, not the 34"): the
  YM3438 is the option, so `sample_retime=0,sample_smooth=0` gives the original sound.

### fm_filter: a lighter output low-pass (2026-12-23)

`fm_filter=0|1`, sound only, each seat's own, off by default (the console's filter).

- **How.** The engine's wrapper filters the chip's output as the console does (one pole and a zero, 3 dB
  down at 2.8 kHz). `ym2612_set_light_filter(1)` (`audio/ym2612.h`; 0 by default, so other games using
  the engine are unchanged) uses `fm_shadow.cpp`'s one-pole instead (0.90 in + 0.10 previous out: 1.7 dB
  down at 26.6 kHz, half the chip's rate). Each machine's chip copy renames it and `snd2_state_init`
  sets all five, as `fm_chip`. The filter's memory was in the saved state already; nothing is added.
- **Measured** (`XMEN2_WAV`, scene5, `players=4`, 2,400 frames), the whole mix on against off: 0.0 dB
  under 1 kHz, +1.2 at 1-3 kHz, +4.8 at 3-6, +9.8 at 6-12, +16.0 at 12-20 (the original's options:
  within 0.1 dB of the same). Peaks 9,175 on, 9,080 off, of 32,767.
- **Checks**, on the same runs with the default options, with the original's (`music_voices=0,
  sample_retime=0,sample_smooth=0`) and with `fm_chip=ym3438`: off, or not given, is the runner before
  the change byte for byte (sound, 2,400 sync rows, digest rows and picture hashes); on, the sound
  differs and every row and picture is equal. `--state-probe 300:60` with it on gives the plain run's
  sound. A temporary build that filtered one machine at a time: each of the five changes the sound
  alone, none of them gives the sound of off. Netplay, two seats, on at the host and off at the guest,
  `latency=200,jitter=50,loss=1`: 53 rollbacks each, the 3,508 digest rows equal. launcher_check 15/15.
- **Not done:** nobody has listened to it.

### scene42: Cam_TrackBoth with none in play (2026-10-25)

- **The bug**: scene42 (cloneA5) with `players=4` at 30 Hz played differently run to run from sync
  1649 (soundcheck's three failures above), at 84f0dd7 and bada2e6 (12 of 12 and 6 of 6 runs each
  their own row 1649). The first byte to differ is `$FF6B4F`, the low byte of the CloneA5 camera's
  `y` (+$32; the camera at `$FF6B1C`, `track` = Cam_TrackBoth). With three or more players
  Cam_TrackBoth (game/c/16103C.c) took the group's extents from `P34_Extents`, which sets nothing
  when no player is in play. g_PlayersAlive was then 0, not 1, so the function went on and computed
  `x`/`y` from four uninitialized locals: whatever the stack held. The other two callers (0998E6.c,
  0B632E.c) already fell back to the original's players 1-2 code on a 0.
- **Why it stopped showing**: a75623b (state files) maps the game's fiber stack at a fixed place
  (`XM_FIBER_BASE`). The stale bytes became the same every run, but they are still stale: another
  build, or Linux (where the place is only a hint), plays it differently. Netplay between them
  desyncs. HEAD with the stack where the OS puts it (`XMEN2_FIBER_ANYWHERE=1`, new, machine.cpp)
  fails again: 6 of 6 runs differ at 1649. The arena's place (native_rt.cpp) was ruled out (8 of 8
  runs equal with it moved).
- **The fix**: `if (g_opt.players > 2 && P34_Extents(...)) ; else` + the original's code, as the
  other callers do. With none in play the camera reads players 1-2 as the original does.
  NATIVE-only branch: MPW still byte-matches.
- **Measured** (every stage input + boot, `players` 4 and 3, sessions 1, 40, 78, two runs each:
  138 cases):
  - With `XMEN2_FIBER_ANYWHERE=1`: 138 of 138 runs equal, at 30 Hz and with `full_rate_2p=1`.
    Control, the same build without the fix: 135 of 138, the failures exactly scene42 `players=4`
    sessions 1, 40, 78.
  - Placement independent: the fixed build's rows are byte-identical pinned and unpinned (138 of
    138).
  - Against the build before the fix (pinned), the rows differ only where the bug fired: scene14
    `players=3` (from sync 1824) and `players=4` (1849), and scene42 `players=4` (1647). In scene14
    the stale bytes did not depend on the stack's place (equal run to run even unpinned), so only
    this comparison shows it.
  - Other checks:
    - `tools/soundcheck.py`: 276 of 276 cases (was 273); `--only 14,42`: 24 of 24.
    - `mp_inputs.py --check --only 14,42`: both meet M4.
    - `tools/gate.py` (native and handc): pass.
    - A four-seat loopback session of scene42 (`players=4`, session 1, hub, 30 ms / 10 ms jitter /
      2% loss), every seat with `XMEN2_FIBER_ANYWHERE=1`: the four digest files are identical
      (1,909 rows).
- `XMEN2_FIBER_ANYWHERE=1` is the check for this kind of bug: run a case twice and compare the
  game rows. A state file can't be loaded across processes with it set.

### Two players in every level (2026-12-27)

- **Why.** Another port stopped with two players past its first level, and no check had two players there. Here only
  `scenario-options-menu` has two players alive, in SiberiaB1. The stage inputs (`game/mp_inputs`) do play every stage with
  two pads, but against nothing: M4 counts who is in play, and a wrong picture or a wrong hit passed.
- **It was wider than two players.** The frame-synchronous runners play the TAS's pads without its timing, so there it never
  leaves scene 0. All 76 corpus runs' logs (`XMEN2_MP_LOG=1`) show scene 0, the four attract demos' levels (2, 4, 11, 21)
  and menu screens: no other level's rows had been compared as a level, with one player either. Function by function they had (verify, on the timed runner's TAS).
- **The check**: `uv run tools/coopcheck.py OUT` (28 s to 5 min, by the machine's load). 23 starts x 2 seeds: both players
  joined through the select, two minutes of random play on both pads, the port's rows against the recompiled 68000 code's
  (`XMen2SteppedGen`, started at the scene by `XMEN2_FIRST_SCENE=N`, game/xmen2_spec.c). **All equal**: 156,366 rows, 95,125
  of them with both alive, 932 (CloneA5) to 7,210 a stage; no stop.
- **Controls**: pad 2 unplugged, a stop on purpose, and player 2's pad let go for a second in the port alone all fail as they
  should. A planted bug says what it adds: SavageA4_CamUpdate taking the nearer player's x twice when both are alive passes
  all 76 corpus runs (stepped-gen against native) and fails both seeds of stage 32, at sync 1089 and 464.
- **What differed, and why it is not counted**:
  - Addresses of a scene's objects on the stack (AvalonB1, AvalonA3, BaniMazaA2, SavageA4, SpaceA1, CloneA5: `$2C` higher in
    the port, which keeps no frame for Game_Main and Game_SceneLoop: "Game-memory locals whose address is kept"). One player
    has them too. Nothing plays by them. `XMEN2_STACK_FRAMES=44` puts them right for the check only: they are in the digests
    online seats compare, so making it the default belongs with the next `NP_VERSION`.
  - Rows after the last player's death. Boulder_SpawnerTick then drops a rock at whatever d7 held (its C says so), and the
    select after it copies a word the original left on its stack. So rows count up to that death; a stop counts to the end.
  - SavageA4 makes the reference interpret 39-54 instructions: jump table entries at $0B7CF4-$0B7D12 that the
    disassembly's labels lack. They run as the 68000 runs them. To close it: add them in xmen2disasm and sync.
- **Not covered**: a stage's later part when both die early (CloneA5: 15 s a seed), Start (pause) in play, and players 3-4,
  who have no reference.

### Controllers: one pad was players 1 and 2 (v1.0.0, Linux; 2026-10-25)

- **The report**: a tester on Linux with the v1.0.0 package had their one pad as players 1 and 2 at
  character select (Cyclops and Psylocke at once in the Sentinel facility).
- **The cause** (platform/native/host_sdl.cpp): host_open opened every controller present at
  SDL_Init into the next slot. SDL2 also sends `SDL_CONTROLLERDEVICEADDED` for those controllers,
  and host_input opened that device again into the first empty slot: `SDL_GameControllerOpen` on
  an open device returns the same handle, so slot 2 = slot 1. On Windows an XInput pad is often
  found only after SDL_Init, so it was opened once, by the event. `SDL_CONTROLLERDEVICEREMOVED`
  was not handled: an unplugged pad kept its slot, and plugged in again it took another one.
- **The fix**: `pad_add` takes a slot only for a device whose instance ID is in none, and
  `pad_remove` closes and frees the slot of a removed one. Each open and removal is logged
  (`[native] controller N: NAME (instance I)`).
- **The check** (`XMEN2_PAD_SELFTEST=1 XMen2Native.exe`; headless, no ROM): SDL's virtual game
  controllers, attached after SDL_Init and then found by host_open's scan and by the event, as a
  pad plugged in before launch. 7 steps:
  - the pad is in slot 1 only, and its A button reaches player 1 only;
  - unplugged, its slot is free; plugged in again, it is back in slot 1;
  - a second pad takes slot 2;
  - the first unplugged and plugged in again returns to slot 1, slot 2 kept.
  7 of 7 pass. The control (the old slot code) passes 0 of 7: the one pad is in slots 1 and 2,
  and its A button reaches players 1 and 2, as in the report.
- **Netplay version 3** (`NP_VERSION`, for v1.0.1): since v1.0.0 the game with players 3-4 changed
  (enemies choose among all four, player 2's pick avoids 3-4's characters, the camera with none in
  play). A v1.0.0 seat and a v1.0.1 seat now refuse each other at the seal, so they can't play into a
  desync. Loopback sessions on this build: two seats on boot.input (session 3, 30 ms / 10 ms /
  2%), the same Windows against Linux, and four seats on scene42 (`players=4`): every seat's
  digests equal (the Linux seat's file differs only in its line ends).

### Player 2's panel tiles after a player 3-4 joined (2026-10-27)

- **The bug**: in SiberiaB1's opening with `players=3` or `4`, when player 2 joined after a player
  3-4 (boot.input: 1, 3, 4, then 2), player 2's panel tiles (VRAM $FA00-$FBFF, tiles $7D0-) kept the
  "press start" letters of the opening's blink, scrambled into a 4x4 panel, to the end of the run.
  With `players=2` the panel was right. Since f06ba34 a 3-4 player render draws the portrait over
  those tiles, so the screen hid it; VRAM was still wrong.
- **The cause**: HUD_UpdateHealthBars (game/c/006386.c) redraws the panels (HUD_Redraw: player 1's
  art to $FD00, player 2's to $FA00, or the placeholder for one out of play) only when
  `g_PlayersAlive` changed since the last time. With players 3-4 Level_FrameLoop keeps that count to
  the original's 0-2, so with players 1 and 3 in play it was 2 already, and player 2's join left it
  at 2: no redraw. A player 1-2 leaving beside two others missed it the same way.
- **The fix** (native, `g_opt.players > 2`): HUD_Redraw records which of players 1-2 are in play
  (`g_P34HudPanels`, region $02A4: `P34_HudPanelsDrawn`), and HUD_UpdateHealthBars redraws when
  that differs from now too (`P34_HudPanelsChanged`), as the original redraws on every join in a
  two-player game (with its V-blank wait). `players=2` and fewer: unchanged.
- **The check**: the mp counters' `hud_tiles_wrong` (players.cpp): gameplay frames where a player
  1-2 in play has its panel in the sprite table but VRAM's panel tiles aren't its art
  (Art_HUDTiles, player 2's $200 bytes on), with `hud_tiles_wrong_at` `[frame, player, join]` as
  `hud_missing_at`. `hud_panels` couldn't see the bug: it reads the sprite table, not the tiles.
  Phase 7's M4 counts an entry with `join` 0 in any run. boot.input (session 1): the control (the
  old condition) 3,025 frames from player 2's join (runner frame 476) to the end with `players=3`
  and `4`; fixed, 0. With `players=2` 2 entries, both `join` 1 (runner frames 475-476: the panel's
  DMA goes out at the next V-blank, the join frame shown on two sync points at 30 Hz). All 23 stage
  inputs x `players` 2, 3, 4 on the fix: no entry with `join` 0.
- **boot.input remade**: the redraw's V-blank wait at player 2's join moves the rest of a boot.input
  run with `players=3`/`4` a frame, and the old input's walk then lost player 1 at runner frame 1597
  (M4: in play 1566/3449). `mp_inputs.py --only boot` on the fix: walk/0, all four in at 475, in play
  players 4 100%, 87%, 89%, 88%; players 3 100%, 87%, 89%. The scene inputs start past the opening.
- **Netplay version 4** (`NP_VERSION`, for v1.1.0): the game with players 3-4 changed again since
  v1.0.1 (the four-column player select keeps a Start pressed during a flight; this redraw, with its
  V-blank wait), so v1.0.x seats and v1.1.0 seats refuse each other at the seal.
- **v1.1.1 keeps version 4** (2026-10-30): since v1.1.0 only the host side and the picture changed
  (`auto` for high_fps and widescreen, the hotkeys' messages, the ROM finder, high_fps's even
  frames), and the seal carries `auto` resolved (`16:9` / `0`), which v1.1.0 takes. Checked: a
  v1.1.0 package seat and a v1.1.1 seat on loopback `lan`, each one hosting, `boot.input` (3,581
  frames), with no options and with the host's `widescreen_gameplay=1,widescreen=16:9`: equal
  digests, 0 rollbacks.

### The four-player playtest of 2026-10-31 (v1.1.1)

The user played v1.1.1 with `players=4,lives=inf,start_char=magneto,magneto=1,magneto_flight=1,
select_idles=1` (then `full_rate_2p=1`), `high_fps` and `widescreen` `auto` (240 Hz, 16:9), from
SentinelsB1 through the escape. Eight bugs; each below with its cause, fix and check.

- **Player 3 played with player 2's pad** ("2p is taking control of 3p's controls ... related to
  touching the elevator"). A player landing on an object's floor is attached to it
  (Obj_AttachChild stops its own timer) and the carrier's Update runs its riders' Updates
  (Actor_Update 15E7FA, ToxicCan_Update 144AE2). Timer_RunAll enters a player 3-4's context from the
  timer's object, here the carrier's: none, so player 3's frame ran with player 2's globals (pads,
  character, meter, VRAM area). Fix: `P34_Switch` / `P34_SwitchBack` (players34.cpp) run each rider
  in its own context (P34_Index), leaving whichever is active and coming back to it. Game change with
  3+ players: **NP_VERSION 5**. Not reached by the stage inputs (their mp counters equal the old
  runner's on scene3.input), so checked by the user's play only.
- **Player 3 immune to the escape's fire walls** ("wolverine (3p) became immune to the damage from
  the xplosions"). ExplodeFx_ChainHit (13EBB6) takes a player to be an object in slots 0-1 (the
  original's `cmpi.b #2,$15(a4)`); players 3-4's objects are past the pool, so they got hit type $C,
  XPlayer_TakeDamage's bounce: no damage, no cooldown, every frame in the flame. Every damaging chain
  (fire walls, X-Clone impacts, bio-ball puffs, toxic cans) missed them. Fix: a native branch hits
  P34_IS_PLAYER with type 4 in its context (P34_HIT). Check: scene7.input, `players=4`, 3,500
  frames: players 3-4 drawn on 2,964 and 2,947 of 2,964 in-play frames before (never blinking),
  2,853 and 2,859 now (hit blinks), all four still in play. The other `index < 2` player tests
  were swept after the playtest ("The players 3-4 slot sweep" below). Also not faithful: ObjList_ForEachInBox stops at a callback's
  non-zero d0, which after XPlayer_TakeDamage is $FE on the 68000's knockback path; the native void
  call leaves `xm::g_d0` as the last stored-pointer call left it, so which of several players in
  one blast's box are hit on the same frame can differ from the original (left as is).
- **high_fps, three bugs with three or more players** (present.cpp):
  - Marks made while a player 3-4's code ran read its own table's g_SprIndex (P34_Enter swaps it)
    and were taken as main-table slots: main-table sprites took that player's steps, and player 2's
    health bar slid while player 3 moved. Marks now go to the table of the code that runs
    (`present_p34_enter`, from plat_p34_enter), with the owner announced just before the enter.
  - Players 3-4's own tables and the main table's slots 80-159 (drawn by players.cpp) were never
    moved: they stepped at 60 Hz (30) against the interpolated scroll. They are planned like the
    VDP's 80 now (the region's entries moved for the render and put back after it, as VRAM is).
  - Player 2's strip in the players' order is mirrored ($AFE0, P34_HudP2) and wasn't in the HUD
    list (here and widescreen.cpp's, which shifted it with the render camera): the lists ignore the
    flip bits.
  Check: scene3.input `players=4,high_fps=240,widescreen=16:9`, runner frames 600-1400, player 2's
  bar found by template in each in-between picture: off its place in 216 of 2,403 before (up to
  13 px), 2 now (both frame 614, the template caught on a vertical scroll behind the bar's gaps;
  the bar is still there). `present`: 445,140 sprites planned (260,352 before: the main table's
  first 80 only), 99.8% matched as before.
- **16:9 near a level's ends** ("characters vibrate sometimes when near the edge of the screen"):
  widescreen.cpp shifts the VDP's sprites and scroll by the render camera's shift, which changes
  each frame within 40 px of the camera's limits, but anchor steps were the game's places: an
  anchored sprite was off by (1 - a) of the camera's step in each in-between frame. Steps are screen
  places now (each frame's shift kept in the snapshot). Found by reading; not measured in pictures.
- **The player select after a stage**: players 3-4's tables are filled only by Level_FrameLoop and
  were drawn on every screen, so the select showed their last HUD panels and pieces of their
  characters (from tiles holding other art by then); they are drawn only in a level loop that isn't
  the select (`players_p34_tables_shown`). And players_frame_setup put player 2's portrait into any
  4x4 sprite of tile $7D0, which player 3's cursor box is on the select (BOX_TILE + 16): it showed
  player 2's portrait in player 3's colours. It takes the HUD's row (y $132) only. Check: scene7.input
  through the escape's end (runner frames 5,500 and 7,000, the select): before, Cyclops' portrait in
  player 3's box and players 3-4's panels over the lives box; now player 3's box and the lives.
- Gate (`gate.py --mode native`): PASS, TAS 6,000 sync points equal, verify 0 mismatches, 3,047/3,047
  MPW matches.

### The players 3-4 slot sweep (2026-10-31)

The original takes a player to be an object in slots 0-1 (`cmpi.b #2,$15(a4)`, or `move.b
$15(a4),d0` / `cmpi.b #2,d0`); players 3-4's objects are past the pool (`g_P34ObjIndex`), so such
a test takes them for other objects. Every such test in the disassembly (a scan of all 3,621
functions for a load or compare of byte +$15 against 0-3) is in four functions: ExplodeFx_ChainHit
(13EBB6, fixed in the playtest), Seg_GatherNearObj (1F85B6), Seg_CollideObj (1F87B2; its
Trigger and CeilFloor parts are 1F895C / 1F89A4 in the disassembly) and Obj_CollideSegs (1F8B42).
The last three take `IS_PLAYER_OBJ(o)` now (xmen2_players34.h): slots 0-1, or players 3-4's
objects in the native build; the original's expression in the others. What each test did to a
player 3-4, and where it bites:

- **Obj_CollideSegs, 30 passes without a resolution** (1F8B42, `passes > 30`): a player is put back
  at g_CollideSafeX/Y (once per call), others just stop. A player 3-4 stuck in segments wasn't put
  back. Found by random play from each stage start (below): AvalonA3 (scene 14, seed 3), player 4
  at x 333 overran the passes 6 times in 12 frames while falling through the floor (y 801 to 862)
  and was off view 39 frames; now it is put back after the first (1 overrun) and off view 8, drawn
  on 1,795 frames instead of 1,768. Players 1-2 overrun too (scene 8, seed 8, player 1: once, the
  same before and after). The put-back position is one global for all players, written at the end
  of each player's call (`IS_PLAYER_OBJ` there too), so a player can be put back where another one
  was: the original's, between players 1 and 2, kept.
- **Obj_CollideSegs, pushed down while walking** (`c->pushY > 0`): every object skips the
  segment for the call; a player also calls g_SegBlockedHook (an empty function) and sets the
  segment's passFrames to 30. Players 3-4 never set it. The only reader is Seg_GatherNearObj, for
  owned segments (owner not -2): while it is positive a player passes through the segment (no
  contact, so no landing or head bump) and counts it down. Random play hits the push in SentinelsB2
  (scene 7, 3 of 8 seeds, 14 to 26 times, players 3-4 only), always on level segments (owner -2),
  where passFrames has no reader: no change there (the runs' mp counters are equal before and
  after). Neither the stage inputs nor the random play ever met an owned segment with passFrames
  set, for any player: the case (a platform's block, `$1C` from Actor_Activate: the elevators,
  SwampPlatform, Platform1, ToxicCan, Tank, BeamScooter, BanimazaDoor) is fixed by reading only.
- **Seg_GatherNearObj** (1F85B6): that passFrames skip and countdown, as above.
- **Seg_CollideObj** (1F87B2): the `$1D` trigger box (players only), floor `$E` (players only, an
  event contact without a push) and floor `$F` (others only: a player falls through). No level of
  the cartridge has a segment of those types (a decode of all 25 Level_Load lists, FG and BG: the
  types are 1-4, $12-$1C, $21-$24) and no object makes one (Seg_Create / Seg_Setup callers: 1, 3,
  $13, $14, $15, $1C), so these tests never run; fixed for completeness.

How it was checked: a temporary probe (not committed) counted each test's outcome for players 3-4,
players 1-2 and other objects, with a switch for the old tests in the same runner. The 23 stage
inputs (`players=4`) meet none of the tests, for any player (a positive control counted ~6,000
players 3-4 calls of Obj_CollideSegs per stage; no other object calls it there). So random play:
each stage input up to its last Start press, then random holds of each pad (directions and A/B/C,
no Start) for the rest of its length, 8 seeds a stage, 184 runs. Old against new: 183 runs' mp
counters equal, the one that differs is AvalonA3's above. The sweep changes the game with three or
more players; NP_VERSION 5 (d396db9) isn't released yet, so it isn't bumped again.

### What players 1-2 get and players 3-4 didn't (GitHub issue #9, 2026-12-21)

- **Why.** Issue #9 (four players, one controller for all four): "invincible cheat only aplies to
  player 1 and 2". The user: look at it "as a class of problems where we should make sure that if
  people are playing 3 and 4 player, all the things they would expect to apply to all of them and not
  just 1 and 2 player". R11 (c) and the slot sweep had covered the enemies, hazards and the
  floor-segment tests; this sweep is the rest.
- **How it was found.** Every game/c file that names player 2 (`g_Player2`, `g_P2*`) and has no
  players 3-4 handling (`P34_`, `GROUP_`, `IS_PLAYER_OBJ`, `g_opt.players`): 45 of 170. Most need
  nothing: the characters' Inits and Player2_Set* run in a player 3-4's context, so their
  `g_P2VramTile` / `g_P2HasMeter` are theirs; the comments naming "g_Player1 or g_Player2" are
  hooks already called through P34_Each; `other` in XClimber_PlaceAtSafePos is never used; the
  SpaceA1 switch keeps its player in a register nothing reads.
- **Fixed** (natively, all under `g_opt.players > 2` or a loop over no players, so `players=2` is
  unchanged: the gate's TAS trace is equal; the 23 four-player stage inputs, v1.8.0 against the fix,
  have the same [pos] rows every 10 frames and the same mp counters, as none of them meets a change):
  - The pause cheats (Pause_HandleInput, 15C42A): invincibility ($7FFF) and health ($900) for
    players 3-4 with health, the lives codes' 99 for their lives (P34_CheatHealth, P34_CheatLives).
    Checked: `players=3`, player 1 enters the invincibility code and applies it: players 1-3 at
    32767; the health code: all three at 2304 ($900). The [pos] diagnostic (XMEN2_MP_POS) now prints
    each player's health (hp, the object's +$68) and g_FrameCounter (fc, still while paused).
  - **The pause's end.** A player 3-4 can pause (Pause_Check) but only players 1-2's Start ended it:
    with players 1-2 out, a pause by player 3 or 4 never ended. Pause_HandleInput takes a player 3-4
    with health whose Start is latched (P34_StartLatched), and Pause_Loop drops their latched
    buttons as it does pads 1-2's (else the Start that paused would end it at once). Checked: player 3
    pauses, presses Start again, then player 1 holds Right: v1.8.0's player 1 never moves (still
    paused), the fix's walks 280 px.
  - **The camera with players 1-2 out** (Cam_DefaultUpdate, 161816): `g_CamActive` was "player 1 or
    2 alive", so with only players 3-4 left the default camera stopped (SpaceA1's own camera had the
    players 3-4 test since M4; the default one never did). Checked: the stage inputs with pads 1-2
    idle from frame 700 (players 1-2 killed, players 3-4 play on): scene 7 has 3,540 frames of only
    players 3-4; the camera moved in 1 of 354 sampled rows on v1.8.0, 48 with the fix, and settles on
    them (x 3306 -> 3365). The other 22 inputs never get there (players 3-4 die first, or nobody does).
  - The camera's look up/down clamps (Cam_ClampLookToPlayers, Cam_StepLookDown/Up) keep players 3-4
    in the dead zone too.
  - Beast's upward swipe (Beast_StateUpAttack) throws any other player standing on him (players 3-4
    in their context), not only player 1 or 2.
  - Cyclops_ResetBeams (a scene's end) ends a player 3-4 Cyclops's beam and clears g_P34BeamTable.
  - SpaceB1's and CloneA5's camera starts: "both players alive" is "two or more in play" (P34_InPlay).
  - **SiberiaB1's opening** (SiberiaB1_FrameHook, 0FCCAE; the user, the same day: "fix any other actual
    bugs you identified"): when player 2 joins, the opening music (sounds $27-$2F) stops and the stage
    music starts again for the players; a player 3-4 joining first got neither, so the opening went
    on. Now a player 3-4 in play does the same. R11's sweep had left it ("player 2 is in play whenever
    3-4 are", below): not in the opening, where each pad joins on its own Start (boot.input joins
    1, 3, 4, then 2: `alive 5` at frame 425). Checked: boot.input `players=4`, the notes logged
    (XMEN2_KEYON_LOG): the opening's song $2F played to frame 1478 before, not at all after (stopped
    at player 3's join, as at player 2's); soundcheck `--only boot` 4 of 4 ok.
    **That first fix shut the others out** (found by phase 7's M4 the same evening, never released):
    the opening is also the join window (Player2_StartLife and P34_StartLife do nothing outside it),
    and player 2's join ends it, so the first player 3-4 to join ended it for everyone: boot.input
    `players=4` had players 2 and 4 never in play (in_play 3449, 0, 3055, 0). My check had read the
    notes but not who was in play. Now, with players 3-4, each join restarts the stage music for the
    players in play (P34_IntroNewJoin, g_P34IntroJoined, 0 at SiberiaB1_PreLoad), and the opening
    ends only once every player is in (P34_IntroAllIn) or player 1 is past x $360, as before.
    Checked: boot.input in_play `players=4` 3449, 3005, 3055, 3030 and `players=3` 3449, 3005, 3055
    (as before the first fix); `players=2` rows equal; soundcheck `--only boot --players 4,3` 8 of 8.
- **Left as they are** (the user's call or no effect):
  - The friendly-fire cheat (Player2_MakeHostile: player 2 moves to the enemy hit lists, palette
    line 3) needs a rule for four players (everyone against everyone doesn't fit the two-sided hit
    lists; teams would). Not built. The user, the same day: "I don't want to support friendly fire
    as yet" (a hidden flag for testing at most, never in a release); the original's cheat stays as
    it is (player 2 against the others).
  - Pause_LinkSprites (the pause's sprite list ends after players 1-2's): players 3-4 are drawn from
    their own tables, so nothing to change.
- **full_rate_2p = auto** (the user, the same day, on #9's slowdown: "have full rate 2 player
  defaulting on"). The original halves the frame rate whenever two (with players 3-4: two or more)
  are in. `auto`, the new default, is on in a played run and off with no window, as `high_fps` and
  `widescreen`, so every headless check still plays the original (phase 6 E2's P6_AUTO takes it in
  xmen2disasm). Online the host's resolved value is sealed (options_set_played runs before the window
  opens, so the log's options line and the seal have it). Checked: a played run (SDL dummy video)
  logs `"full_rate_2p": "1"`, `full_rate_2p=0` gives 0, a headless run 0; launcher_check's play case
  plans 1 and writes nothing to xmen2.ini (only changed options are). NP_VERSION 8.

### Players 3-4 in the game's draw order (2026-12-21)

- **Before.** Players 3-4's sprites (them, their shots, their effects) are written into tables of their
  own (their tiles are player 2's by number: P34_Enter), and the renderer drew those tables after
  everything else, behind every sprite of the main table: behind the enemies, the enemies' shots and
  players 1-2. The original puts a player in front of the ordinary enemies (DrawList_Add's key: players
  1 / 2 in the low bits, other objects 3 unless flagged in front, 0), and players 3-4 run player 2's
  code, so their place is player 2's. The user, on Psylocke's psi flicker drawn behind the enemy it
  stunned: "Would it be a better result to do a different layering approach here across the board".
  Not an option: the user, on seeing the before/after frames, "this should be the default since we're
  just fixing an issue" (players 3-4 aren't in the original, so their old order was the port's).
- **Now.** Each run of sprites a player 3-4 writes in its context (a batch, P34SprBatch) records the
  main table's g_SprIndex when it began (players34.cpp batch_open / batch_close, between
  P34_SprBeginFrame and P34_SprEndFrame; up to 128 a frame, a batch that only continues the last joins
  it). The VDP model says which sprite drew each pixel (the engine's GVDPSpriteLayer.order, its link
  position), and players.cpp host_sprites draws each batch in front of the main sprites written after
  its start and behind those written before, never over an earlier batch: the order one table would
  have had. The batches are in the region (in snapshots and the digest), and present.cpp's frames in
  between copy them with the tables (P34_TABLES_HI). Players 3-4's HUD panels stay in front of all.
- **Checked.** gate.py native (pccheck 3164/3164, MPW 3047/3047, the TAS's 6000 sync points, verify 0
  mismatches); CloneA1 (scene 38), the build before against this one: `players=2` all 1,200 frames
  equal; `players=3` 526 of 1,200 differ, `players=4` 1,096 of 1,200: players 3-4 now in front of the
  enemies they overlap and of their hits on them (Psylocke's kick and psi flicker in front of the
  stunned BIOSENTINEL), behind player 1 as in the original's order; a 4-seat hub session (scene 38,
  lossy link) ended with equal digests. The engine's vdp_host_sprite_test checks the positions.

### A seat that leaves (a RecompLauncher report's log, 2026-12-21)

- **The log** (report of 2026-12-05, v1.7.0, Linux, the host of a two-player LAN-code session, 27
  minutes): healthy throughout (speed 100%, 7 late frames, rtt 21 ms; the guest's lead crept from 2
  to 4 ticks, one tick per ~15 minutes of clock drift). At the end the guest stopped sending on the
  player select; the host predicted 9 ticks, froze (`pcap FREEZE`, frame 96637, ~1613 s), and about
  9 s later it was aborted from outside (`[crash] signal 6` at 1621.4 s, in poll; nothing in the
  game calls abort: most likely the desktop's not-responding handling, or the player). One `RB chain stall ... ADVISORY` at tick 56351 (the
  seats' confirmed digests differed once, unresolved for 300 ms, not acted on); no other sign of a
  desync in the remaining 11 minutes. Not followed up: whether v1.8.0's recomp-net update (NP 7)
  changes it is unknown (one line, no guest log).
- **The cause**: nothing ended a played session when a peer went. A played seat sent no BYE when
  it quit (only the harness's drain sends one), and netplay_run never asked recomp-net whether a peer
  was still there (`rnet_session_peer_slot_disconnected`), so the host held its last frame forever,
  and while held its window wasn't pumped (not responding). Reproduced on v1.8.0: two headless seats,
  the guest killed by PID at 20 s: the host still frozen 90 s later.
- **The fix** (netplay.cpp): a played seat sends BYE at exit (np_bye); check_peers (4 times a
  second) ends the session on a peer's BYE ("player N left the game", exit 0) or 15 s with nothing
  from it (recomp-net's floor: "lost the connection to player N", exit 9), with a message box when
  played; the harness's drain BYEs are ignored there (its own end). A played seat held over 2 s shows
  the waiting screen (host_wait_screen: the window answers, Esc or close quits).
  XMEN2_NP_QUIT_TICK=N makes a played seat quit at live tick N (testing). Checked: headless, the
  guest killed: the host ends 15.2 s later (exit 9); played (SDL dummy video), the guest quitting at
  tick 600: the host ends 0.2 s later with "Online play stopped: player 2 left the game"; the guest
  killed: 15.2 s, "lost the connection". The harness's sessions (2 seats lan, 60 ms, 2% loss; 4
  seats hub, players=4 at Apocalypse, 40 ms, 1% loss) end as before, every seat's digest equal.
### A player 3-4 Magneto's globe in player 2's tiles (issue #9, 2026-12-21)

Reported: "sometimes when using gambit and magneto gambit powers change colors to those of magneto"
(four players). Cause: Magneto's ground shot gives its globe the last 7 tiles of his own VRAM area
(Magneto_FireShot, 1CE22C.c: `spr.tileBase + g_PlayerTiles - 7`), and a player 3-4 has player 2's
tile numbers. The globe is a static of its own (g_MagneticGlobObj, MagneticGlob_New 157C5C.c), not
an object of the table, so Obj_FindFreeSlot's P34_TagNew never saw it: it ran and drew out of its
thrower's context and its frames were uploaded into player 2's real tiles. A player 2 Gambit keeps
his card frames there (Gambit_Init 1D029E.c: the last 13 tiles, preloaded once), so from the first
globe on, his cards showed the globe's art until his next Init. Any other player 2 got the same 7
tiles overwritten until its next frame upload. The original two-player game can't do it (each
player's globe goes in its own area); the air shot's tiles are the fixed $7BE, outside both.

- **Fix**: P34_Index takes the globe as g_P34GlobOwner's (set in MagneticGlob_New to the player whose
  code runs, 0 for players 1-2, the boss and the clone), so it runs, draws and uploads in its
  thrower's context: its tiles go to that player's own (s_chr), its sprite to that player's table
  (drawn behind the main table's, as every player 3-4 shot). NP_VERSION 8.
- **Checked** (scene 1, `players=4,magneto=1,lives=inf`, everyone pressing Up+A then Up+B, VRAM from
  `XMEN2_SYNC_DUMP` every second frame of the stage): Gambit's 13 card tiles in VRAM changed 32 times
  with Gambit player 2 and Magneto player 3, 32 with Magneto player 4, 0 after the fix; player 2's
  last 13 (Cyclops) changed 28 times with Gambit 3 / Magneto 4, 0 after, 0 with no Magneto at all.
  Controls equal byte for byte before and after (frames and dumps): two players (Magneto 1 / Gambit
  2), four players with Magneto 1 or 2. The frames show player 2's cards in the globe's art before
  and as cards after; the globe itself looks the same.
- The flux bomb is a static too (g_FluxBombObj) but draws the shared g_FluxBombSpr in the common
  tiles: no change.
- **Psylocke's psi flicker, the same class** (2026-12-21): BioNpc_DrawStunned (114B2E.c, a stunned
  enemy's draw, main context) draws g_PsylockeFxSpr, whose tiles are the last 16 of her area by
  number: a player 3-4 Psylocke's flicker came from player 2's real tiles (with a player 2 Cyclops in
  CloneA1: nothing at all). Now drawn in her context when the sprite is a player 3-4's (P34_Switch),
  from her own tiles, behind the main table as every player 3-4 sprite (so the stunned body hides
  the part over it; the original draws it in front). Checked: scene 38 (CloneA1) `players=3`,
  Beast / Cyclops / Psylocke walking and striking (Psylocke's ground A, hit type $D/$F): a stunned
  BIOSENTINEL in sync dumps 1111-1117 (a draw node with $114B2E); frames 1000-2400 against the
  build before: only the 15 frames of the stun differ (the flicker drawn around it), and with
  Psylocke player 2 (the original's path) all 1,400 frames equal.
- **The sweep for the class** (the user: "a broader class fix of drawing effects in the context of
  the owning player?"): objects a player 3-4 makes are tagged (P34_TagNew) and run and draw in its
  context, so what can escape is (a) a static object outside the table, (b) a player's sprite or
  tile numbers drawn by someone else's code. Every use of g_P1VramTile / g_P2VramTile /
  g_PlayerTiles in game/c is a character's Init (run in its context) or the scene's VRAM layout;
  the player sprites kept beside the main one (Beast's waveSpr, Gambit's cardTile, Psylocke's
  fxSpr) are read only by their owner's code and its tagged objects, except fxSpr through
  g_PsylockeFxSpr (fixed above); the statics (g_MagneticGlobObj, fixed; g_FluxBombObj,
  g_FluxBombSpr, g_HitSparkSpr: the common tiles; g_WaterSplashSpr: swapped with player 2's
  splash) need nothing more.

### Ideas, not scheduled: costumes, duplicates, more players, own cameras (2026-10-27)

Research and mock-ups only, no code. Costumes wait on the user: the palettes are the user's to
design (a human task, kept off the backlog until then). The other three follow from it.

- **Costumes (palette swaps)**, Streets of Rage 4 style: after Start confirms a character on the
  select, its column becomes a colour step; Left/Right changes the costume with the figure recoloured
  live, Start locks it ("READY"). Layout chosen by the user (mock-up B): "COLOR" over a row of
  two-tone swatches (top: the costume's main colour, bottom: its second), the pick boxed in the
  player's colour; six 5 px swatches 2 px apart fill the 40 px of "COLOR"'s five cells, so the column
  keeps the original's width. Rejected: "< 3 >" under the figure, arrows beside it (with four columns
  they touch the next figure). The select runs after every death, so a player's last pick should be
  kept and be one press.
- **Every hero and the HUD share palette line 1** (`Scene_PostLoadVram`, game/c/006B64.c:
  `Pal_SceneDefaultLine1`; the select screen's line 1 is the same), so a costume can't be CRAM: it is
  a whole replacement line for one player's sprites, applied at render time (as R6a's portraits are),
  players 1-2 told apart by the draw list's owner marks, players 3-4 already drawn by the host. Fades
  and flashes change line 1 (Pal_ApplyFade, `Nightcrawler_FlashPalette`, hurt flashes), so the
  player's line must be derived from the current line 1 against the base each frame. The pick is pad
  input, so it is game state online (snapshot; digest as the region's).
- **Line 1's groups** (Genesis 3-bit r, g, b): 2-5, 7 a blue ramp dark to light; 6 grey, 8 white;
  9-11 reds; 12-14 tan, orange, yellow; 15 skin. What each paints, per character (select figures and
  in-game sprites agree):

  | Character | blue 2-5, 7 | reds 9-11 | tans 12-14 | fixed |
  |---|---|---|---|---|
  | Cyclops | suit | visor | straps, trunks, boots | 15 face |
  | Wolverine | blue panels, mask | belt | yellow suit | claws (6, 8) |
  | Gambit | bodysuit | chest armour, eyes | coat **and staff** | 15 face |
  | Beast | fur | trunks | - | |
  | Nightcrawler | skin **and suit** | suit panels | - | gloves, boots (6, 8) |
  | Psylocke | suit **and hair** | sash | 12-13 skin shading | 15 skin |
  | Magneto | cape, dark parts | armour | - | |

  So any colours can go in a group (5 + 3 + 3 steps), but a group's parts change together (bold
  above): Psylocke's hair always matches her suit, Nightcrawler's skin his suit, Gambit's staff his
  coat. Splitting them means repainting the sprite art in every frame. Psylocke's 12-13 are skin, so
  her tans stay.
- **The mock-ups** (six costumes per character on the select figure and the in-game sprite, layout B
  with four players picking): composited from runner shots. A player's own pixels come from the RAM
  sprite table ($FFE226 with one or two players) drawn from `XMEN2_SYNC_DUMP`'s .ram/.vram, the
  palette-1 entries whose tile is in g_P1VramTile..+g_PlayerTiles ($FFC64E, $FFC64A); the sync point
  is the one whose pixels agree with the shot (96-99% on scene 1; the rest is foreground in front).
  SiberiaB1 is a poor backdrop: its snow covers the sprites and shares colours with line 1. The select
  font is VRAM tile $5A0 + ASCII in five banks (bank 1: value 8 a player's dark colour, 9 its light);
  it has `<`, `>`, `/` and the digits.
- **Duplicate characters** (with costumes, two players on one character in different costumes; the
  picker would refuse a costume already taken on that character). Besides the unique-character rule
  (FREE_CHAR, Player2_StartLife and P34_Player2Pick), the original keeps one of some things per
  character, as only one could ever play: Gambit's three cards (g_GambitCards), Magneto's one flux
  bomb (g_FluxBombObj) and one magnetic globe (g_MagneticGlobObj), Cyclops' beam flicker splice
  (g_BeamFlickerPending and on, $FFE98E-$FFE99B; players 3-4 have g_P34BeamTable), Psylocke's psi
  sprite (g_PsylockeFxSpr). Each
  needs a copy per player. Two players on one character play its part song once (music_voices).
- **Up to six players, seven with Magneto** (one per character). The players 3-4 design (player 2's
  globals swapped in, P34_Enter) extends to more, but much of it is sized for two extra: the region's
  layout (xmen2_players34.h), pads (input scripts take four columns; SDL slots; netplay's pad
  packing), the LAN hub's four seats, the object pool's two extra slots, R9's second sound machine
  (voices $B/$C), the phase 7 checks. Layout work: seven select columns (~45 px each fits; the text is
  tight in 40 cells) and seven HUD panels in 320 px (a compact panel).
- **Each seat's own camera online** (research). The camera is game state: spawning and despawning
  (Actor_SpawnRecInView / OutOfView, 1FA124.c), activation (Actor_InActivateWindow, 15DE1E.c), 177
  files reading g_CameraX/Y (waits for "on screen", aiming, boss states that advance on the camera),
  the tether, the stage cameras (arenas, CloneA5, SpaceA1, scripted pans). Draw code changes game
  state (YoyoAcolyte_Draw deals damage, SavageBigBio_Draw hit tests), so the draw pass can't run again
  for another view; sprite tiles are a bump allocation up to g_VramTileLimit ($700). Collision reads
  the RAM block map (Tile_TestAt, g_FgBlockMap), not VRAM, so a host renderer could draw any view's
  planes from RAM. Three levels: (A) each view slides ~90 px within the shared active window (R8's
  render shift, plus y): cheap; (B) the shared camera takes the group's bounding box, the tether
  loosens (~2 screens), each seat draws its own 320x224 (planes from the block maps, wider sprite
  clipping, the tile budget, parallax per view): sealed, a gameplay change, and the same work gives
  local split screen; (C) truly free: an active window per player and every camera-reading state
  redefined, a redesign of the game's world model. B is the sensible target.

### Ideas, not scheduled: a native sound driver (2026-11-18)

A feasibility study only, no code; the user's ruling: "not pursuing this for now, just something
we can consider in the future". The question: XMen2Native has no 68000, but its sound still runs
the cartridge's Z80 program on an emulated Z80 (superzazu, machine.cpp). Could the driver be C?
The YM2612 and PSG models stay either way: the music is FM patches, and a synth that plays them as
written is a model of the chip.

- **The driver is GEMS 2.8** (xmen2disasm P7-kickoff.md section 3): 6,247 bytes of Z80 code, ROM
  $1FE66C-$1FFED2 (`Snd_Z80Driver`, still an undisassembled blob), copied to Z80 RAM by
  Z80_LoadDriver. P7 already decoded the command dispatch ($0537), song start ($0BB6), the 16
  track slots ($1B80), the variables ($1B22), the one tempo ($0885) and the per-note voice
  allocator ($17BF/$1822), from a throwaway linear disassembly that is not in the repo.
- **The interface is narrow.** 13 game C files touch the Z80, all low-level (Snd_*, Z80_*,
  EntryPoint), through Z80 RAM cells (the command ring $1B40 with its write index $36, the hold
  flag $1B20, the busy flag $1B21, the variables $1B22+n) and the bus and reset lines, every one
  already behind the platform API (`plat_z80_ram_read8/write8`, `plat_z80_busreq_*`,
  `plat_z80_reset_*`). A C driver can stand behind that API with no change to the game's C.
- **The game reads the driver back in one place that matters**: BroodClaw_StateWaitMusic
  (09B45E.c) waits for variable $13, which the song sets. The other reads are the ring index (the
  game's own write) and the busy flag (it only decides how long Z80_DriverPause waits).
- **The risk: tick timing.** The driver counts tempo by spinning on YM2612 timer A and times its
  DAC samples with Z80 loops. Phase 2 needed the Z80's cycles and the YM sample grid exact (above:
  "timer A ticked once more in the reference across a frame end"), so which frame a tick lands in
  depends on Z80 timing. A C driver counting timer A overflows per frame will sometimes disagree
  at a frame end, and on the Brood cue that changes game state (not allowed with options off).
  Ways out, cheapest first: count overflows and measure the disagreements over the corpus; charge
  the C the Z80 cycles of each path (like the generated 68000's `XI(addr, cycles)`), exact but
  not clean C; or keep an exact timing model only for the idle spin, around the ticks.
- **The digest** (canonical: Z80 RAM, Z80 registers, YM timers) would be redefined: an
  `NP_VERSION` bump, routine.
- **What it would give**: `music_voices` simpler (today four whole driver copies run: the game's,
  players 3-4's (R9), music and parts, each Z80 + GEMS + YM2612 + PSG, each sent every command and
  muting what it shouldn't play; a C driver is a struct, so one sequencer could give voices out
  across several chips, which stay one per 6 FM voices); per-voice control (stems, per-player part
  volumes, voice-steal counts read directly, where capture now filters with `XMEN2_STEM`); no
  emulated processor in the native build at all; room for options such as the GEMS sequences
  (MIDI-derived) on other instruments. With options off it sounds the same and runs no faster:
  no player-facing change by default.
- **The path, if taken**: (1) disassemble the driver in xmen2disasm, with a Z80 decoder in its
  tools (the engine's `z80-recomp-core` has one); (2) optionally the engine's experimental Z80
  static recompiler as a phase-2-like step (segagenesisrecomp docs/Z80_STATIC_RECOMP.md: still
  one emulated instruction at a time, byte-identical audio in Sonic 1-3, S3K and Rocket Knight);
  (3) the driver by hand in C (sequencer and commands, voice allocator, FM/PSG patches and
  envelopes, sample streaming, the 68000 command protocol); (4) a side-by-side check: the Z80
  driver and the C driver fed the same commands every frame, their state (variables, track
  slots, voice tables) and chip writes (order and values) compared over all 256 songs and the
  corpus, plus `soundcheck.py` and the phase 5-7 gates; (5) four instances, savestate sections
  (with M2's negative control), digest fields. Per frame the writes can be checked exactly;
  within a frame they land at other moments without Z80 timing (fractions of a millisecond;
  `sample_retime`, on by default, already moves samples more), a criterion to settle first.
  Estimate, unmeasured: one to two weeks of agent work. Step 1 is the cheap first commitment.
- **References**: ValleyBell's gems2mid (MidiConverters on GitHub) reads GEMS 2.8 sequences and
  names X-Men 2 as a game that starts songs from inside songs; realmonster/GEMS (research, stale).
  The original GEMS SDK's Z80 source circulates, but it is Sega's development kit and not a
  source for this project: work from the cartridge's own code, as for the 68000.

## The launcher (GitHub issue #1, 2026-11-18)

- **What it is.** `platform/native/launcher.cpp`: a start window for players who won't use the
  command line (the issue: "Nobody wants to play around with the console to play online"). The
  user widened it from a multiplayer GUI to the general front door: the ROM, every option, online
  play. Default on; "Show this launcher when the game starts" (xmen2.ini `[launcher] show = 0`)
  turns it off, `--launcher` brings it back, `--no-launcher` skips it once.
- **When it shows** (main.cpp): a played start (no `--benchmark`) with no ROM, no `--netplay` and
  no `--input-script` on the command line, unless `[launcher] show = 0`; `--launcher` always
  (except headless). Every harness, trace and scripted run passes a ROM or `--benchmark`, so none
  sees it; a drag-and-drop of the ROM onto the program skips it too.
- **It only produces what the command line does.** Options go to `[options]` (options.cpp
  `options_save`, the values not at their defaults, table order; the rest of the file kept),
  online play to the same `--netplay` arguments, fed through `netplay_arg` before the game starts.
  Host: `lan` for 2, `hub` for 3-4 (and the `players` option raised to the seat count), `--seat 0
  --bind 0.0.0.0:PORT`; join: `--seat S --bind 0.0.0.0:PORT+S --peer HOST[:7000]`; ICE (2 players):
  `--ice-signal-dir`. `[netplay]` remembers the last online settings. The game never knows it ran.
- **Chosen from mock-ups** (the user, 2026-11-18): our own Dear ImGui launcher over the shared
  recomp-ui (its lobby-server netplay and two-player waiting room don't fit R8's 2-4 seats over
  lan/hub/ice, and its settings standard would split the options table); layout A (tabs: Play,
  Options, Online) over a sidebar; theme "Cerebro" (6 of 10): the Cerebro screen's bezel colours
  ($575777/$777792/$313157, sampled from frames the runner renders), its green lights, yellow
  title. The mock-up tool and sheets were scratch (build/launcher-mock), not kept.
- **Options shown** from options.cpp's table through launcher.cpp's own labels, groups (Picture,
  Sound, Gameplay, Cheats) and help text; an option without an entry there still appears, under
  "Other" with options.cpp's description. Values from the file the table doesn't list (lives=37)
  are kept and shown. Picture and sound say "each player's own" online, the rest "the host's".
- **Addresses** for the host to give out: this PC's IPv4 addresses (GetAdaptersAddresses /
  getifaddrs), virtual adapters (Hyper-V/WSL, VirtualBox, VMware, Docker) left out, 100.64.0.0/10
  labelled as a VPN (Tailscale's range). The public address isn't asked of any outside service:
  the page says to look it up.
- **"Changed from the cartridge"** (the Play page's list and the Options page's `*`; the user,
  2026-11-18: the defaults aren't the cartridge, "the default already may have some changed"): each
  option against the cartridge's own setting (`shown_table`'s `cart`: widescreen and high_fps 0,
  music_voices 0, sample_retime and sample_smooth 0; else the default), `auto` as it comes out on
  this display (options_detect_display's rule, from SDL's desktop mode: on a 4:3 60 Hz display it is
  the cartridge's). Two buttons: "Reset to the defaults" and "Everything as the cartridge".
- **Sharp on scaled displays** (the user's first look: "the text looks low res"; this machine's
  display is 3840x2160 at 250%, so the DPI-unaware window was stretched 2.5x). The launcher's thread
  is per-monitor DPI aware while it runs (SetThreadDpiAwarenessContext, Windows 10 1607+), its
  sizes and fonts scaled by the display's DPI / 96 (ImGui `FontScaleDpi`: glyphs drawn at the real
  size), and it quits its own SDL video at the end and restores the thread's mode, so the game's
  window opens DPI-unaware as before: launcher then game on this display, the game still reports
  `display 1536x864` (the 250% logical size). Linux: scale 1; `XMEN2_LAUNCHER_SCALE` overrides
  (tests, a high-DPI X11).
- **No console window from Explorer** (the user: "a terminal window pops up with [launcher]
  display ..."): XMen2Native is a console program (its output is the command line's and the
  harness's), so a double-click got a console of its own, which every version had, holding only log
  lines. A played run that is the only process on its console (`GetConsoleProcessList` = 1: a
  double-click; a terminal or a script shares theirs) calls FreeConsole (host_sdl.cpp
  `host_detach_lone_console`): the window shows for a moment and goes; output into pipes is
  unaffected (launcher_check 7/7 after it). What a player must know comes as message boxes: the ROM
  errors as before, and now a played netplay session's failures (netplay.cpp `np_tell`: no session
  after 60 s, a refused match, the rest). `XMEN2_NO_MESSAGEBOX=1` prints them instead (tests): a
  guest with no host gives "No other player connected within a minute ..." and exit 6. A GUI-subsystem
  build would hide the window completely, but costs the command line its output.
- **A played session waits as long as it takes** (the user, 2026-11-18: "why are we killing the
  online play if nobody connects in 60 seconds? seems excessive"). The 60 s limit in seal_exchange
  came from phase 7's harness (seats started together; a stuck test must end), and while it waited
  the window pumped no events (black, "Not responding", no way to close it). Now a played session
  (netplay_run(0)) has no limit and draws a waiting screen every 33 ms (host_sdl.cpp
  `host_wait_screen`, the OSD font: "WAITING FOR THE OTHER PLAYERS" / "WAITING FOR THE HOST", the
  port or the host's address, the time waited, "ESC OR CLOSE THE WINDOW TO STOP"); Esc or closing
  quits (exit 0). `--benchmark` runs keep the 60 s (np_fail, exit 6). Testing: `XMEN2_WAIT_QUIT_MS=N`
  (a close after N ms), `XMEN2_WAIT_SHOT=FILE` (the screen as a BMP).
- **Seats are typed by hand** (the host tells each guest theirs) with a direct address, as the
  netplay contract needs. Join codes (below) hand them out in the launchers, before either game
  starts, so the netplay contract is unchanged.
- **Dependencies:** Dear ImGui v1.92.9b (MIT) vendored in `platform/native/external/imgui`
  (core + SDL2 and SDL_Renderer backends, unmodified); Karla (OFL 1.1) and Roboto Medium (Apache
  2.0) in `platform/native/external/fonts`, built into the program by native.cmake at configure
  time (`launcher_fonts.h`); their licenses go into the packages' LICENSES/. Windows links
  iphlpapi. Its own SDL window and renderer, closed (no SDL_Quit) before the game's opens.
- **Checked:** `tools/launcher_check.py OUT` (headless: SDL's dummy video driver,
  `XMEN2_LAUNCHER_TEST` scripts, `XMEN2_LAUNCHER_DRYRUN` plans): play (options saved, the plan's
  options), host 4 (hub, players=4), join (lan, the default port added), a wrong ROM (no plan,
  nothing written), show = 0 (the next start plays from `[rom]` without it), `--launcher`, and
  `--benchmark` never showing it: 7/7, with screenshots of the pages. Not checked by a person yet:
  the window on a real desktop, mouse, keyboard and controller navigation, Browse.

### Join codes (2026-11-18)

- **Why.** RecompLauncher reports asked for online play without the command line and IP addresses
  ("an option to just 'Join by code' instead of relying only on IP address"). The user ruled out
  any server of the project's ("I'd absolutely not be hosting a server myself, I don't want to be
  responsible for running it forever"; P7 R8: "No lobby server") and kept the current approach,
  "as seamless as possible for someone to host and someone to join". Other ports with codes
  (Dolphin's traversal server, sm64coopdx's CoopNet, Ship of Harkinian's Anchor) all run a server;
  a code with none can only hold the host's addresses. It can't get through a router that won't
  open the port: that case still needs a VPN or a forwarded port, and the launcher says so.
- **The flow** (launcher.cpp, room.cpp, joincode.cpp; the Connection menu's default, "With a join
  code"): the host's GET A CODE opens a room on the game's port: the engine's RNetHostPort
  (recomp-net host_relay.h) asks the router (UPnP IGD 2.5 s, then NAT-PMP, then STUN for the
  public address), the socket is then the room's. The code holds the public address and this PC's
  own (its network's first, then a VPN's; at most 4). A joiner pastes it (or types an address),
  sends JOIN to every address every 250 ms and takes the host where the first answer came from (a
  nearer kind within 0.3 s wins: network, VPN, internet). The host hands out seats in arrival order,
  closing up when one leaves (LEAVE, or 5 s unheard); its START NOW, or a second after every seat
  is taken, sends GO (seat, seats) for 0.8 s, then both launchers hand their games the same
  `--netplay lan|hub` arguments as before (a joiner binds port+seat and dials the host's answering
  address). A joiner's game knocks (HELLO every 100 ms) until the host's binds, so the order of
  the hand-off doesn't matter. The wire is text, `XM2ROOM1 JOIN|SEAT|FULL|VER|BYE|GO|LEAVE` (room.h);
  a JOIN carries NP_VERSION, and a host of another version answers VER, so a mismatch is said
  before any game starts.
- **The code** (joincode.h): Crockford base32 behind "XM2-", in fours: a header (format, port 7000
  or one port or a port each, the count), each address's form (192.168.a.b in 2 bytes, 10.a.b.c and
  100.64/10 in 3, others 4), CRC-8, and the spare bits zero; a mistyped code is refused with a
  reason. A public address and a home network's at port 7000: 15 characters.
- **The router.** The forward is the engine's: a 2-hour lease (UPnP NewLeaseDuration 7200, NAT-PMP
  lifetime 7200), described as "Retro netplay host", left for the game when the room starts and
  never renewed, so it lapses by itself; nothing removes it earlier (the room's socket isn't
  RNetHostPort's after discovery). A forward whose router reports a private outside address
  (another router or the provider's NAT in front) is said to reach only the network and VPN
  players. `XMen2Native --router-check [PORT]` runs the host's discovery once, prints one JSON line
  (how, public, forwarded, behind_another_nat) and removes the forward (rnet_host_port_unmap_release).
  Checked on one home router: no UPnP answer in 2.5 s, NAT-PMP forwarded UDP 7000 0.2 s later, a
  public outside address; removed after.
- **Checked** (`tools/launcher_check.py`, now 12 cases): code 2 (host lan seat 0, joiner seat 1
  dialing the host; the code and `[netplay] code` saved), code 4 started by START NOW with two
  joined (hub, 3 seats, seats 1 and 2 in arrival order, players=3), three mistyped codes (a middle
  character, the spare bits, one character short) refused at once, another version refused
  (`XMEN2_ROOM_VERSION` stands in for it), and the hand-off: two launchers go on into their games,
  which both print `[netplay] seat I of 2 (lan), sealed`. Every case runs with
  `RNET_HOST_RELAY_NO_ROUTER=1` and `XMEN2_ROOM_BIND=127.0.0.1` (the rooms and the code-mode games
  on loopback, no router or STUN server asked, no firewall question on the desktop). Not checked:
  two PCs, a session across the internet, a router that answers UPnP.
- **Lesson:** the old host case pressed HOST with no connection named, so when join codes became the
  default it hosted for real for 2 minutes and may have asked this machine's router to forward a
  port. A test harness for code that can reach outside the machine sets the switches that stop it
  for every case, not per case (launcher_check's NO_ROUTER).

### Controls (2026-11-18)

- **Why.** A RecompLauncher report: "no ... options to modify the controls". The user: "add in
  control remapping options ... intuitive and fully featured (some obvious ones being: select input
  device, remap working for both controllers and keyboard, try and support a broad range of
  controllers within reason)". Until then host_sdl.cpp had one fixed map (README "Play").
- **Shape** (`platform/native/controls.cpp`, the launcher's Controls tab). Per player 1-4: the
  controller (`auto` = plug-in order, as before; a GUID = that controller always; `none`), a
  keyboard layout (arrows, W A S D, none), and per Genesis button two keys and two controller
  inputs, set by click-and-press; a stick dead zone; a light per button showing what the game would
  get (controls_mask, the same function the game reads). Any player can have keys, so two can
  share a keyboard. Not an option of options.cpp: it changes which host input makes a pad bit, not
  the game, so it is outside the digest, the netplay seal and NP_VERSION (each seat sends pad bits;
  online a seat plays with player 1's controls, main_local_pad's pad[0]). Defaults = the old fixed
  map exactly (the dead zone 37% = 12,123 of 32,767 where the old code had 12,000).
- **Controllers.** Bindings are SDL game-controller inputs (`pad:a`, `pad:-lefty`), so one set
  works on every controller SDL maps (its built-in list: XInput, PS3/4/5, Switch Pro, Joy-Cons,
  Stadia, 8BitDo, ...; plus `gamecontrollerdb.txt` beside the exe, and SDL_GAMECONTROLLERCONFIG).
  `SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS=0`: face buttons by position on every pad (SDL 2.28's
  default swaps Nintendo's A/B to their labels, so a Switch pad's defaults were mirrored before).
  The launcher names inputs as printed: Cross/Circle, L1/R2, Minus/Plus, View/Menu (Xbox One) by
  SDL_GameControllerGetType. A joystick SDL has no mapping for gets one made at plug-in
  (generic_map: buttons in the common DirectInput order a b x y LB RB LT RT back start LS RS ...,
  hat 0 as the D-pad, axes 0-3 as the sticks; wheels, flight sticks, throttles and anything under
  4 buttons left alone), and is labelled by raw index ("Button 3") through
  SDL_GameControllerGetBindForButton. Every controller is opened (a fifth one waits and takes a
  freed player); a pinned GUID with two of the same model gives them to the pinned players in
  plug-in order. A settings change reassigns everything in plug-in order (controls_reassign); a
  plug-in or unplug while playing only touches that controller (the old sticky slots), and says
  on the picture which player it went to (host_osd).
- **Capture** (launcher.cpp capture_event): a waiting box takes the next KEYDOWN (not a repeat) or
  controller BUTTONDOWN / an axis over half way and over half its travel from where it rested when
  the wait began (triggers resting at the far end are not presses). Key-ups always reach ImGui, so
  the Enter that started a wait isn't left held there. ImGui's controller navigation is off while a
  box waits and after a controller input went into one, until everything is let go: the backend
  polls the pads, so the button just bound would otherwise press the box again. Esc cancels,
  Backspace/Delete clear, Guide is ignored (Steam, Game Bar), 10 s gives up; Esc and F9-F11 can't be
  bound. A key belongs to one button of one player (bound again, it moves, with a note); a
  controller input to one button of its player.
- **xmen2.ini** `[player1]`..`[player4]`, only players not at the defaults (README "Controls"):
  `key:NAME` is SDL's scancode name (`#N` when the name has a comma: the comma key), `pad:NAME` SDL's
  mapping names with a sign for a stick half. A button missing from a section keeps its default; an
  unreadable part is skipped with a stderr line.
- **Checks.** `XMEN2_PAD_SELFTEST=1` (16 steps, SDL's virtual controllers, headless): the old slot
  steps, a remap and the dead zone read through host_input, player 1 `none`, a pinned GUID, a
  generic joystick mapped and read (button 1 = B, button 10 = Start, hat up), and controls_selftest
  (the ini text round trip, odd names, refused parts, keys moving between players, WASD taking A S D
  from player 1). `tools/launcher_check.py` case "controls": a virtual controller's stick press
  caught by a waiting box, a layout, a second key, a controller `none`, a dead zone, the sections
  written, and the next start reading them back unchanged; "pad selftest" runs the above. The
  launcher's test script drives a virtual controller (`vpad`, `vpress`, `vaxis`; with a hidden
  window SDL drops controller input unless SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, set for test
  scripts only). Not checked: a physical controller of each family (labels, positional face
  buttons on a real Switch pad), a real unknown joystick, keyboard capture (SDL can't fake key
  state headless; the parsing and binding are tested), and the page on a 250% display.
- **Keys a controller types (2027-01-01).** Steam's desktop layout types keys for a controller's buttons in
  programs it didn't start, and the port reads the keyboard beside the pad, so one press acted twice: A with a typed
  Enter gave B and Start, and a typed Esc cancelled a box waiting for a button (both reproduced with planted keys);
  in the game Esc quits. `controls_poll()`, called before each loop over SDL's events (host_input, host_wait_screen, the launcher),
  keeps such a key back: one that goes down from 3 polls before to 4 polls after a controller's press belongs to the
  press until both are let go. SDL's event filter holds it, so hotkeys, the launcher and a waiting box don't see it
  either; SDL changes its own key state before the filter, so `key_on()` reads around the keys held.
  - No list of pairs (a player can change Steam's). F1-F12 are never judged: with a beat-em-up's button rate a
    quick save would often fall inside the 7 polls.
  - Player N's keys are judged only while player N has used a controller within a minute (keys of no player's, such as Esc:
    while anyone has). Only then does a key wait, 3 polls; otherwise it acts in the same poll as before. So a
    keyboard player beside a friend's controller loses nothing, and Steam's keys from the friend's controller still reach
    that keyboard player's buttons: nothing tells them apart.
  - Polls are counted at most 100 a second (the launcher runs at the display's rate). Not on Android.
  - Off: `[controls] keyboard_with_pad = 1` in xmen2.ini; in no launcher page. The first key kept back in a run is named in the log.
  - It filters what the device gives before a frame's pads are recorded or sent: no digest, seal or NP_VERSION change.
  - Press-a-button takes no button past SDL2's own list: with SDL3 underneath (sdl2-compat) a Steam Controller's touch
    sensors are buttons misc3 to misc6, so holding it would be the press.
  - Checked by `XMEN2_PAD_SELFTEST=1` (each poll from 3 before to 4 after, Esc, F5, keys alone, taps, player 2's keys,
    and the rule off, where both act) and launcher_check's "a typed Esc" with its control. The
    keys are planted (`controls_test_key`): not checked with Steam itself.

## RecompLauncher (GitHub issue #6, 2026-11-24)

- **What it is.** [RecompLauncher](https://github.com/elripalda/RecompLauncher), a third-party
  launcher that installs PC recomps from their GitHub releases, already listed the port (catalog
  id `xmen2-pc`) and installed its zips. `platform/native/recomplauncher.json`, put at the top of
  both zips by `xmen2check.py package` (`package_recomplauncher`, which refuses a manifest whose
  `start.program` isn't in the package), adds its Easy Setup: the player picks the ROM there, it is
  marked verified when it matches `dumps` (size and CRC32 of the ROM with this repo's SHA-1), and
  `xmen2.ini` and, since 2027-01-01, the quick saves' `saves` folder are backed up as the game's saves (the zips ship
  neither, so updates keep them). Their schema has no check for a Genesis cartridge, so any file
  is taken at setup and the game's own SHA-1 check refuses a wrong one at Play.
- **Our launcher stays the front door (the user's ruling).** The manifest starts the program bare
  and writes the ROM through `config.game_path` = `rom/path` (their `profile.rs`: `Section/Key`,
  the path written as is, the line edited in place), not as an argument: a ROM on the command line
  would skip our launcher, and with it online play and Controls. So Play there opens our launcher
  with the ROM filled in, the same as a double-click, and its "Show this launcher" box still
  decides. No `settings` section: the options stay in our launcher, where we control the
  experience (and a hand copy of `shown_table` would go stale). No README badge.
- **Checks.** The manifest against their schema
  ([recomplauncher.schema.json](https://github.com/elripalda/RecompLauncher/blob/main/docs/recomplauncher.schema.json),
  jsonschema; a copy with a short CRC and a number for `game_path` fails it). `launcher_check.py`
  case "RecompLauncher's [rom] path": a new xmen2.ini as their editor writes it (ROM in a folder with
  spaces, `.md`) and that line changed in place after our launcher saved the file; both starts open
  the launcher with that ROM. Not checked: RecompLauncher itself (its Developer tab's "Add a build"
  reads a local folder; nobody here has run it).

## Diagnostics: what a played run's log says (2026-12-01)

- **Why.** A RecompLauncher report (v1.6.0, Windows 11, a 4K display at 60 Hz and 250%) said "a
  bug in the background sound and FPS drops". Its log ruled things out (no `[AUDIO-DELIVERY]`
  underrun lines in 87 minutes, 0 dropped samples: the game kept its speed) but couldn't confirm
  or place either complaint: the counters line has nothing on frame timing, no build, no GPU, no
  order of events. GitHub reporters (issue #7, "5 to 8 fps") had no log at all: a double-click's
  console is let go, and stderr with it. The user (2026-12-01): "let's take the opportunity to
  improve our logs (broadly) so we can better diagnose issues".
- **What a played run prints now** (`platform/native/diag.cpp`; played runs only: `diag_open` from
  `host_open`, so headless and harness runs print and count nothing new):
  - Header: `[diag] build <version> <commit>; started <UTC>` (from `build.txt`, which
    `xmen2check.py package` writes beside the program: `git describe` and the full SHA; a file so the
    runners stay reproducible; a build without it says `dev build`), `[diag] system` (OS and build,
    Wine/Proton when under it, CPU name and threads, RAM, power: battery or plugged in), `[diag] SDL`
    (version, video driver, renderer, the GPU the renderer draws on with its driver version and
    VRAM: DXGI on Windows, GL_RENDERER on Linux; a hybrid-graphics PC drawing on its integrated GPU shows here), sound
    driver and device count, displays (mode, rate, DPI) and the window (mode, size, drawn size,
    display), and the options in force.
  - `[event] T s, frame F: ...`: each screen (the scene names of `ws_screen_now`), focus lost and
    gained, minimized, restored, resized (once it settles), moved to another display, F11 and the
    window after it, F4/F8/F9/F10 with the options after, F5-F7, rewind held and let go, a graphics
    device reset or render-target loss and the renderer's remake, a sound output device removed or
    added, displays connected or changed, `pacing=display`'s held presents, a frame over 250 ms late
    (its logic and draw times), the quit and why. 500 lines, then every 100th.
  - `[diag] at T s, last 300 s, ...` every 5 minutes, and `[diag] end: ...` at exit: speed (game
    frames against the wall clock, netplay holds and the wait screen left out), late frames (an
    interval over 1.5 NTSC frames) and frames lost, stalls (100 ms+), the worst and its frame, the
    game's logic time per frame (p50/p99/max: from the last frame's pacing to this frame's end), the
    draw time (drawing and SDL_RenderPresent), how late the pacing waits woke (the OS's timer, a busy
    machine), sound underruns and drops and the ring's lowest fill, and the power. The summary
    survives a crash or a kill, which the counters line doesn't.
  - The counters line's `"host"`: the same totals, events, focus losses, minimizes, device resets,
    sound devices removed, and the 8 worst frames `[frame, ms, seconds, screen]`.
  - A crash: after the stack, `[crash] played T s, frame F, screen S, ...` (`xm_set_crash_note` in
    crash_win.cpp). Linux had no crash report at all: a fatal signal now prints the signal, the stack
    and the note, then dies of it ("A crash on the game's own stack" below).
  - `xmen2.log`: when the log has nowhere to go (Windows: the double-click's console let go; Linux:
    stderr closed or /dev/null), it goes to xmen2.log beside the program, the run before's kept as
    xmen2.prev.log. `XMEN2_LOG=FILE` writes it to FILE whatever stderr is (the check). RecompLauncher
    and terminals keep stderr as before.
- **Nothing personal:** no paths (the log file's name only), no user, audio-device or display
  names (a Bluetooth headset's name can be its owner's); only hardware product names and numbers.
- **Where the log goes, by how the game was started** (host_sdl.cpp `host_detach_lone_console`):
  stderr that was the lone console's (a double-click), no handle, or a hidden console's (a launcher's
  CREATE_NO_WINDOW, stderr to NUL) goes to xmen2.log; stderr a parent redirected (RecompLauncher's
  pipe, even with a console of its own; a terminal; mintty's pipes) stays where it was. Checked by
  starting the runner each way from Python (CREATE_NEW_CONSOLE; the same with stderr piped;
  CREATE_NO_WINDOW with NUL): xmen2.log, the pipe, xmen2.log (the first kept as xmen2.prev.log).
- **Checks.** A played run (1,200 frames, F9, F11 twice, F4 pressed through `XMEN2_KEY_TEST`,
  `XMEN2_LOG`): every header line, an event per key with the window or options after it, the
  resizes F11 caused, the end summary and `"host"`, nothing on stderr. A crash at frame 200
  (`XMEN2_CRASH_FRAME`) into the log file: the stack, then the note; `crashsym.py` named every frame
  of ours from the build's map (`xm_crash_test`, `plat_frame_end`, `machine_loop`, ... `main`).
  Headless control (`--benchmark 300`): no `[diag]` or `[event]` line, no `"host"`. Linux (WSL,
  `native-build --wsl`, a played run on WSLg): the header (Ubuntu, llvmpipe's GL_RENDERER), events,
  the end summary, and at a forced crash `[crash] signal 11`, glibc's frames and the note. Worker
  gate (`gate.py --mode native`, own build dir): every runner built, the TAS's 6,000 sync points
  equal, verify 0 mismatches; `launcher_check.py` 15/15.
- **First thing it showed (this machine, 2026-12-01).** The played check above: 178 of 1,198
  frames late (about 30 ms, each followed by a short one: speed 99.8%, so the timer kept the
  average and the cadence judders), the pacing waits waking 2.4 ms late at p50 and 13.6 ms at p99
  (14.4 max): `SDL_Delay` sleeping to the 15.6 ms system tick instead of SDL's 1 ms. The run had
  the dummy sound driver and its window probably under the terminal, and Windows 11 doesn't
  honour a raised timer resolution for a process that is occluded or inaudible, so this may be the
  test's setup and not what a player sees. Open: whether players' logs show it (the "wait over"
  numbers now say), and if they do, pacing on a high-resolution waitable timer
  (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`), which that rule doesn't touch.

- **Where the log goes when that folder can't be written (2026-12-22):** `%LOCALAPPDATA%\xmen2-pc`, on Linux
  `$XDG_STATE_HOME/xmen2-pc` or `~/.local/state/xmen2-pc` (options.cpp `options_user_dir`). `recordcheck.py
  log` runs a program from a folder it can't write to.

## Playtest recordings (2026-12-22)

A sighting in a playtest should replay. A playtest build records every played run's inputs by itself; a public
package never does.
- **Which builds:** no build.txt beside the program (a dev build), or playtest.txt beside it (`xmen2check.py
  package --playtest`, zip `xmen2-playtest-<platform>.zip`). `XMEN2_RECORD=0/1` decides it for any build.
- **The file:** `recordings/xmen2-<UTC>.input` beside the program, or in the log's fallback folder; the newest
  20 are kept. It is `--record-inputs`' format, plus `# row SYNC FRAME DIGEST` for every 60th sync point and
  `F10` lines where the key changed a `16:9-gameplay` game (there the view is part of the game). It is written
  once a minute through a second file and a rename, by the crash note, and at exit, so a kill loses at most a
  minute. Online it holds only the frames no rollback can change.
- **`uv run tools/capture.py check TAKE [--exe EXE]`** replays one and compares its rows: exit 0 the same
  game, 1 DIFFERS (with the first differing sync point), 2 nothing to compare. Use the commit in the log's
  build line.
- **`uv run tools/recordcheck.py OUT`**, 12 cases: the TAS, saves and rewinds, F10, two seats over a bad link
  (both seats' files byte-equal), dev / release / playtest / switched off, the log's fallback, the option's old
  name. Controls: a changed pad and a removed F10 line must both read as DIFFERS. (F10 changes nothing in the
  TAS's first 9,000 frames, so that case plays the two-player run, where the removed line shows at sync 3060.)

## Crash reports (2026-12-22)

A crash left a stack and one line in the log: where, not how to get there. Now a played run that stops leaves
`crash-reports/<UTC time>/` beside the program (or in the log's fallback folder), and its inputs replay to the
same stop. `platform/native/crash_report.cpp`.
- **What stops:** a host exception or a fatal signal (`crash_win.cpp`, after the stack), and the port's own fatal
  errors (`xm::fatal`, `machine_fatal`, `xm_state_fatal`, the stuck hardware poll: each calls `xm_stopping`).
  Quitting, a lost connection or a refused match is no stop, and a kill or a hang leaves nothing.
- **report.txt:** why, the frame, the build, the system, the screen, the options, the `[crash]` lines (module
  names and offsets, so `crashsym.py` reads it as it reads a log) and the replay's command. No path, user or
  computer name: `shader_preset`, whose value is a path, is left out.
- **inputs.input:** `--record-inputs`' format, `# row` digests included. Every played run keeps it in memory (8
  bytes a frame, 1.7 MB an hour); a release build still writes nothing unless it stops.
- **The timeline** is the one the game was on: a load, a rewind and a rollback replace what followed. Online it
  has the frames that ran on guessed inputs too, since the stopped frame ran with them (a playtest's recording
  stops a second before those). An F10 press that a load undid is dropped, and one pressed on the first frame
  after a load is kept (the view is in the savestate; before, that press was lost from a recording).
- **`uv run tools/capture.py crash FOLDER [--exe EXE]`** replays one: exit 0 the same stop, 1 not (the inputs
  DIFFER, another stop, or none). Use the build report.txt names.
- **`uv run tools/crashcheck.py OUT`** (~2 min), 12 lines: a planted exception (in the runner's
  loop, and on the game's own stack) and a planted fatal error, one after a quick load and two rewinds with other inputs played after each, F10 around a load, a seat over a bad
  link, a release build's folder searched for names and paths, the fallback folder, and runs that must write
  nothing. Controls: a changed pad, and a log that ignores the load and the rewinds, must both DIFFER. On the
  build before this one the stops leave no folder.
  `--wsl` runs it all in WSL on `native-build --wsl`'s program (OUT is then a path there, such as /tmp/crashcheck).
- **A crash on the game's own stack (2026-12-27)** left no report, on Windows or Linux, in every release with crash
  reports up to v1.11.0; most crashes of the game's own code would be there. The check passed because it planted its
  crash in the runner's loop, on the main stack. The game runs on a fiber, whose first return address is no code
  (minicoro's 0xdeaddeaddeaddead):
  - Windows asks the unhandled-exception filter from the thread's first frame, and the fiber's stack has none: the
    program ended with no `[crash]` line at all. `xm_crash_guarded`, the fiber's first frame now, asks it.
  - Linux: glibc's `backtrace()`, called in the signal handler, read that address and faulted: `[crash] signal 11`, then
    nothing. Now the C++ runtime's unwinder walks the stack, and a fault in the walk ends it, keeping the frames so
    far; the first line says where (`signal 11 (Segmentation fault) at xmen2+0x1234`). The log named each module with
    its folder, which can name the user; now only the file. If the crash left a lock held that the report needs, the
    program ends after 10 s instead of hanging.
  - A null write at runner frame 5,000 of the TAS, inside the game's V-blank wait (the check's `game` case): 0 reports
    before, on both. Now 19 frames of the program's on Windows and 18 on Ubuntu 24.04, down to the fiber's start, and
    the report replays to the same stop (4,999 sync rows and digests, 0 differ).
  - Android's unwinder stops at that address by itself: in an emulator (x86_64, a small program with this handler on the
    engine's fiber) the handler reached its report before and after; now its lines have no folder either.
  - Not covered: a stack overflow on the game's stack on Windows, and the recomp runners, whose game runs on the
    engine's own fiber.
- Test hooks: `XMEN2_CRASH_FRAME=N` (an exception), `XMEN2_CRASH_GAME_FRAME=N` (one on the game's stack),
  `XMEN2_STOP_FRAME=N` (a fatal error), `XMEN2_CRASH_REPORTS=DIR`
  (the folders go there, headless runs too; `0`: none), `XMEN2_SCRIPT_BY_STEP=1` (the script goes on after a load
  instead of going back with the game: without it the frames played again get the same pads, and a log that
  ignored the load would pass).
- No message says so on screen: the log's last line names the folder. A message box is the user's call.

## Screenshots (2026-12-24)

F12 keeps the game's picture as a PNG: `screenshots/xmen2-<local time>.png` beside the program, or in the log's
fallback folder. `platform/native/screenshot.cpp`.
- **Which picture:** the frame that runs after the press, as the game drew it (what `XMEN2_SHOTS` and
  `--hash-frames` see): no scaling, shader preset, on-screen message or frame in between. While a rewind is held at
  its oldest frame, that frame. The log's line names the frame and the file.
- **Not an option:** it reads the picture and nothing else, so no digest, seal or `NP_VERSION` change; it works online
  (a rollback's replayed frames are never the one kept).
- **The key** is reserved now, as F4-F11: an old settings file that bound F12 to a button loses that binding, and the
  log says so. Not on Android (a phone has its own, and the app's folder can't be opened there).
- **Its cost:** the game's thread copies the picture; a thread of its own makes the PNG (stb_image_write v1.19, vendored
  beside stb_image; about 8 ms) and writes it, and quitting waits for it. The first build did all of it on the game's
  thread: with other work on the PC one file took 273 ms and one 573 ms, the second online, where the others wait too.
- **`uv run tools/screenshotcheck.py OUT`** (~40 s), 7 cases of played runs without a window: four presses, no press
  (no folder; sync, digest and picture rows equal to the run with presses), 120 pictures a second, a held rewind,
  the fallback folder, a press in the last frame before quitting, one seat of two online. Each PNG is decoded and its hash compared with that frame's.
  On v1.10.0's build every case with a press fails, and the run without one has this build's rows.

## Report a problem (2026-12-26)

The launcher's button in the Play page's last row, Windows and Linux (`platform/native/problem_report.cpp`; Android
keeps "Share the log..."). The user, 2026-12-25: one button that does both, saving the logs and opening the issue.
- **A click** saves `xmen2-report-<local time>.zip` beside the program (else in the app-data folder), shows it selected
  in its folder, and opens a new issue on the public repo with the version, the system and the questions in it. The page
  then says to drag the zip in, that issues are public, what was taken out and where the zip is, whether or not a folder
  or a browser opened. The game sends nothing.
- **In the zip:** README.txt (what is there, what was taken out), this run's log and the run before's, the newest 3 crash
  reports with their inputs, xmen2.ini. Of a text over 3 MB its start and end (GitHub takes 25 MB). Never recordings,
  screenshots or the ROM.
- **Taken out of every text:** a path's folders (the file's name stays), the user's and the computer's names, IPv4, IPv6
  and hardware addresses (the same one keeps its number; loopback stays), join codes, the RetroAchievements user and
  token; of xmen2.ini's `[netplay]` also the host's name and the shared folder. A path has no sure end in a log line, so
  it runs to the last slash before a quote, a colon, the next option, ...: too much goes rather than too little. Not
  taken out: a file's own name, and a person's name that isn't the account's. inputs.input's PADS and WAIT lines are
  never touched: it still replays.
- **Headless** (`XMEN2_LAUNCHER_TEST`, or `XMEN2_NO_MESSAGEBOX`) the folder, the zip and the address are printed, never
  opened.
- **`uv run tools/problemreport_check.py`** (~15 s; on Linux `python3 ... --exe EXE`), 7 cases of the launcher in planted
  folders: the zip beside the program, in the app-data folder, with the launcher's own log, with no log yet, of a 9 MB
  log, with nowhere to write, and the control. Each holds exactly the expected files, and none of the 17 kinds of planted
  name, folder, address, code or sign-in is in any of them; with nothing taken out (`XMEN2_REPORT_NOREDACT=1`, headless
  only) the same judge finds them all. It leaves pictures of the page before and after the press (`opens.bmp`, `page.bmp`).
- **The page is taller than the window:** its last row, "Change controls..." and this button, is below what shows when the
  launcher opens; a scroll brings it up, and a press scrolls to its answer.
- **Not checked:** the folder and the browser really opening (no check opens one), on Windows or Linux.

## Measured capacity (2026-12-22)

How much runs at once came from fixed numbers: the threads less two, 24, 20, 8, and "3 GB free". Now
`tools/capacity.py` measures it, once per machine, and every pool here and phase.py read it.
- **Jobs:** `capacity.py measure` plays the TAS's first 6,000 frames natively on 1/4, 1/2, 3/4 and all of the
  threads. On the 16-core, 32-thread development machine: 8 at once 3,918 frames/s, 16 6,464, **24 7,461**, 32
  6,493. The old 30 was past the best. The smallest count within 3% of the best is kept; a machine that
  measured nothing uses its threads less two, and says it is a guess.
- **Memory:** each runner's peak working set is read as it ends and kept by kind. A kind's largest recent peak
  x 1.25 is the size its jobs ask `tools/room.py` for, which decides when one starts (RAM, promised memory and
  CPU, less what is left to whoever is at the machine).
- **Builds:** `xmen2check.py build` ran its five projects side by side, a compiler per thread in each. With other
  programs holding most of the memory (15 GB of commit left) that failed twice, as C1356 "unable to find
  mspdbcore.dll" and then C1060 "out of heap space". One project's 33 compilers peak at 7.7 GB of commit, so the
  projects at once now follow the free commit (one, then; five with 60 GB free).
- The same file keeps `phase.py timing`'s baseline. A number is used only on the CPU it was measured on.
- What stays a count: the sessions of phase 7 (8 at once, measured 2026-10-26, and at most what the machine's
  slots hold), and bench.py, which measures at a stated count.

## Drawing slower than the game (GitHub issue #7, 2026-12-22)

- **Found while looking for "5 to 8 fps".** On the timer (`pacing=timer`, the default) every picture was
  drawn however late it was, so whatever made one picture slow slowed the whole game by the same
  amount: a present that blocks (vsync forced in the graphics driver while `high_fps` shows several
  pictures a frame, a display that takes few of them) or a renderer without a graphics card. Only
  `pacing=display` had a guard (a locked session held presents 260 ms: 4 frames a second).
- **Not known: whether this is what the two players have.** Their logs say it: `draw p99` / `draw_ms`
  near or over 16 ms, and since this change the event "drawing holds the game back".
- **The change** (host_sdl.cpp `s_slow`; presentation only, no game state). When drawing has kept the
  game behind for two one-second windows running, pictures already a frame late are left out until the
  game is on time again, at least one picture every 100 ms. One hitch (switching to fullscreen, a
  driver's pause) still pauses the game rather than fast-forwarding it. It goes back to drawing
  everything after 5 s without a skip.
- **Measured** (`tools/slowdraw_check.py`, no window; speed over 600 frames, the first 2 s of it still
  slow; control = `XMEN2_NO_PICTURE_SKIP=1`):

  | present takes | display | before (control) | now |
  |---|---|---|---|
  | as it is | 60 / 240 Hz | | 99.8% / 99.7%, 0 skipped |
  | 40 ms | 60 Hz | 37.6% | 88.7% |
  | 150 ms | 60 Hz | 10.8% | 82.8% |
  | 17 ms | 240 Hz | 20.9% | 85.9% |
  | 150 ms | 240 Hz | 2.7% | 83.1% |

- **"5 to 8 fps", reproduced (2026-12-23): no graphics driver and a large window.** When SDL can use no graphics
  driver it draws on the CPU, and a 4K window at 240 Hz then played at 6.5 frames a second (no window here,
  SDL's dummy display with the same CPU renderer; two cores instead of 32 threads made no difference):

  | window, display | picture | v1.9.0 (control) | late pictures left out | and drawn as below |
  |---|---|---|---|---|
  | 1280x896, 240 Hz | 2 ms | 99.6% | 99.6% | |
  | 2560x1440, 60 / 240 Hz | 17 ms | 82% / 22% | 96% / 86% | 99.7% |
  | 3840x2160, 60 / 240 Hz | 40 ms | 42% / 11% | 88% / 84% | 99.7%, 0 skipped |

  On that renderer (host_sdl.cpp `s_software`) `high_fps=auto` is now off (a rate the player set stays) and
  `sharp_bilinear` skips its smoothing pass, as it does without render targets: 10 to 12 ms a picture at 4K. The
  log says so: "no graphics driver SDL can use". Whether the two players' PCs draw this way isn't known: the
  log's `renderer software` says it.
- **Not checked:** a real blocking driver in a window, and an online session with one such seat.

## Sound running short: the loop that covers the gap (2026-12-22)

- **What.** When the ring runs dry the engine's sound bridge (`recomp_audio_drc.h`) loops its last 5 to 25 ms
  until sound comes again. Choosing the loop's length (`rab__find_loop_len`) tried 4,475 lags x 1,118 samples
  in the audio callback, under the lock the game's thread waits for in `audio_flush`. On an ARM64 phone, in
  another game's port, that took 19 ms (53 at most) of a 21 ms buffer and the sound never recovered. Engine
  branch `loop-search` (9d76e38, the fork's 67f3b11 on this repo's pin): a coarse search over block averages,
  then the exact one around its best three. Sound only: no game state, digest or `NP_VERSION` change.
- **On a PC it was nearly as slow** (callback times from a temporary print in audio.c, scene 1
  played with no window, each picture made to take 150 ms so the ring empties, `XMEN2_NO_PICTURE_SKIP=1`):

  | callbacks | before, mean / max | now, mean / max |
  |---|---|---|
  | with a search (188 in each run) | 17.0 / 20.8 ms | 0.31 / 0.63 ms |
  | without | 0.16 / 0.69 ms | 0.14 / 0.53 ms |

  So each time the sound ran short, the callback took most of its 21 ms buffer.
- **The same otherwise.** `XMEN2_WAV` equal byte for byte (6,000 TAS frames; 1,200 of scene 1). That tap is
  before the bridge, so both bridges were also fed those two WAVs offline: with no stall their output is
  identical, with a 300 ms stall every 60 frames it differs (the control: other loops chosen). The loop's
  match at 300 moments of each: 0.9585 before and 0.9584 now, 0.9120 and 0.9120; none lost over 0.011.
- **Not checked:** by ear, and on a real sound device (SDL's dummy driver here).

## Quick saves and rewind (2026-11-25)

- **What.** A played run of XMen2Native: F5 saves to a slot, F7 loads it, F6 picks the next of 4;
  holding Rewind (a 13th row of the Controls table, `CB_REWIND`: no pad bit, any player's; default
  Backspace for player 1's keys and every controller's left trigger, which the game doesn't use)
  takes the game back a frame at a time. `platform/native/rewind.cpp`; hooks: main.cpp `plat_at_sync`
  (`rewind_at_sync`), `plat_frame_begin` (a replayed frame's pads), `plat_frame_audio` (its sound
  silent), host_sdl.cpp's keys. Off in online play (the netplay loop never calls plat_at_sync, and
  `rewind_init` leaves it off: rollback owns the state) and in every headless run unless
  `XMEN2_HOTKEYS` is set, so no trace, digest or presentation reference changes, and it is not an
  option (it changes nothing the game does until a key is pressed; no `NP_VERSION` change). The slots
  outlive the program since 2027-01-01: "Quick saves on disk" below.
- **The ring.** At every sync point the phase-7 savestate is taken (`state_save`, ~225 KB) and the
  ring keeps, per frame k, S_k -> S_(k-1): each section XORed with the newer one's (or whole when
  its length changed: the fiber's live stack), as (zero run, literal run) varints; the pads frame k
  ran with; S_k's `machine_digest`. The newest state is kept whole. A step back from frame C pops C,
  rebuilds S_(C-2), loads it and sets C-1's pads, and the host loop's next tick runs C-1 again: drawn
  and shown as it was, its sound silent (host_audio `silent`), the state S_(C-1) again, its digest
  checked against the kept one at the next sync point (counters `rewind.mismatch`). Held at the
  ring's oldest frame, the picture stays and the game waits inside the hook (main_hold_picture).
  Measured (TAS by runner frame in the session machine): ~1.9-2.6 KB a frame (two players ~2.8, four
  ~4 KB), so the default 60 s is 6-15 MB (cap: 256 MB, `[rewind] seconds` up to 3600); recording
  costs ~0.27-0.42 ms a frame (the save, the encoding, the digest), the TAS 762 -> 630 fps headless.
- **The presentation.** A load moves the frame number, and the present clock (high_fps,
  pacing=display) times frame k at k x T: `present_jump` moves its base by the jump
  (`host_present_shift`; host_present's timer counts pictures, not frames, and needs nothing) and
  resets the interpolation (`present_reset`), so the next picture comes one period after the last
  and is shown whole. The in-between frames' workers are all waited for before a frame ends, so a
  load at a sync point never races them. A load also drops the sound queued for the device
  (`audio_discard_playback`).
- **The first try was wrong (a lesson).** `rewind_at_sync` first ran the replayed frame itself
  (`machine_tick` inside the hook, as the state probe does) and returned; the host loop then ran
  one more frame forward, so each "step" showed two frames and went back one, and the ring's newest
  no longer matched the state. The check that caught it: each frame's picture hash written as many
  times as the keys make the game play it (`rewindcheck.py` "frames played"), not just "every row
  equals the reference" (which passed). Second slip, same check: a rewind started before the frame
  just run was pushed, so it began one frame back.
- **Checks.** `uv run tools/rewindcheck.py` (~1.5 min on 30 threads): XMEN2_REWIND_SELFTEST (the
  encoding: 200 random pairs, lengths changed, decoded back, and a damaged entry must not decode to
  the same state), XMEN2_PAD_SELFTEST (18 steps: the left trigger is player 1's Rewind and no game
  bit; F5-F7 can't be bound; an old xmen2.ini's Backspace on a button keeps it there), then three
  configurations (tas to 6,000 frames, scenario-two-player to 4,900, mp scene 1 with four players to
  4,433; all in the session machine, as played) with four cases each: a save and a later load, a
  rewind held 200-300 frames, slots switched and an empty one loaded, a rewind of 400 with a 2-second
  ring (stops after 119). Each sync row, digest row and frame picture hash equals the reference's,
  each frame is written exactly as often as the keys make it play, the sound and mp counters agree,
  mismatch 0: all 12 pass. Negative control (`XMEN2_REWIND_SKIP`, one section left out of every load,
  for the save/load and rewind cases): every section caught somewhere: arena, machine, platform
  everywhere; fiber in two/save-load and mp/save-load (a rewind's loads are a frame or two back,
  where the game's stack is the same); sound in two/rewind and mp; snd2 and p34video in mp;
  snd_music everywhere and snd_parts in tas and two (the `sound` counters); players34 in mp.
  Played (a window, the TAS script, high_fps=120 on the 240 Hz display, `--quit-after 4400`): 74.02 s
  plain, 83.96 s with a 300-frame rewind (+9.94 s; 600 frames' worth is 10.01 s), 80.63 s with a
  save, a rewind of 300 and a load that jumps forward 200 frames (meant: 80.7 s): neither uncapped
  nor stalled. The desktop was locked then (LogonUI), so no frame-pacing numbers were taken.
  `launcher_check.py` 15/15 (the Controls page's Rewind row, the Play page's line).
- **Reversed sound (`[rewind] sound = reversed`, the default since 2026-11-25 by the user's call;
  `silent` mutes it, as at first).** A step's
  replayed frame C-1 makes its sound again, so host_audio plays that instead of silence, backwards:
  steps C-1, C-2, ... give the sound before them backwards end to end, at speed, nothing stored.
  The FM (~53 kHz) is first taken to the PSG rate with audio_flush's own nearest-neighbour index
  (`i * fm_n / psg_n`), then both are reversed: reversing the FM at its own rate made ~23% of the
  mixed samples differ (a different FM sample beside the same PSG one). A backwards frame is held one
  frame, so the last one before forward play, the held picture's silence or a load ends faded out
  and the next sound starts faded in (an eighth of a frame each). With it on, a step no longer drops
  the device queue (it holds the rewind's own sound, in order; dropped once when the hold begins), so
  the queue's ~50 ms of backwards sound plays out after the key is let go. Checks: `uv run
  tools/rewindsound.py` (~35 s; the WAV tap, XMEN2_WAV, of the TAS to 4,300 plain and with a
  120-frame rewind at 4,000): reversed, every sample of the stretch outside the two fades is the
  plain run's frames 3,880-3,999 backwards, then the plain run's again from 3,881; silent (the
  control), the stretch is zeros. rewindcheck with `XMEN2_REWIND_SOUND=reversed`: 12/12 as the
  reference (the game's state and sound counters don't move). Played windows (dummy audio driver,
  240 Hz display, a 300-frame rewind): both settings 300 steps, mismatch 0, no device underruns.
- **Which C function runs is in the snapshot too (2026-12-23).** The game waits for the V-blank inside one
  (VDP_WaitVBlank's caller), and the function-address table looks references up by it (`xm::fn_value`, fatal on
  a pair the original never had). It was left out: after a load the caller went on under the name of whatever
  ran at the load. No player could meet it: of the 15 functions that wait themselves, the two that take a
  function's address (Cerebro_Run, Cerebro_PlayIntro) do so once, before their first wait. Found by listing
  every static of the link map against the sections; the other 1,000 or so are the host's, scratch or constant.
- **Not checked.** A person pressing the keys and a real controller's trigger; how the rewind looks
  and sounds (silent or backwards) at a live, unlocked display; pacing=display during a rewind
  (the same clock base, unmeasured); a rewind across a high_fps or widescreen toggle; Linux played.

## Quick saves on disk (2027-01-01)

Every quick save is also written to `saves/slotN.x2save` beside the program (the user's app-data folder when that one can't
be written), and any later run loads it: F7, or the launcher's Continue. Code: `platform/native/diskstate.cpp` (the file, the
load), `game/runtime/disk_game.cpp` (the players' own records), `rewind.cpp` (the slots, the countdown).

- **The problem.** A state's `fiber` section is the game's raw C stack: host addresses, good in one process only.
- **The load makes the stack again.** Every stage's frame ends at one place, Level_FrameLoop's wait for the V-blank, under the
  same callers, and none of them keeps anything in a local over it. So the machine goes back to power-on (a snapshot from before
  the first tick), Game_ResetPlayers' end puts the saved scene in (`plat_new_game`, game/c/005C7C.c), and the game runs unseen to
  the stage's first parked frame (`plat_frame_loop`, 1FA124.c), where the scene and the 68000's stack pointer must be the saved
  ones. Then every other section comes from the file. No button is pressed: 2 unseen frames, about 5 ms.
- **The file.** Named chunks with a version and a length, then a CRC-32; about 330 KB. No host address and no code. The
  structs whose layout differs by compiler have a file form: the Z80's (`z80_disk.h`), `unsigned long` (`state_section_range_disk`),
  the event lists' padding (zeroed). Besides the sections: the songs' classes and the music filter's channels (capture.cpp), the
  inputs' recording so far, RetroAchievements' progress.
- **Changing a saved struct:** a state chunk's bytes are never converted from an older version. `diskstatecheck.py --format` compares a
  fixed save with `docs/savefile.json` and says when a chunk's version (`k_versions`) must go up. Players' files of the version
  before then take the next way.
- **The other way in: the stage's opening** (`DISK_START`), for a file of another version and for one with no exact place (a
  briefing, a player select, a stage still loading). The `start` chunk holds (number, value) pairs: the scene, the stage a death's player
  select returns to, each player's character, health and lives, the number of players, the progress flags. Values the game can't have are
  made ones it can.
- **While paused or fading** the file holds the stage's last played frame (`keep_place`, one state copy a frame); the slot in
  memory still has the paused one.
- **The view and the players** belong to the save: the number of players and the 16:9 view's shape are in the `platform` section. A
  game loaded from an earlier run's file keeps its shape to the end of that screen (the planes are filled for it), then takes the
  player's own (`ws_view_from_save`), except a `-gameplay` view, which is the game's. Cheats and tweaks are the player's current ones.
- **A file from outside is checked** (`state_section_check`, the sound machines' own loaders): the arena's tags, each index and count
  the code uses without a bound of its own. Anything that fails leaves the running game as it was.
- **When a save is refused:** outside a game (the logo, the title, an attract demo, the ending): YOU CAN ONLY SAVE DURING A GAME, the slot
  and its file left as they were. Notes say what happened, why, and what it means for the player.
- **Continue counts down** ("Resuming in...", `host_countdown`): the load, one silent frame for its picture, then that picture held for
  180 more (`[rewind] countdown = 3`), dimmed to half. Held pictures run and log nothing and are counted, not timed, so Android's menu
  stops it too. Not for F7, nor for a stage started over. `--continue [N]` does what the launcher's button does.
- **The recording** of the inputs goes with a slot, so a crash report or a `--record-inputs` file made after a load is still the whole game
  from power-on. When it can't be (a stage started over, other game options than it was recorded with) the file carries a `# no-replay` line,
  and `capture.py` and the crash report say so.
- **Check:** `uv run tools/diskstatecheck.py` (modes in its header). A game saved in one process and loaded in another has, on every
  later frame, the memory, digest, picture and sound of the run that was never stopped.
  - The whole TAS, loaded at 8 places: 255,720 frames equal. Every stage (`--levels`): 46 loads, 81,360 frames. Two and four players, 16:9 and the
    cartridge's sound (the default run): 11 loads, 28,584 frames.
  - One file everywhere: Windows, Linux x86-64, Linux ARM64 (a cross build under qemu) and Android (the arm64 program in an emulator) write the same
    bytes for 5 saves each, and each loads Windows' files and Windows theirs, 1,500 frames equal after each.
  - Controls: each of the 10 sections left out of the load (`XMEN2_DISK_SKIP`) is caught. 120 damaged files: no crash.
  - Online play is as it was: v1.11.0's program and this one in one session (2 seats, either as host; 4 seats) over a lossy link, 0 rows of
    the digests differ. The state's new variables are in no digest.
  - Not tried: a real phone or handheld.
- **Found while checking:** the sound's WAVs are too big to compare run by run (100 MB each) and their length isn't a round number of samples a
  frame: `XMEN2_SOUND_ROWS=FILE` writes a hash a frame instead. A rewind doesn't roll back the music filter's memory of each channel
  (capture.cpp): a save after a rewind differs from one before it there, and only there.

## Achievements: RetroAchievements in casual mode (2026-12-08)

RetroAchievements opened casual mode to recomp and decomp ports with no approval (late 2026): casual
(softcore) unlocks only, never hardcore; the original game's set as it is; and a clear User-Agent naming
the program, of the form `Name/1.2.3 (Windows 11)`. Hardcore for ports is undecided on their side. The
user's rulings: build it; casual mode allows savestates, cheats and the like, so achievements stay on
whatever the options are (enforcement would only matter for hardcore); seats online each with their own
login, nothing matched; the User-Agent named as close to the repository as possible: `xmen2-pc`.

- **The client**: rcheevos v12.5.0's rc_client, vendored (MIT, `platform/native/external/rcheevos`, its
  README lists what was left out), in its own static library. `platform/native/achievements.cpp`.
  Hardcore is switched off on every client before it sends anything, and nothing switches it on
  (encore and unofficial off too). The set is found by the ROM's MD5 (rcheevos's Mega Drive hash of a
  plain .bin), `b687660446f6e49dfd465cd0ef9f0bc3`; RetroAchievements' X-Men 2: Clone Wars is game 80.
- **Not an option.** It reads the game and never writes it: no `g_opt`, digest, seal or NP_VERSION
  change. xmen2.ini `[achievements] enabled, user, token`; the launcher's Achievements page signs in
  (the password sent once, from a thread of its own; the token kept, never the password) and out.
  Played runs only: a headless run never signs in unless `XMEN2_RA_FAKE` is set.
- **What the conditions read.** RetroAchievements addresses work RAM as $0000-$FFFF in the layout of the
  emulators the sets are made on: Genesis Plus GX's `work_ram`, which holds each 16-bit word in host
  order (`READ_BYTE(base, a) = base[a ^ 1]`, core/macros.h; libretro.c's `retro_get_memory_data` hands
  it out as is; rcheevos's consoleinfo.c adds no swap). So the port reads the 68000 image the sync rows
  come from (export.cpp `xm_export_ram`: the arena as the 68000 sees it, then every global by its type)
  at A^1, exported once per frame at the first read. A 16-bit condition then reads the 68000's word,
  as Genesis sets expect. $10000- (cartridge RAM) reads nothing: the cartridge has none.
- **When**: main.cpp `plat_frame_end`, every frame shown (after the probe's first pass and a
  rollback's replay have returned), as an emulator after each frame. Requests go out on their own
  threads (`http.cpp`: WinHTTP; on Linux libcurl loaded at run time, so the package needs nothing new
  to start); answers are handed to rc_client on the game's thread in the next frame. At exit, up to 3 s
  for unlocks still being sent.
- **Quick saves and rewind** carry the conditions' progress (rc_client's serialized progress): with
  each slot, and with each rewind frame as runs of its XOR with the next (rewind.cpp `encode_blob`),
  so a load or a rewind step puts the hit counts back with the state. Online: only confirmed ticks
  (2026-12-21, below); before that, every frame shown, which let a guessed frame unlock.
- **On screen**: host_sdl.cpp `host_notice`, up to three lines at the bottom of the picture (the hotkey
  messages stay at the top), queued, drawn at present time like the hotkey messages (never in the
  game's frame, screenshots or hashes). Progress indicators use the hotkey line.
- **Checked** (`uv run tools/achievecheck.py`, ~2 min, 16 checks): a test server (`XMEN2_RA_FAKE=DIR`
  answers each request from DIR/<r>.json and logs them, secrets masked) with a set on g_TextWinTop
  ($FFC5A8, 0 then 5 from sync 4,529, the first text window): its low byte (RA $C5A8, 8-bit) and the
  word (16-bit at $C5A8) unlock at runner frame 4,529; the high byte (RA $C5A9, the other layout) never
  does (the byte-order control); 5 hits of it unlock at 4,533 plain, through a quick save and load
  inside those frames, and through a 2-frame rewind, while without the progress put back
  (`XMEN2_RA_SKIP_RESTORE=1`, the negative control) at 4,531 both times. Every award is `h=0`; the hash
  sent is the ROM's MD5; the User-Agent `xmen2-pc/<version> (Windows 11) rcheevos/12.5`; the token
  never in the request log; the launcher's sign-in writes user and token and never the password.
  Also: 2-seat hub netplay over a 120 ms +/-40 ms, 5% loss link (`XMEN2_RA_USER`/`XMEN2_RA_TOKEN` give
  the test server's login to runs without an ini): 43 rollbacks a seat, 0 desyncs, equal digests,
  both seats unlocking at 4,529/4,533. HTTPS: `XMEN2_HTTP_SELFTEST=URL` (one GET; api.github.com, 200,
  on Windows/WinHTTP and on Ubuntu 24.04/libcurl). The Linux build gives the same unlock frames.
- **Checked by the user, 2026-12-08** (a build of fd0c53d, Windows): signed in on the launcher, then
  the game signed in by token and loaded the real set, and the start notice showed their existing
  unlocks. So the real server took the requests, the User-Agent and the token, and the ROM's MD5 is
  game 80's.
- **Not checked**: real unlocks, and the set's conditions on the port's RAM. That needs the user's account: with their
  token, `achievementsets` fetched once into a test server directory would let achievecheck-style runs
  play the TAS against the real conditions with nothing sent to RetroAchievements (a TAS must never
  award a real account). A played session signed in, its notices on a live display; leaderboards
  (hardcore's); rich presence is sent as rc_client does.
- **Warning entries and badges (2026-12-14, ported from another port of the same kit).** Real sets can
  carry RetroAchievements' "Warning: Unknown Emulator" entry (id 101000001 up, condition 1=1.300.):
  rc_client never awards it but raises its trigger event, so every signed-in player saw "ACHIEVEMENT
  UNLOCKED (0)" a few seconds into each session (found on the other port's real set). The runner now
  logs it (`set warning <id> "<title>" (not announced)`) and never announces or counts it. Badges, as
  RetroArch shows them: when the set loads each achievement's badge (rc_client_achievement_get_image_url,
  a 64x64 PNG) is fetched once into `achievements/<badge>.png` beside the program, one request a second
  on a thread of its own, written whole (tmp + rename); the unlock's notice draws it at its left at 32x32
  game pixels (box filter, alpha-blended; host_sdl.cpp `host_notice_image`). Not cached yet: the notice
  without it. stb_image v2.30 vendored (PNG only). The counters' `achievements.badges` = fetched, cached,
  failed, shown. `XMEN2_CAPTURE_NOTICES=1` with `XMEN2_CAPTURE`: a headless run queues the notices and
  the capture draws them in, timed in frames (host_notice_into). achievecheck covers both: the warning
  entry in the test set (logged, not unlocked, counted or awarded) with 8005 on the same condition as
  its control, and a magenta test badge counted in the captured notice with a control serving none.
- **Online: the conditions read only confirmed ticks (2026-12-21).** The old rule, "every frame shown,
  never a rollback's replay", read live frames, and under rollback a live frame can run on a guessed pad
  for a seat whose input hasn't come: a condition true only on a wrong guess could unlock, and a rollback
  never took it back (seen in another rollback port of the same kind). Now each frame's RAM image (64 KB,
  `xm_export_ram`) is kept under the tick it ran in, on every run of that tick: netplay.cpp calls
  `achievements_net_tick` before each live and replayed run, and plat_frame_end hands a replayed frame to
  `achievements_replay_frame`. A later run of a tick drops everything kept from that tick on. When the
  rollback driver's confirmed watermark (`rnet_rb_driver_confirmed_through`: every seat's digest agreed
  through that tick) passes a tick, its frames go through rc_client in order from the kept images, then
  are dropped; at exit, what was confirmed by then, never the ticks past it. rc_client is never rolled
  back, and offline nothing of this runs: the offline unlock frames are as before. One trap, found by the
  check: before a seat's first tick the watermark reads 0, which looks like "tick 0 confirmed". Taking
  that marked tick 0 as read, and its frame was skipped when it ran. Nothing is confirmed now until the
  seat has run a tick, and never past the tick it ran last. Up to 512 frames are kept (a 60 ms link
  kept 23 at most). The counters' `achievements.online` and an `[achievements] online:` line at exit:
  frames read, replaced, never confirmed, dropped, and a hash over the frames read. Test switches (test
  server only): `XMEN2_RA_NET_LIVE=1` (the old rule), `XMEN2_RA_NET_PLANT=1` (the pads each frame's tick
  ran with, readable at RetroAchievements' $10000, 2 bytes a seat) and `XMEN2_RA_NET_HASH_UPTO=F`.
  **Checked** (achievecheck, now 27 checks, ~2 min; its two sessions run alongside the headless runs): two
  lan seats, 4,560 frames over a 60 ms +/-10 ms, 2 % loss link, with the driver forcing a wrong guess every
  25 rows (`XMEN2_RB_FORCE_MISPREDICT=25`; it flips B, C and Start). The plant, 8101/8102, is "this seat's
  pad has B, C and Start all held": the TAS never holds all three, so only a forced guess makes it true.
  Under the rule: 204 and 289 rollbacks, 191 and 201 forced guesses, 356 and 684 kept frames replaced by
  a later run, 0 dropped. The plant never unlocked, 8001/8002 unlocked at 4,529 and 8004 at 4,533 on both
  seats (the offline frames), both seats read the same 4,560 confirmed frames (equal hash), and the
  digests were equal. The control (the old rule, the same session) unlocked the plant at frame 26 on both
  seats, and one seat's 8004 at 4,531, not 4,533: the old rule's hit count is off too. The first run
  of the check failed on the tick-0 trap above (4,559 of 4,560 frames read). A plain two-seat lan session
  (the same link, not signed in) ended with equal digests.
- **The byte-order control is seen to fire, and the frame has an anchor (2026-12-26).** Two gaps in the check: 8003
  (the wrong layout) was only ever required not to unlock, so nothing showed it would if the layout were wrong; and
  4,529 came from the client under test, so a layout misread the same way in both would have agreed with itself.
  Now `XMEN2_RA_LAYOUT_PLANT=1` (achievements.cpp reads the 68000's own order, A, not A^1) is run by achievecheck:
  of 8001-8004 exactly 8003 unlocks, at 4,529, and the three layout checks fail on that run. And a run with no
  achievements at all dumps the exporter's RAM image (`XMEN2_SYNC_DUMP=4528,4529`): $FFC5A8 is 00 00 at sync 4,528
  and 00 05 at 4,529, sync N being runner frame N (the sync rows). Now 32 checks, all passing, ~2 min. The whole
  tool with the plant set (its headless runs) fails: 8001 and 8002 missing, 8003 unlocked, 8004 never. The plant is
  a test switch only: unlike the online ones it isn't tied to `XMEN2_RA_FAKE`, so never set it in a signed-in run.

## The Linux package's glibc floor (2026-12-07)

v1.7.0's Linux zip, built in WSL's default distro (Ubuntu 26.04, glibc 2.43), needed glibc 2.43
(`acosf`, `atan2f`, `sqrtf` at 2.43; C23 `__isoc23_strtol`/`sscanf` at 2.38: `objdump -T`), so no
Ubuntu 24.04, Debian 12/13, Mint 22 or SteamOS could start it, and nothing in the package said so.
Another port's release found the same shape first.

- **Built in Ubuntu 24.04.** xmen2check.py's `LINUX_DISTRO` (`XMEN2_WSL_DISTRO` overrides) is the WSL
  distro `native-build --wsl`, `package --platform linux` and the Linux seats of `netplay
  --linux-seats` run in (`wsl -d`). Its WSL image has no Ninja: the Linux build uses Makefiles where
  Ninja is missing (with the same job count, never `make -j` unbounded). librashader.so is built
  there from the pinned source too (its cache is per distro).
- **Measured, and a limit.** The package records every ELF file's newest `GLIBC_` symbol version
  (`glibc`, `glibc_floor`, `build_glibc`, `distro` in its JSON), fails above `LINUX_GLIBC_MAX`
  (2.39) or when a file can't be measured, and the README's Linux line states the floor. Measured
  2026-12-07: xmen2 and librashader.so both 2.38 (the C23 string functions; glibc 2.38's headers
  pick them for C++), the build distro's 2.39; smoke, wrong ROM and the TAS (51,209 frames) as
  before. Negative control: the same check on v1.7.0's zip fails (2.43).
- Debian 12 (2.36) and Ubuntu 22.04 (2.35) stay out: 22.04's SDL (2.0.20) also lacks what the code
  calls (2.24's).

## Linux on ARM64 (2027-01-01)

A second Linux package, `xmen2-native-linux-arm64.zip`, for ARM handhelds and boards. **Experimental: it has run under emulation
only**, until a player confirms it on a device. Not released yet.

- **No game code changed.** The Linux package's sources, cross-compiled in the same distro (GCC 13) with
  `platform/native/linux-arm64.cmake`, SDL2 from the system. `-fsigned-char` is on for the engine's libraries too: `char` is unsigned on
  ARM. `librashader.so` is cross-compiled by `tools/librashader_linux.py --arch arm64` (2 min 5 s, once) into a cache of its own. Loaded under emulation;
  no preset drawn with it.
- **The same game**: `xmen2check.py package --platform linux-arm64` plays both Linux builds of the tree, the ARM64 one under
  `qemu-aarch64`, and compares them (`tools/arm64_replay.py`). 29 of 29 runs equal, 150,683 game rows
  (2027-01-01, 14 min with both builds already made, glibc 2.38, 0 ROM windows in 21 files): the whole TAS's rows (51,209, equal to the recompiled 68000's too);
  five recorded runs' rows, pictures and sound; all 23 stage starts with four players at 16:9, no sprite limits and frames in between:
  rows, every picture shown, and sound.
- **Its control**: pad 1 let go for the last 600 frames of one stage, on the ARM64 side only, must be caught by every comparison
  (rows, pictures, pictures in between, sound). The first control, one button in `scenario-two-player`, changed only the game rows, so it
  said nothing of the other three.
- **The package refuses** a program or library built for the other processor (the ELF header), and one needing a glibc over 2.39.
- **Not checked**: a real device: a sound device, a graphics driver, shader presets, controllers, speed, the launcher in a window; online
  play between it and a PC (the Android app is the same ARM64 code).
- **For a release**: run it beside the other packages; phase.py doesn't. It never holds one up: if it fails, ship the others and say so. The
  PC's zip keeps its name, which launchers and listings know; they tell this one by `arm64` in its name. The downloads say: "Linux on
  64-bit ARM (experimental): for ARM handhelds and boards, not PCs or the Steam Deck. Checked under emulation, not yet on a real
  device: reports are welcome."
- **Setting the distro up**, once, as root: `Architectures: amd64` in each stanza of /etc/apt/sources.list.d/ubuntu.sources; a second file
  with `Architectures: arm64`, `URIs: http://ports.ubuntu.com/ubuntu-ports`, the same suites and Signed-By; `dpkg --add-architecture
  arm64`, `apt-get update`, `apt-get install --no-install-recommends gcc-aarch64-linux-gnu g++-aarch64-linux-gnu qemu-user
  libsdl2-dev:arm64`; `rustup target add aarch64-unknown-linux-gnu`.

## Android (2026-12-23)

The same native port as an app, for a controller or the touchscreen. Released with v1.10.0 (a beta). The package name is
`io.github.crabsmack.xmen2` (the user's ruling, 2026-12-23): never change it, an app under another name is another app.

- **Building.** `tools/android_build.py` builds a command-line program for arm64 (`adb shell`: the replays), with `--app` the APK.
  It fetches SDL2's source by hash and writes the bridges and the export table on the PC (`tools/android_game.py`), handing
  their folder to CMake as `XMEN2_BRIDGE_NATIVE`. `XMEN2_ANDROID_APP` makes `libmain.so`; without it, a program. No librashader and no
  ICE there. `tools/android_release.py` signs; the key and its password are the maintainer's, never in the repository.
- **Checking.** `tools/android_replay.py RUN...` plays recorded inputs on a phone and on the PC and compares every sync row, the
  picture's hash every 60 frames and the sound's hash (`--audio-hash`: the chips run headless in the session machine, and
  the mix goes into the counters' `"audio"`).
- **What differed from Linux.** No `shm_open` (memfd by syscall); no `backtrace` below API 33 (`_Unwind_Backtrace`);
  clang finds `pointer != 0` ambiguous on `bptr<void>` (xmen2_mem.h has the comparisons for clang only); plain `char` is unsigned on ARM (`-fsigned-char`: the
  original's is signed, and `Seg` lists end at -1). `XM_ARENA_BASE` is
  outside a phone's address space, so the arena lands elsewhere: a TAS state file does not load on a phone.
- **The window** (host_sdl.cpp, `__ANDROID__`): leaving the app pauses the game with the sound faded, and both clocks start
  again on return (`clock_reset`), so a pause is never counted as slowness. Back, or the menu button on the picture, opens
  the in-game menu in place of the F keys. The menu's aspect line says "from the next screen" while the change waits
  (`ws_wanted`).
- **Touch** (touch.cpp): player 1's D-pad, A, B, C, Start, rewind and menu, shown while player 1 has no controller
  (`[touch] show = auto`). The D-pad is in the corner, over player 1's health and lives (the user's ruling, 2026-12-23: touch is the
  backup for a controller; `HOST_HUD_LEFT` 0.20f in host_game.h raises it clear of them). Players 3-4 need controllers or online play. The pad's X, Y, Z and Mode
  have no buttons: pressed at random on both pads through the whole TAS (9,404 of its six-frame spans) they changed none of its
  57,465 pictures (control: C pressed the same way changed 57,415). `XMEN2_TOUCH_SELFTEST=1` checks it on the PC.
- **Versions**: `--version` compiles the commit in, and the app writes the PC packages' `build.txt` from it at each start; the signing
  script refuses an app that doesn't name its commit. Found by running the first signed build: it called itself a dev build, so it
  recorded every session's inputs, and its log named no version.
- **Files** live in the app's own folder (`XMEN2_DATA_DIR`): xmen2.ini, the log, crash reports, and the ROM the player picked
  (`rom.md`, checked before it replaces the last one).
- **Online**: the app holds a low-latency Wi-Fi lock during a session.
- **Seen so far**, on the emulator only (x86_64, Android 16, a debug build): no ROM and a verified one in the launcher, a stage by
  touch, the menu, quick save and load, the aspect change, home and back (it waited at frame 2821 and went on), back to the
  launcher, quit, one HTTPS request. Of 14 starts one closed by itself 8 s in, while the emulator's own System UI had
  stopped answering; 13 after it stayed up.
- **On an ARM phone** (Android 17, 120 Hz, 2026-12-23): the ROM through the file picker, then a stage by touch for a minute. Its playtest
  recording replayed on the PC (`tools/capture.py check`) is the same game: 61 digest rows over 3,679 frames equal. No sound
  underruns; `logic_ms` 13.8 median, 20.5 p99 (its max is the time the app
  was away: 1.2 and 4.0 s, equal to the log's focus lost to shown again). Home and back mid-stage went on at the same frame.
  **Not yet**: online play.
- **The replays need no phone** (2026-12-24): the emulator's x86_64 images (Android 11 and newer) also run arm64 programs, translated,
  so `ANDROID_SERIAL=emulator-5584 uv run tools/android_replay.py ...` plays the arm64 build there at 48-86 fps. Equal to the PC in every
  game row, picture hash and sound hash at `widescreen=20:9`: the whole TAS (57,464 frames), fuzz-32400-s1 (35,999), scenario-options-menu
  (8,345). The app itself, on its 2424x1080 screen: `auto` picks 20:9, and a stage by touch.
  **A phone is needed only for what the emulator can't show**: speed and heat (the drawing, threads or performance hints changed), sound
  running short, how touch feels (the buttons or the picture under them changed), a new NDK or compiler's code on the real CPU, controllers.
  Without one, the release notes say which of these nobody tried.
- **Performance hints** (host_sdl.cpp `host_perf_frame`; API 33's `APerformanceHint`, looked up): each frame's work, the pacing waits
  left out, is reported against 8.3 ms, for the game's thread and present.cpp's workers. Without them a seven-minute session with a
  controller ran at 94.7% (256 late frames; the sound slows with the game): the phone kept the game's thread on its small
  cores at 0.4-0.8 GHz. Hints on and off by turns, 1,200 frames each, one session: on 100.0-100.2% (7 turns), work 7.5-7.8 ms
  median and 10.2-10.4 p99; off 95.5-97.6% (7 turns), 15.6-17.1 and 22.8-23.9. The log has a `work a frame` line every 18,000
  frames and when the app is left. `logic_ms` can't show this at 120 Hz: it includes the wait for the picture in between.
  Likely why the phone took it for light work (not tested): high_fps's pictures are drawn on workers, so no one thread looks busy.

## How the work is ordered (2026-12-22)

Decided after a review of how this project's time was spent. It replaces the older order in the local queue.

- **Players first.** What players run into (issue #7's "5 to 8 fps" is first) comes before features, features
  before process. The remaining decompilation goals (a shiftable build, typed data, a mod built for both the
  ROM and the port, the ByteMatch listing) are parked until they are asked for.
- **An unsigned M6 is "unsigned", not a failure.** Three of the six phase 7 records read as failed only because
  M6 waits for a sign-off. phase.py reports it as its own state (UNSIGNED), and will run one criterion alone.
- **Don't measure unchanged code again**: phases 5 and 6 inside a phase 7 run are answered from the last record
  when nothing they cover changed.
- **The random four-player input generator becomes a tool**: it reached what no stage input reaches.
- **Next to try, mock-up before building:** a folder for the player's own files (palettes and music first), an
  option, off by default (issues #3 and #8).
- **Next to measure, before changing anything:** online speed on long links ("The cushion after a correction").
- Text about finished phases lives in docs/HAND_C.md, not in CLAUDE.md. Merged, clean worktrees are removed by
  the session that finds them.

## Open questions

- (Resolved 2026-10-17 by the user: keep AvalonB1_RunScene's CLEAR_COUNTER.) It byte-matches only
  through `#define CLEAR_COUNTER(x) if (1) (x) = 0` (game/c/00FDAA.c), a code-free basic-block
  boundary that stops MPW C merging the six adjacent counter clears into clr.l; the original
  probably cleared six separate globals, which ram_globals doesn't name. The alternatives were
  naming six globals (only if no code indexes them as an array) or dropping the match (then
  nothing verifies the function: every call spans frames).
- (Resolved 2026-10-17 by the user, P4-decomp.md decision 13: dead features and interrupt-only
  paths listed as unreachable; the reachable rest got synthetic cases.)
- (Resolved 2026-10-16 by the user, P4-decomp.md decisions 9-12: the cases verify couldn't decide
  as defined.) (9) A tested function's own argument slots are dead stack: Spr_EmitPre,
  Spr_EmitPreClip and Spr_EmitPreLinked store into theirs (`move.w d7,$16(a6)`), VDP_QueueDma
  rewrites the caller's `$4/$A/$E(a7)` when it splits a request at a 64 KB boundary (7 of 117k
  calls), Tile_RunHooksAtPoints as MPW C does with a parameter it changes (4 bytes short of a
  match); five more do it and byte-match (AvalonB1_PalFadeStep, BanimazaDoor_DrawDebris,
  Apocalypse_Move, Cerebro_PrintText, Collide_ObjVsList); 26 ROM functions write a slot of their
  MPW frame. (10) Statically unreachable instructions listed in the phase doc count as covered:
  Scroll_ComputeParallax's `beq.s` at $16008E, after a `bne.w` whose flags (a `cmpi` whose `bls`
  was just not taken) always take it. (Player_NearestLive's `$1F6AB6-$1F6AB8` and
  Exodus_StateSwoopStart's `$02D40A-$02D410` were the same kind and byte-match.) (11) A synthetic
  case for a state the game never creates counts: Actor_Move's paths for g_HalfSpeed ($FFC946)
  and g_SegFlag38C4 ($FFC93C), which the ROM only clears (`game/verify/1F4C56.syn`). (12)
  EntryPoint and the two interrupt vectors (no match, no shadow test) are verified by D2 + D6.
- (Resolved 2026-10-15 by the user: fragments, the live stack at sync points, never-executed asm
  and the D2 reference: P4-decomp.md decisions 5-8, "Phase 4" above.)
- (Resolved by exact mode's interior labels, "Divergence log" 183: the recompiler log has
  `MISALIGNED_FUNC_ENTRY 0` and the dispatch audit 0 hybrid sites, `offset_table` 0.)
  MPW switch tables (`move.w Sw(pc,dN),dN / jmp Sw-2(pc,dN)`): the core's offset-table probe
  reads the table from the JMP base (= the JMP's own extension word, one word early), seeds
  `base` as code and decodes the table as instructions. This is the source of the 26
  `MISALIGNED_FUNC_ENTRY` warnings and the 52 `offset_table` hybrid dispatch sites. Fix in the
  core: recognise the preceding `move.w d8(pc,Xn),Xn`, read targets from its table, bound the
  table with `code_addrs_file`.
- (Resolved: frame equality while the CPU runs across frame boundaries, by exact mode above.
  Phase 2 complete 2026-10-15, K10 user-verified.)

## The launcher's look: the game's own art (2027-01-01)

With a verified ROM the launcher is the game's Cerebro console: the page is its screen, its two small screens say "ROM OK" and what player 1
plays with, the title's logo is at the top right, and the tabs, headings and PLAY are in the game's lettering. Without one it is the theme
as before. The user chose it from four rounds of mock-ups.

`platform/native/launcher_look.cpp` unpacks the pictures (`look_load`) and draws the backdrop (`look_backdrop`, which also says where the
tabs, the page and the buttons go in a window of any size); `launcher.cpp` has the colours (`colours()`), `frame_look()` and `follow_rom()`,
which turns it on and off as the ROM changes. Where the art is:

| Picture | Where | Format |
|---|---|---|
| The console | `Lvl_CerebroFg` `$05F4F4` | a level: map of 4x4-tile blocks, blocks, tiles and its own 16 colours; 320x224, the screen clear |
| The logo's 2 | tiles `$062EAE` (+4), map `$062D7A` (11x14 words), colours `$068298` | at (216,24) on the title |
| The logo's X-MEN | `Art_CerebroSpr` `$0618DE`, frame 0, colours `$068378` | a sprite; its corner at (100,64) |
| The lettering | `$063D7C` (+4), 64 letters from `$20` | tiles; colours 14 and 15 are its two shades |

A window is hardly ever 320x224 times something, so the console is made as large as the window at a whole number of screen pixels: columns and
rows of its own plain metal are repeated (`console_for`: columns 60 and 260 above its screen, 146 and 232 from there down, row 165). Its corners,
its name and the small screens stay as drawn.

Rules for what comes next:
- **Nothing of the game in the program, its package or this repo**: a picture is unpacked from the ROM at run time, or it isn't there.
  Any failure (`Bytes::bad`, a size that isn't the one known) means the plain theme, never half a look.
- The game's pixels are always a whole number of screen pixels (`whole()`): at 125% or 175% the art gets a little smaller, never uneven.
  So positions follow the art's real size, not the other way round.
- The launcher's size follows the desktop's scaling: on Windows the display's, on Linux the X resource `Xft.dpi` (`desktop_scale()`; SDL's own number
  is the panel's physical one). It is held to what leaves room for 900x500 of the layout, and the window to the usable screen, so a high setting on a
  small screen neither overflows nor crams a page. `XMEN2_LAUNCHER_SCALE` overrides both.
- A new heading goes through `heading()`, never `ImGui::SeparatorText`; a new colour is a `K_`/`C_` one set in `colours()` for both themes.
  The lettering has capitals, digits and a few signs: `heading()` turns "Host (you are player 1)" into "HOST: YOU ARE PLAYER 1".
- The tabs' order is `enum Tab`'s, with `k_tabs` beside it; Online is second (the user's ruling).
- `launcher.cpp` has parts only Android compiles and parts it leaves out: a change to it is compiled for Android too before it is pushed
  (a helper put inside an `#ifndef __ANDROID__` block built everywhere else).

Check: `uv run tools/launcher_check.py OUT`, its case "the look" (a checksum of every unpacked picture, each page, two other window sizes, and
the plain theme with no ROM, a wrong one, and a wrong one after the right one). A test script's `size W H` sets the window.

## A new release, said in the launcher (2027-01-02)

When a newer release is out, a button left of Quit on every page says "Version 1.12.0 is out! Download" and opens that release's page in the
browser. Nothing is downloaded by the program. `platform/native/updates.cpp` asks and remembers; `news_button()` in launcher.cpp draws.

- **When it asks** GitHub's API (`releases/latest` of the public repo: never a draft or a prerelease): at every start, but not within 10 minutes
  of the last answer, and every hour while the launcher is open. After a 403 or 429 it waits an hour (GitHub allows an address 60 questions an
  hour). Without a connection nothing is kept and the next start asks. What was learned last shows at once.
- **What it sends**: the program's name and version as the User-Agent, nothing else.
- **Who doesn't ask**: a build without a release's number in build.txt (or the app's version), a launcher a script drives or started
  (`updates_nobody_there()`: `XMEN2_LAUNCHER_TEST`, `XMEN2_NO_MESSAGEBOX`, `GENESIS_NO_LAUNCHER` or SDL's dummy video; unless `XMEN2_UPDATE_URL`
  names a test server), a start without the launcher, and the game itself.
- **Off**: "Check for new versions" on the Options page, kept at once. xmen2.ini `[updates]`: `check`, `latest`, `not_before` (seconds since 1970).
- Started by RecompLauncher (`RECOMPLAUNCHER` is set), which updates its own installs, the button says "In RecompLauncher" and opens nothing.
- Numbers are compared part by part (1.12.0 is over 1.9.0; 1.9 is 1.9.0). A tag that isn't `v` and such a number is ignored, so **releases keep
  the tag's form `v1.12.0`**.
- The button never runs into the check box's words: fewer words in a small window, and PLAY's lettering a size smaller.
  Where even that doesn't fit (the game's look under about 980 wide), the check box says "Show at start" while the button is there.
- Check: `uv run tools/launcher_check.py OUT --only-updates` (28 s; a server on this machine in GitHub's place; also part of the whole check).
  20 of 20 cases on Windows and on Linux, where a proxy trap would show a request to anyone else. Controls: a build without the notice fails it,
  and so did each of seven planted faults: numbers compared as text, no 10 minutes, 6 hours or 30 minutes for the hour, asking while off or from
  a script, and no room made in a small window. Compiled for Android, not run there.
- A headless launcher can't show that a player's own asks (it counts as nobody there); the one question to GitHub itself was asked with
  `XMEN2_UPDATE_URL`: 1.11.0 over 1.9.0.
