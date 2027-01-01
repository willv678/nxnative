# The Legend of Zelda: Tears of the Kingdom (0100F2C0115B6000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
import bisect
import struct
from engine_patches import totk_screen_pick_finalization, totk_screen_pick_finalization_binding
from nso_asm import ADRP, B, BL, LDRX, NOP, STP_PRE
from nso_match import Function, MatchError, adrp_add_target, find_code

# Tears of the Kingdom 1.4.x picks a present interval each frame (1.4.3 main+0x2db174: 2 = 30 fps, 3 under load) and steps its game time by 60 / fps (int fps at timing +0x50,
# read at 1.4.3 main+0x2daa54 and main+0x3e562c). In whole-step mode int fps = 60 / step, and the float fps (timing +0x24, unused, per masagrator's FPSLocker config,
# which found the sites) the same, which the consumers read. Until the host has decided a step (the first frames) the step is the measured frame time (timing frame +0xd8, 19.2 MHz
# ticks), clamped to [1 / cap, 1 / 15 s]; game time that ran ahead after a short frame (the "lead", at most 0.25 s; totk-mobile) is paid back by later frames. Prerendered movies
# hold 30 (the host's movie flag, state +4, hle_movie.c dm_movie_hz), the D-pad menu fade starts at full rate (FPSLocker's fix) and the swapchain argument becomes 1 as in FPSLocker.
#
# All six functions are located without fixed addresses or whole-function fingerprints (anchored on the one caller of nn::oe::TryPopNotificationMessage, read1, which calls step
# directly right before reading timing +0x250), so updates that move code or reallocate registers (such as 1.4.2's D-pad fade using x25/s9 where 1.4.3 uses x24/s10) still match
# with every assumption verified in that build's code, and earlier layouts (1.0.0's interval-based timing object) fail closed cleanly.
# 1.5.0's compiler also inlined the D-pad fade's function into its caller, behind a comparison of the virtual call's target with that function: the screens that do not override it
# run the copy, so every copy gets the stub (FPSLocker's 1.5.0 config changes only the function itself).

_others = ('frame step', 'game step reader 2', 'menu fade', 'swapchain argument', 'view render size')
_anchor = '_ZN2nn2oe25TryPopNotificationMessageEPj'


def _signed(n, bits):
    return n - (1 << bits) if n & (1 << (bits - 1)) else n


def _find_word(img, te, word):
    pat = struct.pack('<I', word)
    out, pos = [], 0
    while True:
        i = img.find(pat, pos, te)
        if i < 0: return out
        if i % 4 == 0: out.append(i)
        pos = i + 4


def _overwrites_reg(module, addr, names):
    """True when the instruction at addr writes one of names without reading any of them."""
    ins = list(module.md.disasm(bytes(module.image[addr:addr + 4]), addr))
    if len(ins) != 1: return False
    rd, wr = ins[0].regs_access()
    read = {ins[0].reg_name(r) for r in rd}
    written = {ins[0].reg_name(r) for r in wr}
    return bool(written & names) and not (read & names)


def _compares_with(fn, target):
    """True when fn forms target's address (adrp xN; add xN,xN,#lo) and then compares with it (cmp xM,xN or cmp xN,xM), as before a copy of target inlined in place of a virtual call."""
    for i, w in enumerate(fn.words[:-1]):
        rd = w & 31
        if rd == 31 or w & 0x9f000000 != 0x90000000 or fn.words[i + 1] & 0xffc003ff != 0x91000000 | rd << 5 | rd: continue
        page = (fn.start + 4 * i & ~0xfff) + (_signed((w >> 5 & 0x7ffff) << 2 | w >> 29 & 3, 21) << 12)
        if page + (fn.words[i + 1] >> 10 & 0xfff) != target: continue
        for u in fn.words[i + 2:i + 6]:
            if u & 0xfffffc1f == 0xeb00001f | rd << 16 or u & 0xffe0ffff == 0xeb00001f | rd << 5: return True
    return False


def _check_reader(fn, site_off):
    """Verify ldr s0,[xR,#0x250] at site_off inside fn converts integer fps to 60.0 / float(fps) * 0.5 with s0 untouched before scvtf s0,s0; returns (site_off, cvt_off, r)."""
    words, i = fn.words, site_off // 4
    w = words[i]
    if w & 0xfffffc1f != 0xbd425000: raise MatchError(f'expected ldr s0,[xR,#0x250] at {fn.start + site_off:#x}')
    r = (w >> 5) & 31
    if r in (16, 17, 31): raise MatchError(f'reader at {fn.start + site_off:#x} uses stub register x{r}')
    cvt_i = next((j for j in range(i + 1, min(len(words), i + 16)) if words[j] == 0x5e21d800), None)
    if cvt_i is None: raise MatchError(f'no scvtf s0,s0 after reader at {fn.start + site_off:#x}')
    win = words[i + 1:min(len(words), cvt_i + 12)]
    has_60 = any(u & 0xffffffe0 == 0x52a84e00 for u in words[max(0, i - 6):min(len(words), cvt_i + 12)])
    if not has_60 or not any(u & 0xfffffc1f == 0x1e201800 for u in win) or 0x1e2c1001 not in win:
        raise MatchError(f'reader at {fn.start + site_off:#x} does not compute 60.0 / fps * 0.5')
    # s0 must stay untouched and control must not branch out or land between the load and scvtf.
    mid_addr = fn.start + site_off + 4
    mid_bytes = bytes(fn.module.image[mid_addr:fn.start + 4 * cvt_i])
    ins = list(fn.module.md.disasm(mid_bytes, mid_addr))
    if len(ins) * 4 != len(mid_bytes): raise MatchError(f'undecodable instructions after reader at {fn.start + site_off:#x}')
    s0_regs = {'s0', 'd0', 'q0', 'v0', 'b0', 'h0'}
    for op in ins:
        if op.mnemonic.startswith(('b', 'cb', 'tb', 'ret')):
            raise MatchError(f'branch {op.mnemonic} between reader and scvtf at {op.address:#x}')
        rd, wr = op.regs_access()
        if {op.reg_name(reg) for reg in (*rd, *wr)} & s0_regs:
            raise MatchError(f's0 touched between reader and scvtf at {op.address:#x}')
    targets = fn.branch_targets()
    if any(fn.start + site_off < t <= fn.start + 4 * cvt_i for t in targets):
        raise MatchError(f'branch target lands between reader and scvtf at {fn.start + site_off:#x}')
    return site_off, 4 * cvt_i, r


def _parse_step(module, start):
    """Verify the frame-step function at start and return (site_off, epilogue_off)."""
    if start not in module.functions:
        raise MatchError(f'frame step target {start:#x} is not a verified unwind function')
    fn = Function(module, start, [])
    words = fn.words
    if len(words) < 16 or words[0] & 0xffc003ff != 0xd10003ff:
        raise MatchError(f'frame step at {start:#x} does not start with sub sp,sp,#frame')
    frame = (words[0] >> 10) & 0xfff
    # Walk the prologue saves (stp/str onto sp and add x29,sp,#fp) to find the first body instruction.
    saves, idx = [], 1
    while idx < min(len(words), 12):
        w = words[idx]
        if w & 0xffc003e0 == 0xa90003e0:   # stp xRt,xRt2,[sp,#imm]
            saves.append(('stp', w & 0x3fffff))
        elif w & 0xffc003e0 == 0xf90003e0:  # str xRt,[sp,#imm]
            saves.append(('str', w & 0x3fffff))
        elif w & 0xffc003ff == 0x910003fd:  # add x29,sp,#fp
            pass
        else:
            break
        idx += 1
    if not saves or words[idx] != 0x39416009:
        raise MatchError(f'frame step at {start:#x} lacks ldrb w9,[x0,#0x58] after prologue')
    site_off = 4 * idx
    head = words[idx + 1:idx + 8]
    fw_reg = next((u & 31 for u in head if u & 0xffffffe0 == 0xaa0103e0), None)
    tm_reg = next((u & 31 for u in head if u & 0xffffffe0 == 0xaa0003e0), None)
    if fw_reg is None or tm_reg is None or 0xf9408c28 not in head:
        raise MatchError(f'frame step at {start:#x} does not match expected x0/x1 timing setup')
    # Confirm timing +0x50 receives 60 / interval and timing +0x24 is never referenced on x0 / x<tm_reg>.
    has_fps_store = any(
        words[k] & 0xffffffe0 == 0x52800780
        and any(u & 0xffe0fc00 == 0x1ac00c00 for u in words[k + 1:k + 8])
        and any(u & 0xffffffe0 == (0xb9005000 | (tm_reg << 5)) for u in words[k + 1:k + 10])
        for k in range(idx, len(words))
    )
    if not has_fps_store:
        raise MatchError(f'frame step at {start:#x} does not store 60 / interval to [x{tm_reg},#0x50]')
    for op in fn._decoded():
        if '#0x24' in op.op_str and any(r in op.op_str for r in ('[x0,', f'[x{tm_reg},')):
            raise MatchError(f'frame step at {start:#x} uses timing +0x24 at {op.address:#x}')
    if fn.uses({'v16', 'v17', 'v18', 'v19'}):
        raise MatchError(f'frame step at {start:#x} uses scratch vector registers')
    rets = [k for k, w in enumerate(words) if w == 0xd65f03c0]
    if len(rets) != 1:
        raise MatchError(f'frame step at {start:#x} has {len(rets)} returns (need one)')
    ret_i, = rets
    if ret_i < len(saves) + 1 or words[ret_i - 1] != (0x910003ff | (frame << 10)):
        raise MatchError(f'frame step at {start:#x} epilogue does not restore sp frame {frame:#x}')
    restores, ep_i = [], ret_i - 2
    while ep_i >= idx:
        w = words[ep_i]
        if w & 0xffc003e0 == 0xa94003e0: restores.append(('stp', w & 0x3fffff))
        elif w & 0xffc003e0 == 0xf94003e0: restores.append(('str', w & 0x3fffff))
        else: break
        ep_i -= 1
    if sorted(restores) != sorted(saves):
        raise MatchError(f'frame step at {start:#x} epilogue restores do not match prologue saves')
    return site_off, 4 * (ep_i + 1)


def find_frame_step(fn):
    """Locate all six Tears of the Kingdom 1.4.x timing and render-scale functions and verify every site's instructions, branches and dead registers; returns (found, others)."""
    module = fn.module
    img, te, text = module.image, module.text_end, fn.text
    starts = sorted(module.functions)

    def fn_of(addr):
        pos = bisect.bisect_right(starts, addr) - 1
        if pos >= 0:
            s = starts[pos]
            if s <= addr < module.functions[s]: return s
        return None

    # 1 & 2. read1 (this anchor, the one caller of nn::oe::TryPopNotificationMessage) and step (its direct bl target).
    r1_hits = []
    for i in range(len(fn.words) - 1):
        w_bl, w_ld = fn.words[i], fn.words[i + 1]
        if w_bl & 0xfc000000 != 0x94000000 or w_ld & 0xfffffc1f != 0xbd425000: continue
        r = (w_ld >> 5) & 31
        pre = fn.words[max(0, i - 4):i]
        if (0x91080000 | (r << 5)) not in pre or (0xaa0003e1 | (r << 16)) not in pre: continue
        step_start = fn.start + 4 * i + _signed(w_bl & 0x3ffffff, 26) * 4
        r1_hits.append((step_start, _check_reader(fn, 4 * (i + 1))))
    if len(r1_hits) != 1:
        raise MatchError(f'{len(r1_hits)} step-call + fps-reader sites in {fn.start:#x} (need one)')
    (step_start, read1_info), = r1_hits
    step_info = _parse_step(module, step_start)

    # 3. read2: the one other ldr s0,[xR,#0x250] + 60.0 / float(fps) * 0.5 site in main.
    r2_hits = []
    for cvt_addr in _find_word(img, te, 0x5e21d800):   # scvtf s0,s0
        s = fn_of(cvt_addr)
        if s is None or s == fn.start: continue
        cvt_i = cvt_addr // 4
        for j in range(max(s // 4, cvt_i - 15), cvt_i):
            if text[j] & 0xfffffc1f != 0xbd425000: continue
            try:
                info = _check_reader(Function(module, s, []), 4 * j - s)
            except MatchError:
                continue
            if info[1] == cvt_addr - s: r2_hits.append((s, info))
    if len(r2_hits) != 1:
        raise MatchError(f'{len(r2_hits)} second fps-reader sites in main (need one)')
    (read2_start, read2_info), = r2_hits

    # 4. D-pad menu fade: unique 5-instruction pattern; base register (x24 on 1.4.3, x25 on 1.4.2) and destination (s10 / s9) are read from the code.
    fade_hits = []
    for and_addr in _find_word(img, te, 0x121c6d08):   # and w8,w8,#0xfffffff0
        i = and_addr // 4 - 3
        if i < 0 or i + 5 > len(text): continue
        if text[i] != 0x1e202008 or text[i + 1] & 0xffffffe0 != 0x1f080400 or text[i + 2] & 0xfffffc1f != 0x79402808: continue
        base, dst = (text[i + 2] >> 5) & 31, text[i + 1] & 31
        if base in (8, 31) or text[i + 4] != (0x79002808 | (base << 5)): continue
        s = fn_of(4 * i)
        if s is None or 4 * (i + 5) > module.functions[s]: continue
        fade_fn = Function(module, s, [])
        rel_i = (4 * i - s) // 4
        if (0xbc5e0001 | (base << 5)) not in fade_fn.words[max(0, rel_i - 8):rel_i]: continue
        if (0xbc1e0000 | (base << 5) | dst) not in fade_fn.words[rel_i + 5:rel_i + 24]: continue
        if 4 * i + 4 in fade_fn.branch_targets(): continue
        fade_hits.append((fade_fn, (4 * i - s, base, dst)))
    # The function itself: the one hit every other hit's function compares a virtual call's target with (1.5.0 inlined it into its caller).
    owners = [hit for hit in fade_hits if all(other is hit or _compares_with(other[0], hit[0].start) for other in fade_hits)]
    if len(owners) != 1:
        raise MatchError(f'{len(fade_hits)} D-pad menu fade sites in main (need one function and its inlined copies)')
    (fade_fn, fade_info), = owners
    fade_start = fade_fn.start
    fade_copies = tuple((copy.start + off - fn.start, base, dst) for copy, (off, base, dst) in fade_hits if copy is not fade_fn)

    # 5. Swapchain argument: unique 20-byte triple-buffer setter (2 vs 3 buffers) and its one direct caller.
    setters = []
    for s, e in module.functions.items():
        if e - s != 20: continue
        i = s // 4
        if text[i] != 0x7200003f or text[i + 1] & 0xffffffe0 != 0x52800040 or text[i + 4] != 0xd65f03c0: continue
        t = text[i + 1] & 31
        if text[i + 2] == (0x1a800400 | (t << 16) | (t << 5) | t) and text[i + 3] & 0xffc003ff == (0x39000000 | t):
            buf_off = (text[i + 3] >> 10) & 0xfff
            if buf_off > 0: setters.append((s, buf_off))
    if len(setters) != 1:
        raise MatchError(f'{len(setters)} triple-buffer setters in main (need one)')
    (setter_start, buf_off), = setters
    swap_hits = []
    for i, w in enumerate(text):
        if w & 0xfc000000 != 0x94000000: continue
        if 4 * i + _signed(w & 0x3ffffff, 26) * 4 != setter_start: continue
        s = fn_of(4 * i)
        if s is None or 4 * i - 4 < s: continue
        prev = text[i - 1]
        if prev & 0xfffffc1f != 0x3940a001 or ((prev >> 5) & 31) == 16: continue
        # Confirm setPresentInterval (reading [x0, buf_off - 1]) is called right after.
        iv_ok = False
        for k in range(i + 1, min(module.functions[s] // 4, i + 5)):
            if text[k] & 0xfc000000 != 0x94000000: continue
            t2 = 4 * k + _signed(text[k] & 0x3ffffff, 26) * 4
            if t2 in module.functions and text[t2 // 4] & 0xfffffc00 == (0x39400000 | ((buf_off - 1) << 10)):
                iv_ok = True; break
        if iv_ok: swap_hits.append((s, (4 * i - 4 - s, int(prev))))
    if len(swap_hits) != 1:
        raise MatchError(f'{len(swap_hits)} swapchain argument callers in main (need one)')
    (swap_start, swap_info), = swap_hits

    # 6. View render size + dynamic resolution multiplier inside the same unwind function.
    view_pat = bytes.fromhex('08d0a8524008251e6108241e0401271e0610241e')
    view_hits, pos = [], 0
    while True:
        at = img.find(view_pat, pos, te)
        if at < 0: break
        if at % 4 == 0: view_hits.append(at)
        pos = at + 4
    if len(view_hits) != 1:
        raise MatchError(f'{len(view_hits)} view render size sites in main (need one)')
    view_addr, = view_hits
    view_start = fn_of(view_addr)
    if view_start is None or view_addr + 0x18 > module.functions[view_start]:
        raise MatchError(f'view render size at {view_addr:#x} is not inside a verified unwind function')
    view_fn = Function(module, view_start, [])
    if any(view_addr < t < view_addr + 0x10 for t in view_fn.branch_targets()):
        raise MatchError(f'branch lands inside view render size block at {view_addr:#x}')
    if not _overwrites_reg(module, view_addr + 0x14, {'x8', 'w8'}):
        raise MatchError(f'w8 is not overwritten after view render size at {view_addr:#x}')
    if view_fn.uses({'v7', 'v16'}):
        raise MatchError(f'view render size at {view_start:#x} uses stub registers v7/v16')
    dyn_hits = []
    for j in range(len(view_fn.words) - 3):
        if view_fn.words[j:j + 3] != [0xbd402906, 0x1e2608a5, 0x1e260884]: continue
        wb = view_fn.words[j + 3]
        if wb & 0xfc000000 != 0x14000000: continue
        target = view_start + 4 * (j + 3) + _signed(wb & 0x3ffffff, 26) * 4
        if view_start <= target < view_fn.end and _overwrites_reg(module, target, {'x8', 'w8'}):
            dyn_hits.append(4 * j)
    if len(dyn_hits) != 1:
        raise MatchError(f'{len(dyn_hits)} dynamic-resolution sites in view render size at {view_start:#x} (need one)')
    view_info = (view_addr - view_start, dyn_hits[0])

    found = {'step': step_info, 'read1': read1_info, 'read2': read2_info, 'fade': fade_info, 'swap': swap_info, 'view': view_info}
    if fade_copies:
        found['fade copies'] = fade_copies
    others = {'frame step': step_start, 'game step reader 2': read2_start, 'menu fade': fade_start, 'swapchain argument': swap_start, 'view render size': view_start}
    return found, others


def stub(ctx):
    """Install the frame-step and render-scale stubs."""
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    o, f = ctx.others, ctx.found
    step, read1, read2, fade, swap, view = o['frame step'], ctx.base, o['game step reader 2'], o['menu fade'], o['swapchain argument'], o['view render size']
    step_off, epilogue_off = f['step']
    # frame step (replaces ldrb w9,[x0,#0x58], the first instruction after the prologue)
    fs_site(step + step_off, '09604139')
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xbd400200,   # ldr s0,[x16]           target fps
              0x1e202008,   # fcmp s0,#0.0
              0x54000720,   # b.eq off (+57)        target 0: original path
              0xb9402202,   # ldr w2,[x16,#0x20]     step in vsyncs
              0x340001a2,   # cbz w2,elapsed (+13)   not decided yet: by the measured frame time
              0x1e230041,   # ucvtf s1,w2
              0x1e27d003,   # fmov s3,#30.0
              0x1e211872,   # fdiv s18,s3,s1
              0x1e322a52,   # fadd s18,s18,s18       fps = 60 / step
              0xbd002412,   # str s18,[x0,#0x24]     float fps
              0x52800785,   # mov w5,#60
              0x1ac208a5,   # udiv w5,w5,w2
              0xb9005005,   # str w5,[x0,#0x50]      integer fps
              0xf9401a04,   # ldr x4,[x16,#0x30]
              0x8b224084,   # add x4,x4,w2,uxtw
              0xf9001a04):  # str x4,[x16,#0x30]     vsyncs stepped
        emit(w)
    emit(B(here(), step + epilogue_off))                                # the original epilogue
    for w in (0xbd404612,   # elapsed: ldr s18,[x16,#0x44]  the free rate's (nvn_fstep.h FSTEP_FREE_OFF), smoothed by the host
              0x1e202248,   # fcmp s18,#0.0
              0x540000a0,   # b.eq by the last frame's time (+5)
              0xbd002412,   # str s18,[x0,#0x24]     float fps
              0x1e380245,   # fcvtzs w5,s18
              0xb9005005):  # str w5,[x0,#0x50]      integer fps
        emit(w)
    emit(B(here(), step + epilogue_off))
    for w in (0xf9406c22,   # ldr x2,[x1,#0xd8]  last frame time in 19.2 MHz ticks
              0x9e630041,   # ucvtf d1,x2
              0x529f0003,   # mov w3,#0xf800
              0x72a02483,   # movk w3,#0x124,lsl #16 (19,200,000)
              0x1e630062,   # ucvtf d2,w3
              0x1e621821,   # fdiv d1,d1,d2          elapsed seconds
              0xb9400604,   # ldr w4,[x16,#4]        movie flag
              0x1e27d003,   # fmov s3,#30.0
              0x7100009f,   # cmp w4,#0
              0x1e201c60,   # fcsel s0,s3,s0,ne      cap = movie ? 30 : target
              0x1e22c000,   # fcvt d0,s0
              0x1e6e1003,   # fmov d3,#1.0
              0x1e601864,   # fdiv d4,d3,d0          shortest step 1 / cap
              0x1e65d005,   # fmov d5,#15.0
              0x1e651865,   # fdiv d5,d3,d5          longest step 1 / 15
              0xfd400606,   # ldr d6,[x16,#8]        lead
              0x1e663827,   # fsub d7,d1,d6
              0x1e6448e7,   # fmax d7,d7,d4
              0x1e6558e7,   # fmin d7,d7,d5          step = clamp(elapsed - lead)
              0x1e6728c6,   # fadd d6,d6,d7
              0x1e6138c6,   # fsub d6,d6,d1          lead += step - elapsed
              0x2f00e410,   # movi d16,#0
              0x1e7048c6,   # fmax d6,d6,d16
              0x1e6a1011,   # fmov d17,#0.25
              0x1e7158c6,   # fmin d6,d6,d17         lead in [0, 0.25]
              0xfd000606,   # str d6,[x16,#8]
              0x1e671872,   # fdiv d18,d3,d7         fps = 1 / step
              0x1e624252,   # fcvt s18,d18
              0xbd002412,   # str s18,[x0,#0x24]     float fps
              0x1e380245,   # fcvtzs w5,s18
              0xb9005005,   # str w5,[x0,#0x50]      integer fps
              0xfd400e13,   # ldr d19,[x16,#0x18]
              0x1e672a73,   # fadd d19,d19,d7
              0xfd000e13):  # str d19,[x16,#0x18]    game seconds stepped
        emit(w)
    emit(B(here(), step + epilogue_off))                                # the original epilogue
    emit(0x39416009); emit(B(here(), step + step_off + 4))              # off: ldrb w9,[x0,#0x58]; back
    fs_put(step + step_off, [B(step + step_off, start)], 'frame step from the host in whole vsyncs, by elapsed time until it has decided one (state page target fps; 0 = original interval logic)')
    # the two readers of the integer fps: float fps when on; the scvtf a few instructions later moves into the stub (s0 is not touched in between)
    r1_off, r1_cvt, r1 = f['read1']
    r2_off, r2_cvt, r2 = f['read2']
    for site, cvt, r in ((read1 + r1_off, read1 + r1_cvt, r1), (read2 + r2_off, read2 + r2_cvt, r2)):
        fs_site(site, struct.pack('<I', 0xbd425000 | r << 5).hex()); fs_site(cvt, '00d8215e')
        start = here(); emit(STP_PRE(16, 17, 31, -16)); emit(ADRP(16, here(), FS_STATE_OFF))
        for w in (0xb9400211,                # ldr w17,[x16]
                  0x34000071,                # cbz w17,off (+12)
                  0xbd422400 | r << 5,       # ldr s0,[xR,#0x224]  float fps
                  0x14000003,                # b done (+12)
                  0xbd425000 | r << 5,       # off: ldr s0,[xR,#0x250]  integer fps
                  0x5e21d800,                # scvtf s0,s0
                  0xa8c147f0):               # done: ldp x16,x17,[sp],#16
            emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], 'game step reads the float fps (original integer fps and scvtf when off)')
        fs_put(cvt, [NOP], 'scvtf moved into the stub at the load')
    # D-pad menu fade (w8 is overwritten right after the site; base and dst vary by build: x24/s10 on 1.4.3 and 1.5.0, x25/s9 on 1.4.2 and in 1.5.0's inlined copy;
    # uses fadd s<dst>,s0,s1 instead of fmov s8,#1.0 so callee-saved s8 stays untouched in both the function and any inlined caller)
    fade_off, *fade_regs = f['fade']
    for site, fade_base, fade_dst in ((fade + fade_off, *fade_regs), *((read1 + off, *regs) for off, *regs in f.get('fade copies', ()))):
        fmadd = 0x1f080400 | fade_dst
        fs_site(site, '0820201e' + struct.pack('<I', fmadd).hex())
        start = here(); emit(ADRP(8, here(), FS_STATE_OFF))
        for w in (0xb9400108, 0x340001c8,                  # ldr w8,[x8]; cbz w8,off (+56)
                  0x1e202028, 0x54000121,                  # fcmp s1,#0.0; b.ne go (+36)
                  0x785fa008 | fade_base << 5, 0x7100151f, 0x540000c1,   # ldurh w8,[x<base>,#-6]; cmp w8,#5; b.ne go (+24)
                  0x785f8008 | fade_base << 5, 0x7100151f, 0x54000061,   # ldurh w8,[x<base>,#-8]; cmp w8,#5; b.ne go (+12)
                  0x1e212800 | fade_dst, 0x14000002,       # fadd s<dst>,s0,s1 (s0 * 1.0 + s1, s8 untouched); b cmp_s0 (+8)
                  fmadd, 0x1e202008, 0x14000003,           # go: fmadd s<dst>,s0,s8,s1; cmp_s0: fcmp s0,#0.0; b end (+12)
                  0x1e202008, fmadd):                      # off: the original fcmp s0,#0.0; fmadd s<dst>,s0,s8,s1
            emit(w)
        emit(B(here(), site + 8))
        fs_put(site, [B(site, start), NOP], 'D-pad menu fade starts at full rate under fractional steps (FPSLocker)')
    # swapchain argument (x16 is dead before the bl that follows)
    swap_off, swap_word = f['swap']
    fs_site(swap + swap_off, struct.pack('<I', swap_word).hex())
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9400210, 0x34000070, 0x52800021, 0x14000002, swap_word):   # ldr w16,[x16]; cbz w16,off; mov w1,#1; b end; off: original ldrb w1,[xR,#0x28]
        emit(w)
    emit(B(here(), swap + swap_off + 4))
    fs_put(swap + swap_off, [B(swap + swap_off, start)], 'swapchain argument 1 when on (FPSLocker)')
    # Render scale (state +0x10, float written by the loader: DM_RENDER_SCALE, 1.0 by default). view sizes each view: screen size x the view's scale (5/6 for the scene: 1600x896
    # docked) x the dynamic-resolution multiplier, clamped to 8..16384 and floored to the view's alignment. The stub multiplies both extents by the factor (s6, w8 and the flags are dead
    # at view_off: s6 is set to 8.0 right after); any factor but 1.0 also replaces the dynamic multiplier (dyn_off) with 1, so the size is fixed. 1.0 = bit-exact original
    view_off, dyn_off = f['view']
    fs_site(view + view_off, '08d0a8524008251e6108241e0401271e'); fs_site(view + dyn_off, '062940bd')
    start = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xbd401106,   # ldr s6,[x8,#0x10]   render scale
              0x1e250840,   # fmul s0,s2,s5       (original)
              0x1e240861,   # fmul s1,s3,s4       (original)
              0x1e2020c8,   # fcmp s6,#0.0
              0x5400006d,   # b.le skip (+12)     not set
              0x1e260800,   # fmul s0,s0,s6
              0x1e260821,   # fmul s1,s1,s6
              0x52a8d008,   # skip: mov w8,#0x46800000 (original)
              0x1e270104):  # fmov s4,w8          (original)
        emit(w)
    emit(B(here(), view + view_off + 0x10))
    fs_put(view + view_off, [B(view + view_off, start)], 'view render size x the host render scale (1.0 = original)'); ctx.render_scale = 1
    start = here(); emit(0xbd402906); emit(ADRP(8, here(), FS_STATE_OFF))   # ldr s6,[x8,#0x28] (original: the dynamic multiplier); x8 is dead after it
    for w in (0xbd401107,   # ldr s7,[x8,#0x10]
              0x1e2e1010,   # fmov s16,#1.0
              0x1e3020e0,   # fcmp s7,s16
              0x54000080,   # b.eq done (+16)     scale 1: the game's dynamic resolution
              0x1e2020e8,   # fcmp s7,#0.0
              0x5400004d,   # b.le done (+8)      not set
              0x1e204206):  # fmov s6,s16         a fixed scale: no dynamic multiplier
        emit(w)
    emit(B(here(), view + dyn_off + 4))
    fs_put(view + dyn_off, [B(view + dyn_off, start)], 'dynamic resolution only at render scale 1.0')


# Anchored on the one caller of nn::oe::TryPopNotificationMessage (read1, which calls step directly), locating all six functions and verifying every site's instructions, branches and
# dead registers in each build's code: survives updates that move code or change register allocation (1.4.3 checked byte-identical; 1.4.2's x25/s9 menu fade variant covered) or inline
# the menu fade's function into its caller (1.5.0).
MATCH_FRAME_STEP = {'main': [
    {'name': '60 fps frame step and render scale', 'calls': _anchor, 'others': _others, 'find': find_frame_step, 'stub': stub,
     'reviewed': [
         {'step': (0x18, 0x110), 'read1': (0x34, 0x4c, 19), 'read2': (0x4c, 0x58, 22), 'fade': (0x130, 24, 10), 'swap': (0x1a4, 0x3940a261), 'view': (0x9c, 0x15c)},   # 1.4.3
         {'step': (0x18, 0x110), 'read1': (0x34, 0x4c, 19), 'read2': (0x4c, 0x58, 22), 'fade': (0x130, 25, 9), 'swap': (0x1a4, 0x3940a261), 'view': (0x9c, 0x15c)},    # 1.4.2 fade registers (x25/s9)
         {'step': (0x18, 0x110), 'read1': (0x34, 0x4c, 19), 'read2': (0x4c, 0x58, 22), 'fade': (0x128, 24, 10), 'fade copies': ((0x15b110, 25, 9),), 'swap': (0x1a4, 0x3940a261), 'view': (0x9c, 0x15c)},   # 1.5.0
     ]},
]}


# Hand the frame over first, wait for the last one after (the host's side: hle_nvn.c SYNC_KEEP). Each turn of the main loop ends in a function that waits until the GPU has finished
# the frame before (1.4.3 main+0x2db8ac, the wait at +0x2db998), then runs a callback that lets jobs go on; the next turn starts with one that records the new frame's last
# commands and wakes the presentation thread, which submits (main+0x2db40c, the wake at +0x2db628). So the GPU stood still from the end of one frame until the next was submitted,
# translated and committed: 2.7 ms of every frame. Here the first function only takes the fence, and the second waits for it once the thread is woken. Nothing else moves. The
# callback stays in front of the wake, as it writes the view block of the frame about to be submitted (run behind it, the host's copies of that block were two frames old); its
# memory was last read by the frame before the one still running. A change of the present mode (+0x1dd) keeps the game's own order.
_wait_code = (   # main+0x2db8ec to the end of the wait's function on 1.4.3
    0xb001bf96, 0x9137a2d6, 0xf94002c8, 0x91086114, 0xaa1403e0, 0x94a37058, 0xf940ae68, 0xb4000168,
    0x94a36ee1, 0xf940ae68, 0xaa0003f5, 0x2a1f03e0, 0xd63f0100, 0x94a36edc, 0xf9409269, 0xcb150008,
    0x8b090108, 0xf9009268, 0xf94002d5, 0x39429a68, 0x35000b88, 0xb9405268, 0x7100091f, 0x54000621,
    0xf940aa68, 0x39404109, 0x340005c9, 0xf9403d00, 0xf001b488, 0x92800001, 0xf9478908, 0xf9400108,
    0xd63f0100, 0xb94162a9, 0x9102e2a8, 0x92800001, 0x8b090d0a, 0x7100093f, 0x9a883148, 0xf9400100,
    0xf001ba48, 0x91396108, 0xf9400108, 0xd63f0100, 0x39477668, 0x7103fd1f, 0x54000bc1, 0xf940ae68,
    0xb4000c68, 0x94a36eb8, 0xf940ae68, 0xaa0003f5, 0x52800020, 0xd63f0100, 0x94a36eb3, 0xf9400268,
    0xcb150015, 0xaa1303e0, 0xf9408d08, 0xd63f0100, 0xf9409268, 0x8b0802a8, 0xf9009268, 0xaa1403e0,
    0x94a37021,
)
_kick_code = (   # main+0x2db5f0: the presentation thread is woken, and the first instructions behind it
    0x39476268, 0x34000948, 0x910042e8, 0xaa1403e0, 0x390043ff, 0xf90007e8, 0x97f6701f, 0x39476268,
    0x340000e8, 0xf940ce60, 0x52800021, 0x2a1f03e2, 0xf9400008, 0xf9400d08, 0xd63f0100, 0x9001b4a8,
    0xf943bd08, 0xf9400100,
)


def _locate_hand_over(module):
    wait, kick = find_code(module, _wait_code, 'the wait for the last frame'), find_code(module, _kick_code, 'the wake of the presentation thread')
    word = lambda at: struct.unpack_from('<I', module.image, at)[0]
    return wait, {'adrp': word(kick + 0x3c)}, {'wake': kick}


def stub_hand_over(ctx):
    here, emit, site, put, wait, kick = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.base, ctx.others['wake']
    blr, wake = wait + 0xac, kick + 0x3c
    sync_wait = ctx.address(wait + 0xa0)
    site(blr, '00013fd6')
    start = here()
    for w in (_wait_code[0xb0 // 4] + 1,        # ldrb w9,[x19,#0x1dd]    a change of the present mode asked for?
              0x7103fd3f,                  # cmp w9,#0xff            0xff = none
              0x54000081,                  # b.ne own (+4)
              0x92800021,                  # mov x1,#-2              SYNC_KEEP
              0xd63f0100): emit(w)         # blr x8                  nvnSyncWait
    emit(B(here(), blr + 4))               # on with the callback, whether the host took the fence or waited
    emit(0xd63f0100)                       # own: blr x8             the game's wait
    emit(B(here(), blr + 4))
    put(blr, [B(blr, start)], 'take the last frame\'s fence and hand the new frame over before waiting for it')
    page = ctx.address(wake)
    start = here()
    emit(ADRP(8, here(), sync_wait))
    for w in (LDRX(8, 8, (sync_wait & 0xfff) // 8), 0xaa1f03e0, 0x92800041, 0xd63f0100): emit(w)   # nvnSyncWait(0, SYNC_KEPT)
    emit(ADRP(8, here(), page)); emit(B(here(), wake + 4))           # the original adrp
    site(wake, struct.pack('<I', ctx.found['adrp']).hex())
    put(wake, [B(wake, start)], 'wait for the last frame behind the hand-over')


# Screen shape (DM_SCREEN_ASPECT, loader.c install_fps_state: state +0x48 output height, +0x58 ratio, +0x5c 16:9 over the ratio, +0x74 / +0x78 16:9 and its tolerance; 0 = 16:9).
# The output keeps its width and grows in height at the four places that set it (1.4.3 main+0xbdb578, +0xd404d0, +0xd40d4c, +0xd081f4). Each stub sits on the store behind the size,
# not on the constants, which stay where a resolution patch finds them. The world view's own size is in a file (ModelSceneExtensionParam, BaseResolution) and must have the same shape.
# The cameras take their ratio from the default of a parameter, "1.777778" beside near 0.1, far 25000 and 50 degrees (registered at main+0x1aa0ac8): it points at the screen's ratio.
# The vertical angle is widened where a camera's record is copied into its sead::PerspectiveProjection (main+0x628c3c), so the sides stay as at 16:9 and more shows above and below;
# the sines, the culling and the shadow cascades all follow from that projection. The layouts are drawn in a space of 1920x1080 that comes from their own files (lyt1), so a front
# end that sets the ratio also serves the layout archives reshaped to 1920 x (1080 x 16:9 over the ratio); NXRemaster's core/assets/layout.py does. What the code itself knows of that
# space follows here (_space_codes, state +0xa0..+0xac: 540, -540, 1080 and -1080 for the shape): where a point of the world lies on it (main+0x6dfbc0: markers, gauges over heads),
# which map icons are inside it, the visible rows of a list, a list's height and the camera scope's frame
_size_codes = (   # what, the code, the store's index in it, the register that holds width and height
    ('display textures', (0xd280f008, 0xb00106e9, 0x911e8d29, 0xf2c08708, 0xf8014288, 0xb20817e8), 4, 8),
    ('window size at start', (0xd280f009, 0xaa1f03f5, 0x912d3268, 0xf2c0004a, 0xf2c05a0b, 0x91052276, 0xf905ba6b, 0xf900010a, 0xf2c08709, 0x90014c77, 0x911ce2f7, 0x52800a18, 0xf905b669), 12, 9),
    ('window size as made', (0xd280f008, 0xf2c08708, 0xf905b668, 0xd280a008, 0xf2c05a08, 0xf905ba68), 2, 8),
    ('docked size', (0xd280f008, 0xf9012e7f, 0xf2c08708, 0xf9013e73, 0xf901467f, 0xf9014a7f, 0xf9013268, 0xd280a008, 0xf2c05a08), 6, 8),
)
_camera_code = (0x1e2c1001, 0xbd413660, 0xf9400914, 0xbd009a80, 0x39002295, 0xbd413a60, 0x39002295, 0xbd009e80, 0xbd413e60, 0x1e210808, 0xbd00a280, 0x1e204100, 0x949639fd, 0xbd00a680, 0x1e204100)
_space_codes = (   # what, the code, the constant's index in it
    ('a point of the world', (0x1e222882, 0x1e220800, 0x1e270102, 0x52a880e8, 0x1e220821, 0x1e270102, 0x1e220803, 0x2d000e81, 0xb4000073), 3),
    ('a point on the screen, bottom', (0x1e270101, 0x1e21a402, 0x540000c8, 0x52b880e8, 0xbd400fe0, 0x1e270101, 0x1e212000, 0x540000aa), 3),
    ('a point on the screen, top', (0xa9417bfd, 0x910083ff, 0xd65f03c0, 0x52a880e8, 0x1e270101, 0x1e212000, 0x1a9f87e0), 3),
    ('the first row of a list', (0xf9422be8, 0xd37df129, 0x52a880ea, 0xf940010b, 0x1e270142, 0xbd400161, 0x1e222020), 2),
    ('the last row of a list', (0xf9422be8, 0xd1000529, 0x52b880ea, 0xf869790b, 0x2d400961, 0x1e223821, 0x1e270142), 2),
    ('a row below the screen', (0xf9406908, 0xd63f0100, 0x1400000a, 0x52b880e8, 0xbd400660, 0x1e270101, 0x1e212000), 3),
    ("the camera scope's frame", (0x1e213800, 0x1e270141, 0x1e270122, 0x52a890e9, 0x1e270124, 0x1e211800, 0x1e270181), 3),
    ('a subject in the scope', (0x1e242800, 0x1e242842, 0x1e270104, 0x52b890e8, 0x1e270106, 0xf9403268), 3),
    ('a subject in the scope, its frame', (0x1e242800, 0x1e242842, 0x1e270104, 0x52b890e8, 0x1f041406, 0x1e270100), 3),
    ('the focus of the camera', (0x1e222821, 0x1e222800, 0x1e270122, 0x52b890e9, 0xa94457f6, 0xb900391f), 3),
)
# two of each: a list made as tall as the space (str of 1080 to a pane's height), and the seven tests of a map icon against (-960, -540, 960, 540), the register left out
_list_code = (0xb40000c0, 0x52a890e8, 0xb9005408, 0x39416008, 0x321c0108, 0x39016008)
_icon_code = (0x1e222000, 0x1e270102, 0x52b880e8, 0x1e22a402, 0x1e270100, 0x52a880e8, 0x1e209428, 0x1e270100)
_icon_tests, _lists = 7, 2
_space_names = tuple(c[0] for c in _space_codes) + tuple(f'list {i}' for i in range(_lists)) + tuple(f'icon test {i}, {e}' for i in range(_icon_tests) for e in ('bottom', 'top'))


def _find_all(module, code, count, what, register=False):
    """Every place that holds `code`; with `register`, whatever register its constants go through (movz to wN, fmov from wN)"""
    words = struct.unpack_from(f'<{len(module.image) // 4}I', module.image); out = []
    mask = lambda w: w & ~0x1f if register and w >> 23 == 0xa5 else w & ~0x3e0 if register and w & 0xfffffc00 == 0x1e270000 else w
    code = tuple(map(mask, code)); first = code[0]; at = -1
    while True:
        try: at = words.index(first, at + 1)
        except ValueError: break
        if tuple(map(mask, words[at:at + len(code)])) == code: out.append(4 * at)
    if len(out) != count: raise MatchError(f'{what}: {len(out)} places, not {count}')
    return out


_ratio_code = (0x91015688, 0xf940026a, 0xd0008de9, 0x9121a529, 0xf9000fe8, 0x52800108, 0xa900dbe9, 0xd10043a9, 0xb90023e8, 0xd0009328, 0x91244108, 0xa902a7f4)


def _locate_screen_shape(module):
    word = lambda at: struct.unpack_from('<I', module.image, at)[0]
    others = {what: find_code(module, code, 'the ' + what) + 4 * i for what, code, i, _ in _size_codes}
    camera, ratio = find_code(module, _camera_code, 'a camera copied into its projection'), find_code(module, _ratio_code, 'the default ratio of the cameras')
    for what, code, i in _space_codes: others[what] = find_code(module, code, what) + 4 * i
    for i, a in enumerate(_find_all(module, _list_code, _lists, 'a list as tall as the screen')): others[f'list {i}'] = a + 4
    for i, a in enumerate(_find_all(module, _icon_code, _icon_tests, 'a map icon on the screen', register=True)): others[f'icon test {i}, bottom'], others[f'icon test {i}, top'] = a + 8, a + 20
    if struct.unpack_from('<I', module.image, adrp_add_target(module.image, ratio + 0x24))[0] != 0x3fe38e3b: raise MatchError('the default ratio of the cameras is not 1.777778')
    # atanf by its name; the library's entries stand beside the sinf the camera's code calls
    sinf = camera + 0x30 + _signed(word(camera + 0x30) & 0x3ffffff, 26) * 4
    names = {module._plt_import(at): at for at in range(sinf - 0x2000, sinf + 0x2000, 16)}
    if module._plt_import(sinf) != 'sinf' or not {'tanf', 'atanf'} <= set(names): raise MatchError('no sinf, tanf and atanf for the cameras')
    others.update(ratio=ratio + 0x28, tanf=names['tanf'], atanf=names['atanf'])
    return camera + 0x20, {what: word(others[what]) for what in _space_names}, others


def stub_screen_shape(ctx):
    if not ctx.state: return      # no frame step, no state page
    here, emit, site, put, state, at = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state, ctx.others
    hexw = lambda w: struct.pack('<I', w).hex()
    for what, code, i, reg in _size_codes:
        off = at[what]; site(off, hexw(code[i])); start = here()
        emit(ADRP(16, here(), state))
        for w in (0xb9404a10, 0x34000050, 0xb3607e00 | reg, code[i]): emit(w)     # ldr w16,[x16,#0x48]; cbz w16,+8; bfi xR,x16,#32,#32; the store
        emit(B(here(), off + 4)); put(off, [B(off, start)], f'screen shape: {what}, the height the host sets')
    # the cameras' ratio
    off = at['ratio']; word = 0x91000108 | (ctx.address(off - 4) & 0xfff) << 10; site(off, hexw(word)); start = here()
    emit(word); emit(ADRP(16, here(), state))
    for w in (0xb9405a11, 0x34000051, 0x91016208): emit(w)                        # ldr w17,[x16,#0x58]; cbz w17,+8; add x8,x16,#0x58
    emit(B(here(), off + 4)); put(off, [B(off, start)], "screen shape: the cameras' default ratio is the screen's")
    # the cameras' vertical angle; s1 is 0.5, and a call to sinf follows, so the calls clobber nothing the function keeps
    off = ctx.base; site(off, hexw(0xbd413e60)); start = here()
    emit(0xbd413e60); emit(ADRP(16, here(), state))                               # ldr s0,[x19,#0x13c]
    for w in (0xbd405a02, 0x1e202048, 0x54000180, 0xbd414263, 0x1e222060, 0x54000121, 0x1e210800): emit(w)   # ratio on, and this camera's: s0 = angle / 2
    emit(BL(here(), at['tanf'])); emit(ADRP(16, here(), state))
    emit(0xbd405e01); emit(0x1e210800)                                            # x 16:9 over the ratio
    emit(BL(here(), at['atanf'])); emit(0x1e202800); emit(0x1e2c1001)             # x 2; s1 = 0.5 again
    emit(B(here(), off + 4)); put(off, [B(off, start)], "screen shape: a camera of the screen's ratio sees more above and below, 16:9 sides")
    # what the code knows of the layouts' space: a constant to a register, from the state page when the shape is on
    slot = {0x4407: 0xa0, 0xc407: 0xa4, 0x4487: 0xa8, 0xc487: 0xac}               # 540, -540, 1080, -1080: the top half of the float
    for what in _space_names:
        off, w = at[what], ctx.found[what]; reg = w & 31; site(off, hexw(w)); start = here()
        emit(ADRP(reg, here(), state)); emit(0xb9400000 | slot[w >> 5 & 0xffff] // 4 << 10 | reg << 5 | reg); emit(0x35000040 | reg); emit(w)   # ldr wR,[xR,#slot]; cbnz wR,+8; mov wR,#constant
        emit(B(here(), off + 4)); put(off, [B(off, start)], f'screen shape: {what}, in the taller space')


_reviewed_space = {**{what: code[i] for what, code, i in _space_codes}, **{f'list {i}': 0x52a890e8 for i in range(_lists)},      # 1.4.3
                   **{f'icon test {i}, {e}': (0x52b880e0 if e == 'bottom' else 0x52a880e0) | (10 if i == 0 else 8) for i in range(_icon_tests) for e in ('bottom', 'top')}}
MATCH_STUBS = {'main': [
    {'name': 'screen shape',
     'anchor': "the output's size, the cameras' default ratio and angle, and the constants of the layouts' space",
     'others': tuple(c[0] for c in _size_codes) + _space_names + ('ratio', 'tanf', 'atanf'), 'locate': _locate_screen_shape, 'stub': stub_screen_shape,
     'reviewed': [_reviewed_space]},   # 1.4.3
    {'name': 'frame handed over before the wait for the last one',
     'anchor': "the main loop's wait for the GPU and its wake of the presentation thread",
     'others': ('wake',), 'locate': _locate_hand_over, 'stub': stub_hand_over,
     'reviewed': [{'adrp': 0x9001b4a8}]},   # 1.4.3
    totk_screen_pick_finalization,
]}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md): what, its binding now, the loosest it could have (goal),
# purpose, why; blocked or kept: why the gap stays open (cannot close yet, or left open on purpose); checked: what was checked on game files (else a judgement)
BINDING = [
    {'what': '60 fps frame step and render scale', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': "the game's own 1.4.x timing object, anchored on the one caller of nn::oe::TryPopNotificationMessage (which calls the frame step directly) and locating all six functions "
            'and their registers structurally with full code checks, so updates that move code or reallocate registers (such as 1.4.2\'s D-pad fade using x25/s9 vs 1.4.3\'s x24/s10) match '
            'without per-build addresses or whole-function fingerprints; no engine sibling shares the code (BotW, SMO, MK8D, ACNH, Splatoon 2 / 3, Kirby, Mario Party, Ocarina, Smash, '
            'Metroid Dread, Origami King: no exact match, 2026-11-09)',
     'checked': '1.4.3 main: all six functions located uniquely and rewritten byte-identical to the former fingerprinted rule; 1.0.0 main (different interval-based timing object): '
                'fails closed cleanly with no state page; 1.4.2\'s nine sites and x25/s9 fade registers verified against PR #793 disassembly and synthetic image tests; '
                '1.5.0 main: all six functions, five of them at the addresses of FPSLocker\'s config, plus the inlined copy of the menu fade, every rewritten site emulated'},
    {'what': 'frame handed over before the wait for the last one', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': "moves the main loop's wait for the last frame's GPU work past the wake of the presentation thread (the callback behind the wait stays in front: it writes data of the frame going out), so the GPU is not idle while a frame is "
            'submitted and translated; the two places are found by their instructions, addresses and branch targets aside; the loop is the game\'s own',
     'checked': '1.4.3 main: both places found once, stubs disassembled, runs of 76 s in Hyrule Field at 720p to 4K without a red line'},
    {'what': 'screen shape (DM_SCREEN_ASPECT)', 'now': 'game', 'goal': 'game', 'purpose': 'rendering',
     'why': "the output's four sizes, the cameras' default ratio and vertical angle, and the 26 constants of the 1920x1080 menu space are written into the game's own code; every place is found by its instructions, "
            'and the state page leaves them at 16:9 when the shape is not set',
     'checked': '1.4.3 main: every place found the expected number of times; 3840x2400 in play (world, HUD, map, inventory, fast travel) and an unchanged 3840x2160 with the shape off, no red line'},
] + totk_screen_pick_finalization_binding
