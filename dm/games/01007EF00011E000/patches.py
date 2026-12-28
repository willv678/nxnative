# The Legend of Zelda: Breath of the Wild (01007EF00011E000).
# Both rules use structural locators (no whole-function fingerprints or fixed build offsets):
# - VFR frame step: anchored on the unique caller of nn::oe::TryPopNotificationMessage
#   (sead::GameFrameworkNx::procFrame_), locating the framework vtable, interval controller,
#   ksys::VFR::updateInterval, sead::ControllerBase::updateDerivativeParams_, and Havok
#   world/body deactivation pacing sites.
# - render scale: anchored on the uking_dynamic_resolution_ratio shader uniform string.
import bisect
import struct
from types import SimpleNamespace
from loader_census import adrp, got_values
from nso_asm import ADDI, ADRP, B, BL, CBNZW, LDRX, MOVX
from nso_match import Function, MatchError, _pc_relative, _relative, _signed, adrp_add_target, find_code


def _fn_of(starts, functions, addr):
    pos = bisect.bisect_right(starts, addr) - 1
    if pos >= 0:
        s = starts[pos]
        if s <= addr < functions[s]:
            return s
    return None


def _clock_branch(module, at, opcode=0x94000000):
    word, = struct.unpack_from('<I', module.image, at)
    if word & 0xfc000000 != opcode:
        raise MatchError(f'BotW: unexpected branch at {at:#x}')
    target = at + 4 * _signed(word & 0x3ffffff, 26)
    if not 0 <= target < module.text_end:
        raise MatchError(f'BotW: branch at {at:#x} leaves the text segment')
    return target


def _overwrites_reg(module, addr, names):
    """True when the instruction at addr writes one of names without reading any of them."""
    ins = list(module.md.disasm(bytes(module.image[addr:addr + 4]), addr))
    if len(ins) != 1:
        return False
    rd, wr = ins[0].regs_access()
    read = {ins[0].reg_name(r) for r in rd}
    written = {ins[0].reg_name(r) for r in wr}
    return bool(written & names) and not (read & names)


def _reg_dead_before_read(fn, start_idx, names):
    """True if every intra-function path from start_idx overwrites one of names before reading any of them."""
    ins = fn._decoded()
    n = len(ins)
    work, seen = [start_idx], set()
    while work:
        i = work.pop()
        while i < n:
            if i in seen:
                break
            seen.add(i)
            op = ins[i]
            rd, wr = op.regs_access()
            read = {op.reg_name(r) for r in rd}
            written = {op.reg_name(r) for r in wr}
            if read & names:
                return False
            if written & names:
                break
            w = fn.words[i]
            if w & 0xfc000000 == 0x94000000:   # direct bl: safe only if callee does not touch names
                tgt = fn.start + 4 * i + 4 * _signed(w & 0x3ffffff, 26)
                if tgt not in fn.module.functions:
                    return False
                base = {('v' + r[1:] if r[0] in 'bhsdqv' and r[1:].isdigit()
                         else 'x' + r[1:] if r[0] == 'w' and r[1:].isdigit() else r) for r in names}
                if Function(fn.module, tgt, []).uses(base):
                    return False
                i += 1
                continue
            if w & 0xfc000000 == 0x14000000:   # unconditional b
                t = i + _signed(w & 0x3ffffff, 26)
                if not 0 <= t < n:
                    return False
                i = t
                continue
            if w & 0xff000010 == 0x54000000 or w & 0x7e000000 == 0x34000000:   # b.cc / cbz / cbnz
                t = i + _signed((w >> 5) & 0x7ffff, 19)
                if not 0 <= t < n:
                    return False
                work.append(t)
                i += 1
                continue
            if w & 0x7e000000 == 0x36000000:   # tbz / tbnz
                t = i + _signed((w >> 5) & 0x3fff, 14)
                if not 0 <= t < n:
                    return False
                work.append(t)
                i += 1
                continue
            if op.mnemonic in ('br', 'blr', 'ret'):
                return False
            i += 1
        else:
            return False
    return True


def _adrp_mem_target(words, start, idx, low_opcode, scale):
    """Resolve adrp at idx + matching add/ldr/str within the next 8 words -> (target, lo_idx, lo_word) or None."""
    page = adrp(words[idx], start + 4 * idx)
    if page is None:
        return None
    rd, base = page
    for j in range(idx + 1, min(len(words), idx + 9)):
        u = words[j]
        if u & 0xffc00000 == low_opcode and ((u >> 5) & 31) == rd:
            return base + ((u >> 10) & 0xfff) * scale, j, u
        if u & 0x7c000000 == 0x14000000 or u & 0xfe000000 == 0xd6000000:
            break
    return None


def _find_interval_gpu(fn):
    """Verify sead::GameFrameworkNx::procFrame_ (anchor) and locate its two GPU-time debug gates."""
    module, words = fn.module, fn.words
    imports = {}
    for i, w in enumerate(words):
        if w & 0xfc000000 == 0x94000000:
            tgt = fn.start + 4 * i + 4 * _signed(w & 0x3ffffff, 26)
            sym = module._plt_import(tgt)
            if sym:
                imports.setdefault(sym, []).append(i)
    for req in ('_ZN2nn2oe16GetOperationModeEv', '_ZN2nn2oe18GetPerformanceModeEv'):
        if req not in imports:
            raise MatchError(f'BotW interval_gpu: missing expected import {req}')
    tick_calls = imports.get('_ZN2nn2os13GetSystemTickEv', [])
    if len(tick_calls) < 3:
        raise MatchError('BotW interval_gpu: expected at least three GetSystemTick calls')

    targets = fn.branch_targets()
    hits = []
    for i in range(1, len(words) - 4):
        w0, w1, w2 = words[i], words[i + 1], words[i + 2]
        if w0 & 0xff00001f != 0xb4000000:   # cbz x0, +skip
            continue
        skip = _signed((w0 >> 5) & 0x7ffff, 19) * 4
        if skip <= 12 or w1 & 0xfc000000 != 0x94000000:   # bl helper
            continue
        if w2 & 0xfff8001f != 0x36000000:   # tbz w0, #0, +(skip - 8)
            continue
        if _signed((w2 >> 5) & 0x3fff, 14) * 4 != skip - 8:
            continue
        # Preceding ldr x0, [xFlag] within 2 words.
        flag_reg = None
        for p in (i - 1, i - 2):
            if p >= 0 and words[p] & 0xfffffc1f == 0xf9400000:
                flag_reg = (words[p] >> 5) & 31
                break
        if flag_reg is None:
            continue
        site = fn.start + 4 * i
        if (site + 4) in targets or (site + 8) in targets:
            continue
        helper = site + 4 + 4 * _signed(w1 & 0x3ffffff, 26)
        hits.append((i, skip, flag_reg, helper, w0))
    if len(hits) != 2:
        raise MatchError(f'BotW interval_gpu: found {len(hits)} GPU-time gates (need 2)')
    if hits[0][2] != hits[1][2] or hits[0][3] != hits[1][3]:
        raise MatchError('BotW interval_gpu: the two GPU-time gates do not share flag and helper')
    # Gate 2 sits after storing GPU ticks to [xSelf, #0x220] and passes xSelf + 0x220 before GetSystemTick.
    i2, skip2 = hits[1][0], hits[1][1]
    pre2 = words[max(0, i2 - 4):i2]
    post2 = words[i2 + 3:i2 + skip2 // 4]
    str_self = next(((u >> 5) & 31 for u in pre2 if u & 0xffc00000 == 0xf9000000 and ((u >> 10) & 0xfff) * 8 == 0x220), None)
    if str_self is None:
        raise MatchError('BotW interval_gpu: gate 2 does not follow GPU tick store at +0x220')
    if (0x91088001 | (str_self << 5)) not in post2 or (i2 + skip2 // 4) not in tick_calls:
        raise MatchError('BotW interval_gpu: gate 2 does not feed max(CPU, GPU) before GetSystemTick')
    return [(4 * i, int(w0), B(0, 0xc)) for i, _, _, _, w0 in hits]


def _find_vtable_and_setter(module, gpu_start, relocated):
    """Locate sead::GameFrameworkNx's vtable from interval_gpu (+0xe8) and verify setter/getter."""
    slots = [s for s, t in relocated.items() if t == gpu_start]
    if len(slots) != 1:
        raise MatchError(f'BotW: expected one framework vtable slot for interval_gpu, found {len(slots)}')
    vtable = slots[0] - 0xe8
    floor = relocated.get(vtable + 0xe0)
    setter = relocated.get(vtable + 0x130)
    getter = relocated.get(vtable + 0x138)
    for label, addr in (('interval_floor', floor), ('setter', setter), ('getter', getter)):
        if addr not in module.functions:
            raise MatchError(f'BotW: framework vtable {label} ({addr!r}) is not a verified function')
    if len({floor, gpu_start, setter, getter}) != 4:
        raise MatchError('BotW: framework vtable entries are not distinct')

    # Verify getter: 8-byte thunk `add x0, x0, #ctrl_off; b <read>` where <read> is `ldr w0, [x0, #iv_off]; ret`.
    if module.functions[getter] != getter + 8:
        raise MatchError('BotW: interval getter is not an 8-byte controller thunk')
    g_w0, = struct.unpack_from('<I', module.image, getter)
    if g_w0 & 0xffc003ff != 0x91000000:
        raise MatchError('BotW: interval getter does not add controller offset to x0')
    ctrl_off = (g_w0 >> 10) & 0xfff
    read = _clock_branch(module, getter + 4, 0x14000000)
    if read not in module.functions or module.functions[read] != read + 8:
        raise MatchError('BotW: interval getter target is not an 8-byte reader')
    r_w0, r_w1 = struct.unpack_from('<2I', module.image, read)
    if r_w0 & 0xffc003ff != 0xb9400000 or r_w1 != 0xd65f03c0:
        raise MatchError('BotW: interval getter target does not read the controller interval')
    iv_off = ((r_w0 >> 10) & 0xfff) * 4

    # Verify setter: pushes frame (rejects 1.0.0's 8-byte tail thunk), adds ctrl_off, calls <write>
    # which accepts interval 1 (cmp w1, #1 + fmov s0, #1.0, rejecting 1.0.0's floor-2 clamp) and stores [x0, #iv_off].
    sfn = Function(module, setter, [])
    s_w0 = sfn.words[0]
    if s_w0 & 0xffc07fff != 0xa9807bfd or not (s_w0 & (1 << 21)):
        raise MatchError('BotW: setter does not open with stp x29, x30, [sp, #-frame]!')
    add_ctrl = 0x91000000 | (ctrl_off << 10)
    bl_idxs = [i for i, w in enumerate(sfn.words) if w & 0xfc000000 == 0x94000000]
    if len(bl_idxs) != 1 or add_ctrl not in sfn.words[:bl_idxs[0]]:
        raise MatchError('BotW: setter does not forward controller +0x228 to interval writer')
    write = _clock_branch(module, setter + 4 * bl_idxs[0])
    if write not in module.functions:
        raise MatchError('BotW: setter interval writer is not a verified function')
    wfn = Function(module, write, [])
    if (len(wfn.words) < 6 or wfn.words[-1] != 0xd65f03c0
            or wfn.words[-2] & 0xffffffe0 != (0xb9000000 | ((iv_off // 4) << 10))):
        raise MatchError('BotW: interval setter and getter do not share the controller interval')
    if 0x7100043f not in wfn.words or 0x1e2e1000 not in wfn.words:
        raise MatchError('BotW: interval writer does not accept interval 1 (e.g. 1.0.0 clamps at 2)')
    return vtable, floor, setter, int(s_w0)


def _find_interval_floor_cuts(module, floor_start, relocated):
    """Verify sead::GameFrameworkNx::runImpl_ and locate its 5 interval-floor cuts structurally."""
    freq_callers = module.callers('_ZN2nn2os22GetSystemTickFrequencyEv')
    if len(freq_callers) != 1:
        raise MatchError(f'BotW: expected one GetSystemTickFrequency caller, found {len(freq_callers)}')
    (writer_start, writer_calls), = freq_callers.items()
    wfn = Function(module, writer_start, writer_calls)
    freq_addr = None
    for i in range(writer_calls[0] // 4 + 1, len(wfn.words)):
        res = _adrp_mem_target(wfn.words, writer_start, i, 0xf9000000, 8)
        if res is not None and (res[2] & 31) == 0:   # str x0, [xR, #lo]
            freq_addr = res[0]
            break
    if freq_addr is None:
        raise MatchError('BotW: cannot locate system tick frequency global stored by initializer')

    fn = Function(module, floor_start, [])
    words = fn.words
    # Verify interval_floor reads tick frequency (direct or via GOT) and 0.9f rounding threshold.
    has_freq = has_09 = False
    for i in range(len(words)):
        res_got = _adrp_mem_target(words, floor_start, i, 0xf9400000, 8)
        if res_got is not None and (res_got[0] == freq_addr or relocated.get(res_got[0]) == freq_addr):
            has_freq = True
        res_f32 = _adrp_mem_target(words, floor_start, i, 0xbd400000, 4)
        if (res_f32 is not None and module.text_end <= res_f32[0] <= len(module.image) - 4
                and module.image[res_f32[0]:res_f32[0] + 4] == struct.pack('<f', 0.9)):
            has_09 = True
    if not has_freq:
        raise MatchError('BotW: interval controller does not read the system tick frequency')
    if not has_09:
        raise MatchError('BotW: interval controller does not read the 0.9f rounding threshold')
    # Verify virtual calls to vtable +0xe8 (procFrame_) and +0x130 (setWaitVsyncInterval).
    if not any(w & 0xfffffc00 == 0xf9407400 for w in words) or not any(w & 0xfffffc00 == 0xf9409800 for w in words):
        raise MatchError('BotW: interval controller missing virtual calls to procFrame_ (+0xe8) or setter (+0x130)')

    ones = [w & 31 for w in words if w & 0xffffffe0 == 0x1e2e1000 and 8 <= (w & 31) <= 15]
    twos = [w & 31 for w in words if w & 0xffffffe0 == 0x1e201000 and 8 <= (w & 31) <= 15]
    if len(ones) != 1 or len(twos) != 1:
        raise MatchError('BotW interval_floor: expected unique callee-saved 1.0f and 2.0f constants')
    s_one, s_two = ones[0], twos[0]

    # Cuts 1 & 2: candidate interval floor `fmov s0, s<two>; cmp w<cand>, #2; b.lt; scvtf s1, w0; scvtf s0, w<cand>; fcmp s0, s1`.
    cand_hits = []
    fmov_two = 0x1e204000 | (s_two << 5)
    fmov_one = 0x1e204000 | (s_one << 5)
    for i in range(len(words) - 5):
        if words[i] != fmov_two:
            continue
        w_cmp = words[i + 1]
        if w_cmp & 0xfffffc1f != 0x7100081f:   # cmp w<cand>, #2
            continue
        cand = (w_cmp >> 5) & 31
        if (words[i + 2] & 0xff00001f == 0x5400000b
                and words[i + 3] == 0x1e220001
                and words[i + 4] == (0x1e220000 | (cand << 5))
                and words[i + 5] == 0x1e212000):
            cand_hits.append((i, cand, w_cmp))
    if len(cand_hits) != 1:
        raise MatchError(f'BotW interval_floor: found {len(cand_hits)} candidate floor clamps (need 1)')
    (i_cand, cand_reg, w_cand_cmp), = cand_hits

    # Cut 4 & Cut 3: step-up target `cmp w<cur>, #3; ... str w<cur>, [xSelf, #0x270]; ... csel w<t>, w<cur>, w<r3>, gt; ... sub w<t>, w<t>, #1; str w<t>, [xSelf, #0x274]`.
    up_hits = []
    for i in range(len(words) - 6):
        w_cmp = words[i]
        if w_cmp & 0xfffffc1f != 0x71000c1f:   # cmp w<cur>, #3
            continue
        cur = (w_cmp >> 5) & 31
        win = words[i + 1:min(len(words), i + 9)]
        str_270 = [u for u in win if u & 0xfffffc1f == (0xb9027000 | cur)]
        csels = [u for u in win if u & 0xffe0ffe0 == (0x1a80c000 | (cur << 5))]
        if len(str_270) != 1 or len(csels) != 1:
            continue
        self_reg = (str_270[0] >> 5) & 31
        csel = csels[0]
        tmp_reg, r3_reg = csel & 31, (csel >> 16) & 31
        if not (19 <= r3_reg <= 28):
            continue
        sub1 = 0x51000400 | (tmp_reg << 5) | tmp_reg
        str_274 = 0xb9027400 | (self_reg << 5) | tmp_reg
        if sub1 in win and str_274 in win:
            up_hits.append((i, cur, r3_reg, self_reg, w_cmp))
    if len(up_hits) != 1:
        raise MatchError(f'BotW interval_floor: found {len(up_hits)} step-up clamps (need 1)')
    (i_up, cur_reg, r3_reg, self_reg, w_up_cmp), = up_hits

    # Cut 3: unique `mov w<r3>, #3` initializing r3_reg (and no other write to r3_reg outside prologue/epilogue).
    mov3 = 0x52800060 | r3_reg
    mov2 = 0x52800040 | r3_reg
    r3_inits = [i for i, w in enumerate(words) if w == mov3]
    if len(r3_inits) != 1:
        raise MatchError(f'BotW interval_floor: found {len(r3_inits)} mov w{r3_reg},#3 initializers (need 1)')
    i_r3 = r3_inits[0]
    r3_names = {f'x{r3_reg}', f'w{r3_reg}'}
    for idx, op in enumerate(fn._decoded()):
        if idx == i_r3 or op.mnemonic in ('stp', 'ldp', 'str', 'ldr'):
            continue
        _, wr = op.regs_access()
        if {op.reg_name(r) for r in wr} & r3_names:
            raise MatchError(f'BotW interval_floor: unexpected write to w{r3_reg} at {op.address:#x}')

    # Cut 5: step-down stop `ldr w<t>, [xSelf, #0x274]; cmp w<t>, #3; str w<t>, [xSelf, #0x270]; b.lt`.
    dn_hits = []
    for i in range(1, len(words) - 2):
        w_ld = words[i - 1]
        if w_ld & 0xffffffe0 != (0xb9427400 | (self_reg << 5)):
            continue
        t = w_ld & 31
        w_cmp = words[i]
        if (w_cmp == (0x71000c1f | (t << 5))
                and words[i + 1] == (0xb9027000 | (self_reg << 5) | t)
                and words[i + 2] & 0xff00001f == 0x5400000b):
            dn_hits.append((i, t, w_cmp))
    if len(dn_hits) != 1:
        raise MatchError(f'BotW interval_floor: found {len(dn_hits)} step-down stops (need 1)')
    (i_dn, dn_reg, w_dn_cmp), = dn_hits

    return [
        (4 * i_cand, fmov_two, fmov_one),
        (4 * (i_cand + 1), int(w_cand_cmp), 0x7100041f | (cand_reg << 5)),
        (4 * i_r3, mov3, mov2),
        (4 * i_up, int(w_up_cmp), 0x7100081f | (cur_reg << 5)),
        (4 * i_dn, int(w_dn_cmp), 0x7100081f | (dn_reg << 5)),
    ]


def _resolve_vfr_in_caller(module, cfn, call_off, relocated):
    """Trace `mov x0, xObj` right before `bl update` back to the VFR singleton BSS slot."""
    words = cfn.words
    call_i = call_off // 4
    obj_reg = None
    for i in range(call_i - 1, max(-1, call_i - 6), -1):
        w = words[i]
        if w & 0xffe0ffff == 0xaa0003e0:   # mov x0, x<obj>
            obj_reg = (w >> 16) & 31
            break
    if obj_reg is None:
        raise MatchError(f'BotW: caller at {cfn.start + call_off:#x} does not pass VFR pointer in x0')
    # Find `ldr x<obj>, [x<slot>]` before mov x0, x<obj>.
    slot_reg, slot_i = None, None
    for j in range(i - 1, max(-1, i - 16), -1):
        w = words[j]
        if w & 0xfffffc1f == (0xf9400000 | obj_reg):   # ldr x<obj>, [x<slot>, #0]
            slot_reg, slot_i = (w >> 5) & 31, j
            break
    if slot_reg is None:
        raise MatchError(f'BotW: cannot trace VFR pointer load in caller {cfn.start:#x}')
    # Trace x<slot> back to `adrp + add` (direct BSS) or `adrp + ldr` (GOT -> relocated).
    for k in range(slot_i - 1, max(-1, slot_i - 40), -1):
        if words[k] & 0x9f00001f != (0x90000000 | slot_reg):
            continue
        res_add = _adrp_mem_target(words, cfn.start, k, 0x91000000, 1)
        if res_add is not None and (res_add[2] & 31) == slot_reg:
            return res_add[0]
        res_got = _adrp_mem_target(words, cfn.start, k, 0xf9400000, 8)
        if res_got is not None and (res_got[2] & 31) == slot_reg and res_got[0] in relocated:
            return relocated[res_got[0]]
    raise MatchError(f'BotW: cannot resolve VFR global address in caller {cfn.start:#x}')


def _find_vfr_update(module, starts, relocated):
    """Locate ksys::VFR::updateInterval via its two virtual-getter callers and verify all callers + BSS singleton."""
    text = module.text
    v138_targets = {}
    for i in range(len(text) - 6):
        w = text[i]
        if w & 0xfffffc00 != 0xf9409c00:   # ldr xR, [xB, #0x138]
            continue
        r = w & 31
        for j in range(i + 1, min(len(text) - 3, i + 4)):
            if text[j] == (0xd63f0000 | (r << 5)):   # blr xR
                for k in range(j + 1, min(len(text), j + 6)):
                    if text[k] & 0xfc000000 == 0x94000000:
                        if 0x2a0003e1 in text[j + 1:k]:   # mov w1, w0
                            tgt = 4 * k + 4 * _signed(text[k] & 0x3ffffff, 26)
                            v138_targets.setdefault(tgt, []).append(4 * k)
                        break
                break
    if len(v138_targets) != 1:
        raise MatchError(f'BotW: found {len(v138_targets)} VFR update candidates via getter vtable +0x138 (need 1)')
    (update, call_sites), = v138_targets.items()
    if update not in module.functions or len(call_sites) != 2:
        raise MatchError(f'BotW: expected VFR update with 2 getter-fed callers, got {len(call_sites)}')

    # Verify no other direct caller, tail branch, or address-taken pointer enters update.
    incoming = [4 * i for i, w in enumerate(text)
                if w & 0x7c000000 == 0x14000000 and (i + _signed(w & 0x3ffffff, 26)) * 4 == update]
    if set(incoming) != set(call_sites) or update in relocated.values():
        raise MatchError('BotW: unexpected callers of the VFR update')

    # Verify update's prologue and VFR override/ratio layout (+0x29 flag, +0x2c interval, +0x30/+0x3c ratio, +0x150 base).
    ufn = Function(module, update, [])
    u_w0 = ufn.words[0]
    if u_w0 & 0xffc07fff != 0xa9807bfd or not (u_w0 & (1 << 21)):
        raise MatchError('BotW: VFR update does not open with stp x29, x30, [sp, #-frame]!')
    has_override = (any(w & 0xffffffe0 == 0x3940a400 for w in ufn.words[:16])     # ldrb w?, [x0, #0x29]
                    and any(w & 0xffffffe0 == 0xb9402c00 for w in ufn.words[:16]) # ldr  w?, [x0, #0x2c]
                    and any(w & 0xffe0ffe0 == 0x1a800020 for w in ufn.words[:24])) # csel w?, w1, w?, eq
    has_ratio = (any(w & 0xfffffc00 == 0xbd415000 for w in ufn.words)             # ldr  s?, [x?, #0x150]
                 and any(w & 0xfffffc00 == 0xbd003000 for w in ufn.words)         # str  s?, [x?, #0x30]
                 and any(w & 0xfffffc00 == 0xbd003c00 for w in ufn.words))        # str  s?, [x?, #0x3c]
    if not (has_override and has_ratio):
        raise MatchError('BotW: VFR update does not match expected override and ratio fields')
    # fcmp s1,s0; strb w8,[x19,#0x28]; b.eq +8; str s1,[x19,#0x3c]: the new ratio (s1) against the last frame's, before it is stored
    ratio = [4 * i for i in range(len(ufn.words) - 3) if tuple(int(w) for w in ufn.words[i:i + 4]) == (0x1e202020, 0x3900a268, 0x54000040, 0xbd003e61)]
    if len(ratio) != 1:
        raise MatchError(f'BotW: found {len(ratio)} places where the VFR update stores its ratio (need 1)')

    # Resolve the global VFR singleton in every caller and verify they agree inside BSS.
    vfrs = set()
    for c in call_sites:
        cs = _fn_of(starts, module.functions, c)
        if cs is None:
            raise MatchError(f'BotW: VFR caller at {c:#x} is not inside a verified function')
        vfrs.add(_resolve_vfr_in_caller(module, Function(module, cs, []), c - cs, relocated))
    if len(vfrs) != 1:
        raise MatchError('BotW: the two VFR updates do not load the same global instance')
    vfr, = vfrs
    mod0, = struct.unpack_from('<I', module.image, 4)
    bss_lo, bss_hi = struct.unpack_from('<ii', module.image, mod0 + 8)
    if vfr & 7 or not mod0 + bss_lo <= vfr <= mod0 + bss_hi - 8:
        raise MatchError(f'BotW: VFR global {vfr:#x} is outside BSS')
    return update, vfr, int(u_w0), ratio[0]


def _find_menu_repeat(module, relocated):
    """Locate sead::ControllerBase::updateDerivativeParams_ via its fmodf call and 1.0f step load."""
    hits = []
    for start, call_offs in module.callers('fmodf').items():
        fn = Function(module, start, call_offs)
        words = fn.words
        targets = fn.branch_targets()
        for off in call_offs:
            ci = off // 4
            if ci < 12 or ci + 2 >= len(words):
                continue
            # Immediately after bl fmodf: `fcmp s0, s<step>; b.pl`.
            w_cmp, w_br = words[ci + 1], words[ci + 2]
            if w_cmp & 0xffe0ffff != 0x1e202000 or w_br & 0xff00001f != 0x54000005:
                continue
            step_reg = (w_cmp >> 16) & 31
            if not (8 <= step_reg <= 15):
                continue
            # Before bl fmodf: `fsub s0, s<cnt>, s0; fcmp s0, #0.0; ... ucvtf s1, w?`.
            pre = words[ci - 8:ci]
            if 0x1e202008 not in pre or not any(u & 0xfffffc1f == 0x1e230001 for u in pre):
                continue
            # Before the loop: `ldr s<step>, [x<base>]` loading relocated 1.0f.
            for j in range(ci - 1, max(-1, ci - 32), -1):
                w_ld = words[j]
                if w_ld & 0xfffffc1f != (0xbd400000 | step_reg):
                    continue
                base_reg = (w_ld >> 5) & 31
                if base_reg >= 19:
                    continue
                # Trace x<base> back to GOT -> 1.0f literal (or direct rodata 1.0f).
                lit = None
                for k in range(j - 1, max(-1, j - 8), -1):
                    res = _adrp_mem_target(words, start, k, 0xf9400000, 8)
                    if res is not None and (res[2] & 31) == base_reg and res[0] in relocated:
                        lit = relocated[res[0]]
                        break
                if (lit is None or lit < module.text_end or lit + 4 > len(module.image)
                        or module.image[lit:lit + 4] != struct.pack('<f', 1.0)):
                    continue
                site_addr = start + 4 * j
                if site_addr in targets:
                    continue
                if not _overwrites_reg(module, site_addr + 4, {f'x{base_reg}', f'w{base_reg}'}):
                    continue
                if not _reg_dead_before_read(fn, j + 1, {'s0', 'd0', 'q0', 'v0'}):
                    continue
                hits.append((start, 4 * j, int(w_ld), base_reg, step_reg))
                break
    if len(hits) != 1:
        raise MatchError(f'BotW menu: found {len(hits)} held-button repeat sites (need 1)')
    return hits[0]


def _find_havok_worlds(module, starts, relocated):
    """Locate the two Havok hkpWorld deactivation counter blocks (ST and MT)."""
    text = module.text
    hits = []
    for i in range(len(text) - 21):
        w0 = text[i]
        if w0 & 0xfffffc00 != 0x394fbc00:   # ldrb wA, [xW, #0x3ef]
            continue
        wA, xW = w0 & 31, (w0 >> 5) & 31
        if xW != 8 or wA in (8, 9, 31):
            continue
        # add w9, wA, #1; add wA, wA, #5; strb w9, [x8, #0x3ef]
        if (text[i + 1] != (0x11000409 | (wA << 5))
                or text[i + 2] != (0x11001400 | (wA << 5) | wA)
                or text[i + 3] != 0x390fbd09):
            continue
        # Locate `and w9, w9, #0xf; cbnz w9, <skip>` followed by #0x3ee toggle and `strb wzr, [x8, #0x3ef]`.
        win = text[i + 4:i + 22]
        if 0x394fb500 | wA not in win or (0x52000100 | (wA << 5) | wA) not in win or (0x521f0100 | (wA << 5) | wA) not in win:
            continue
        andf = next((k for k, u in enumerate(win) if u == 0x12000d29), None)
        if andf is None or andf + 5 >= len(win):
            continue
        cbnz = win[andf + 1]
        if cbnz & 0xff00001f != 0x35000009:
            continue
        skip_target = 4 * (i + 4 + andf + 1) + 4 * _signed((cbnz >> 5) & 0x7ffff, 19)
        skip_i = skip_target // 4
        if skip_i <= i + 4 + andf + 2 or skip_i > i + 26:
            continue
        if text[skip_i - 1] != 0x390fbd1f:   # strb wzr, [x8, #0x3ef]
            continue
        site = 4 * i
        fn_start = _fn_of(starts, module.functions, site)
        if fn_start is None or skip_target >= module.functions[fn_start]:
            continue
        fn = Function(module, fn_start, [])
        # No branch from outside the counter block may land inside it.
        if any(not (site <= fn.start + 4 * j < skip_target)
               and (br := _relative(u)) is not None
               and site < fn.start + 4 * j + br[1] < skip_target
               for j, u in enumerate(fn.words)):
            continue
        hits.append((fn_start, site - fn_start, int(w0), skip_target - site))
    if len(hits) != 2 or hits[0][0] == hits[1][0]:
        raise MatchError(f'BotW Havok world: found {len(hits)} deactivation counter functions (need 2)')
    rel_targets = set(relocated.values())
    if (hits[0][0] in rel_targets) != (hits[1][0] in rel_targets):
        mt, st = (hits[0], hits[1]) if hits[0][0] in rel_targets else (hits[1], hits[0])
    else:
        st, mt = sorted(hits)
    return {'world_st': st, 'world_mt': mt}


def _find_havok_bodies(module, starts):
    """Locate the two Havok hkpMotion +0xd body deactivation functions (free and constrained)."""
    text = module.text
    hits = []
    for i in range(len(text) - 8):
        w0 = text[i]
        if w0 & 0xfffffc1f != 0x39403408:   # ldrb w8, [xM, #0xd]
            continue
        xm = (w0 >> 5) & 31
        if xm in (8, 9, 10, 11, 31):
            continue
        if (text[i + 1] != 0x11000508
                or text[i + 2] != (0x39003408 | (xm << 5))
                or text[i + 3] != 0x12000509
                or text[i + 4] & 0xff00001f != 0x35000009):
            continue
        site = 4 * i
        skip_target = 4 * (i + 4) + 4 * _signed((text[i + 4] >> 5) & 0x7ffff, 19)
        skip_off = skip_target - site
        if not (0x100 <= skip_off <= 0x300):
            continue
        fn_start = _fn_of(starts, module.functions, site)
        if fn_start is None or skip_target + 8 > module.functions[fn_start]:
            continue
        skip_i = skip_target // 4
        # Confirm body deactivation block tail (0x100 cap, zeroing +0xd) and skip target overwrites w8/w9.
        body = text[i + 5:skip_i]
        if 0x12000d09 not in body or 0x7104011f not in body or (0x3900341f | (xm << 5)) not in body:
            continue
        if not (_overwrites_reg(module, skip_target, {'w8', 'x8'})
                and _overwrites_reg(module, skip_target + 4, {'w9', 'x9'})):
            continue
        # Locate hkpSolverInfo* stack/frame load beside `ldrb wC, [xM, #0xcc]` + `add x?, xS, xC, lsl #5` + `#0x74`.
        load_hits = []
        for k in range(i + 5, skip_i - 4):
            if text[k] & 0xffffffe0 != (0x39433000 | (xm << 5)):   # ldrb wC, [xM, #0xcc]
                continue
            wc = text[k] & 31
            for m in range(k + 1, min(skip_i - 2, k + 5)):
                wm = text[m]
                is_fp = wm & 0xffe00fe0 == 0xf84003a0    # ldur xS, [x29, #simm9]
                is_sp = wm & 0xffc003e0 == 0xf94003e0    # ldr  xS, [sp, #imm]
                if not (is_fp or is_sp):
                    continue
                xs = wm & 31
                after = text[m + 1:min(skip_i, m + 5)]
                has_class = any(u & 0xffffffe0 == (0x8b001400 | (wc << 16) | (xs << 5)) for u in after)
                has_74 = any(u & 0xffc00000 == 0x91000000 and ((u >> 10) & 0xfff) == 0x74 for u in after)
                if has_class and has_74:
                    load_hits.append((m, int(wm), is_fp))
        if len(load_hits) != 1:
            continue
        (load_idx, load_word, is_fp), = load_hits
        # Verify sp/x29 are untouched between site and the stack/frame load.
        fn = Function(module, fn_start, [])
        base_names = {'x29', 'fp'} if is_fp else {'sp'}
        rel_site, rel_load = (site - fn_start) // 4, (4 * load_idx - fn_start) // 4
        if any({op.reg_name(r) for r in op.regs_access()[1]} & base_names for op in fn._decoded()[rel_site:rel_load]):
            continue
        load_x8 = (load_word & ~0x1f) | 8
        hits.append((fn_start, site - fn_start, int(w0), load_x8, skip_off, is_fp))
    if len(hits) != 2 or hits[0][0] == hits[1][0]:
        raise MatchError(f'BotW Havok body: found {len(hits)} deactivation functions (need 2)')
    if hits[0][5] != hits[1][5]:
        bf, bc = (hits[0], hits[1]) if hits[0][5] else (hits[1], hits[0])
    else:
        bf, bc = sorted(hits)
    return {'body_free': bf[:5], 'body_constr': bc[:5]}


def find_clock(fn):
    """Locate all BotW VFR, interval controller, menu repeat, and Havok deactivation sites structurally."""
    from ue_region import plt_stubs
    module = fn.module
    starts = sorted(module.functions)
    try:
        relocated = got_values(module.image)
    except (KeyError, IndexError, ValueError, struct.error) as e:
        raise MatchError(f'BotW: cannot read relocations: {e}') from e

    gpu_cuts = _find_interval_gpu(fn)
    _, floor, setter, setter_w0 = _find_vtable_and_setter(module, fn.start, relocated)
    floor_cuts = _find_interval_floor_cuts(module, floor, relocated)
    update, vfr, update_w0, ratio = _find_vfr_update(module, starts, relocated)
    menu_start, menu_off, menu_orig, menu_base, menu_step = _find_menu_repeat(module, relocated)
    worlds = _find_havok_worlds(module, starts, relocated)
    bodies = _find_havok_bodies(module, starts)

    powf = plt_stubs(module.image, module.text_end, 'powf')
    if len(powf) != 1:
        raise MatchError('BotW: expected one powf import for Havok deactivation scaling')
    powf_plt = powf.pop()

    found = {
        'vfr': vfr - fn.start,
        'powf': powf_plt - fn.start,
        'gpu_cuts': gpu_cuts,
        'floor_cuts': floor_cuts,
        'setter_w0': setter_w0,
        'update_w0': update_w0,
        'ratio': ratio,
        'menu': (menu_off, menu_orig, menu_base, menu_step),
        'world_st': worlds['world_st'][1:],
        'world_mt': worlds['world_mt'][1:],
        'body_free': bodies['body_free'][1:],
        'body_constr': bodies['body_constr'][1:],
    }
    others = {
        'update': update,
        'interval_floor': floor,
        'setter': setter,
        'menu': menu_start,
        'world_st': worlds['world_st'][0],
        'world_mt': worlds['world_mt'][0],
        'body_free': bodies['body_free'][0],
        'body_constr': bodies['body_constr'][0],
    }
    return found, others


_floor_reasons = (
    'lower bound of the candidate interval (float): 2.0 → 1.0',
    'lower bound of the candidate interval (int): 2 → 1',
    'step-down target recorded when stepping up (init): 3 → 2',
    'step-down target recorded when stepping up (cmp): 3 → 2',
    'stepping down stops at < 3 → at < 2',
)
_gpu_reasons = (
    'interval controller always takes the GPU time path (CPU span timing): cbz x0 → b +0xc',
    'interval controller always takes the GPU time path (takes max(CPU span, GPU time)): cbz x0 → b +0xc',
)


# The setter is called once per frame; deliver the host's whole-vsync interval
# unless the game's VFR override is active.
def clock_step(ctx):
    # Opening the native interval floor also needs the clock and menu to keep
    # normal speed. The finder verifies all owners before the first write.
    here, emit, state = ctx.here, ctx.emit, ctx.state
    owners, f = ctx.others, ctx.found
    vfr = ctx.base + f['vfr']

    def words(site, *values):
        ctx.site(site, struct.pack(f'<{len(values)}I', *values).hex())

    for (off, orig, repl), why in zip(f['floor_cuts'], _floor_reasons):
        site = owners['interval_floor'] + off
        words(site, orig)
        ctx.put(site, [repl], why)
    for (off, orig, repl), why in zip(f['gpu_cuts'], _gpu_reasons):
        site = ctx.base + off
        words(site, orig)
        ctx.put(site, [repl], why)

    def if_zero(reg, to, wide=False):
        # CBNZW and CBZ have the same immediate encoding. sf selects the X register.
        emit((CBNZW(reg, here(), to) ^ (1 << 24)) | (int(wide) << 31))

    # Rejoin the original function with its original arguments when no host step is available.
    def entry(site, w0):
        words(site, w0)
        original = here(); emit(w0); emit(B(here(), site + 4))
        return original

    site = owners['setter']
    original = entry(site, f['setter_w0'])
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9400211)   # target
    if_zero(17, original)
    emit(ADRP(17, here(), vfr)); emit(LDRX(17, 17, (vfr & 0xfff) // 8))
    if_zero(17, original, wide=True)
    emit(0x3940a631); emit(CBNZW(17, here(), original))   # the game fixes its interval
    emit(0xb9402211); emit(CBNZW(17, here(), here() + 20))   # host step at +0x20
    emit(0xb9404611); if_zero(17, original)               # none: a free rate at +0x44 (nvn_fstep.h FSTEP_FREE_OFF)?
    emit(0x52800021); emit(B(here(), original))           # w1 = 1: the shortest interval for the game's integer readers; the ratio is set in the update below
    for w in (0x2a1103e1, 0xf9401a11, 0x8b214231, 0xf9001a11):   # w1 = step; count the whole units at +0x30
        emit(w)
    emit(B(here(), original))
    ctx.put(site, [B(site, start)], 'setWaitVsyncInterval: deliver the host whole-vsync interval')

    site = owners['update']
    original = entry(site, f['update_w0'])
    fixed = here(); emit(0xb9402c11); emit(0xb9002611); emit(B(here(), original))   # publish VFR +0x2c for the host
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9400211)
    if_zero(17, original)
    emit(0x3940a411); emit(CBNZW(17, here(), fixed))   # override can start before the next setter call
    emit(0xb900261f)                                   # no game-fixed interval
    emit(B(here(), original))
    ctx.put(site, [B(site, start)], 'VFR::updateInterval: publish its own fixed step for the host')

    # A free rate (state +0x44, frames a second): this frame's ratio is 30 / rate instead of interval / 2. Only s1 changes, so +0x30 keeps
    # interval / 2 for the first frame after it. The game's own fixed step (+0x29) stays.
    site = owners['update'] + f['ratio']
    words(site, 0x1e202020)
    start = here()
    emit(0x3940a670); emit(CBNZW(16, here(), here() + 28))   # ldrb w16,[x19,#0x29]
    emit(ADRP(16, here(), state))
    for w in (0xbd404602,      # ldr s2,[x16,#0x44]
              0x1e202048,      # fcmp s2,#0.0
              0x54000060,      # b.eq (+3)
              0x1e27d003,      # fmov s3,#30.0
              0x1e221861,      # fdiv s1,s3,s2
              0x1e202020):     # fcmp s1,s0
        emit(w)
    emit(B(here(), site + 4))
    ctx.put(site, [B(site, start)], 'VFR::updateInterval: the ratio of a free rate')

    # The held-button repeat tests fmod(count - delay, pulse) against its running
    # increment. Use the live VFR ratio, retaining the game's 1.0f when unavailable.
    menu_off, menu_orig, menu_base, menu_step = f['menu']
    site = owners['menu'] + menu_off
    words(site, menu_orig)
    start = here(); emit(menu_orig)
    emit(ADRP(menu_base, here(), vfr)); emit(LDRX(menu_base, menu_base, (vfr & 0xfff) // 8))
    for w in (0xb40000a0 | menu_base,          # cbz x<base>,back (+5)
              0xbd403c00 | (menu_base << 5),   # ldr s0,[x<base>,#0x3c]  its ratio
              0x1e202008,                      # fcmp s0,#0.0
              0x5400004d,                      # b.le back (+2)
              0x1e204000 | menu_step):         # fmov s<step>,s0
        emit(w)
    emit(B(here(), site + 4))   # back
    ctx.put(site, [B(site, start)], 'held-button counts step by the VFR ratio (menu repeat in game time at any frame step)')

    # Havok island deactivation and slow-body velocity damping/zeroing run once per
    # rendered frame calibrated for 30 fps. At 60 fps, deactivation counters
    # (hkpWorld +0x3ef, hkpMotion +0xd) halve the sleep window (0.8 s -> 0.4 s),
    # while hkSolveConstraints applies per-step slow-body damping
    # (hkpWorld +0x314 + i*0x20 + 8) twice as often and zeros velocities below the
    # 30 fps cutoff (+0xc). Pace both counters to 30 Hz console steps via a per-world
    # table in the state page (+0x340, 8 x 128-byte slots) and scale each class by
    # powf(mult, r) and sleep * r from the live VFR ratio (<= 30 fps stays bit-exact).
    # Shared helper: input x8 = hkpWorld *; output w9 = tick (0 or 1); preserves all
    # other non-platform GPRs, q0..q31 and NZCV (x18 untouched per Darwin ABI).
    # Assembled and verified with clang -target arm64-apple-macos.
    havok_tick = here()
    for w in (
        0xd10b43ff, 0xa9007bfd, 0x910003fd, 0xa90107e0, 0xa9020fe2, 0xa90317e4, 0xa9041fe6, 0xa9052be8,
        0xa90633eb, 0xa9073bed, 0xa90843ef, 0xa9094ff1, 0xa90a57f4, 0xa90b5ff6, 0xd53b420a, 0xa90c2bf8,
        0xad0687e0, 0xad078fe2, 0xad0897e4, 0xad099fe6, 0xad0aa7e8, 0xad0bafea, 0xad0cb7ec, 0xad0dbfee,
        0xad0ec7f0, 0xad0fcff2, 0xad10d7f4, 0xad11dff6, 0xad12e7f8, 0xad13effa, 0xad14f7fc, 0xad15fffe,
        0xaa0803f4, 0xb4000ab4,
        'adrp_state',
        0x910d0273, 0x52800115, 0xc8dffe6a, 0xeb14015f, 0x540001c0, 0xb500012a, 0xc85ffe6a, 0xb500008a,
        0xc80bfe74, 0x35ffffab, 0x14000008, 0xd5033f5f, 0xeb14015f, 0x540000a0, 0x91020273, 0x710006b5,
        0x54fffe41, 0x14000042, 0x1e2e1008, 0x1e2e1009,
        'adrp_vfr', 'ldr_vfr',
        0xb40000ea, 0xbd403d40, 0x1e202008, 0x5400008d, 0x1e292000, 0x5400004c, 0x1e204008, 0xbd401660,
        0x1e282800, 0x5297ceea, 0x72a7efea, 0x1e270141, 0x1e212000, 0x1a9fb7f6, 0x34000096, 0x1e293800,
        0x2f00e402, 0x1e224800, 0xbd001660, 0x9100426a, 0x889ffd56, 0x910ac28b, 0xf940066c, 0xeb0b019f,
        0x54000060, 0x9100226a, 0xc89ffd4b, 0xbd401a6a, 0x52800015, 0x910c7297, 0x91008278, 0xf94002ea,
        0x1e202148, 0x54000080, 0xf9401b0b, 0xeb0b015f, 0x54000060, 0xf900030a, 0x14000003, 0x1e2a2100,
        0x540001a0, 0x2d402f00, 0x1e292100, 0x54000100, 0x1e28096b, 0x1e292000, 0x540000a0, 0x1e202008,
        0x5400006d, 0x1e204101,
        'bl_powf',
        0x2d002ee0, 0x2d062f00, 0x910082f7, 0x91002318, 0x110006b5, 0x71001abf, 0x54fffccb, 0xbd001a68,
        0x2a1603e9, 0x14000002, 0x52800029, 0xad55fffe, 0xad54f7fc, 0xad53effa, 0xad52e7f8, 0xad51dff6,
        0xad50d7f4, 0xad4fcff2, 0xad4ec7f0, 0xad4dbfee, 0xad4cb7ec, 0xad4bafea, 0xad4aa7e8, 0xad499fe6,
        0xad4897e4, 0xad478fe2, 0xad4687e0, 0xa94c2bf8, 0xd51b420a, 0xa94b5ff6, 0xa94a57f4, 0xa9494ff1,
        0xa94843ef, 0xa9473bed, 0xa94633eb, 0xa9452be8, 0xa9441fe6, 0xa94317e4, 0xa9420fe2, 0xa94107e0,
        0xa9407bfd, 0x910b43ff, 0xd65f03c0,
    ):
        if w == 'adrp_state': emit(ADRP(19, here(), state))
        elif w == 'adrp_vfr': emit(ADRP(10, here(), vfr))
        elif w == 'ldr_vfr': emit(LDRX(10, 10, (vfr & 0xfff) // 8))
        elif w == 'bl_powf': emit(BL(here(), ctx.base + f['powf']))
        else: emit(w)
    for owner, why in (
        ('world_st', 'Havok ST world step: pace deactivation counter at 30 Hz and scale slow-body classes'),
        ('world_mt', 'Havok MT world step: pace deactivation counter at 30 Hz and scale slow-body classes'),
    ):
        off, orig_ldrb, skip_off = f[owner]
        site = owners[owner] + off
        words(site, orig_ldrb)
        start = here()
        emit(0xa9bf7bf0)                  # stp x16, x30, [sp, #-16]!
        emit(BL(here(), havok_tick))      # w9 = tick (0 or 1)
        emit(0xa8c17bf0)                  # ldp x16, x30, [sp], #16
        emit(0x35000049)                  # cbnz w9, .+8
        emit(B(here(), site + skip_off))  # tick == 0 -> skip world deactivation counter
        emit(orig_ldrb)                   # original ldrb w10, [x8, #0x3ef]
        emit(B(here(), site + 4))
        ctx.put(site, [B(site, start)], why)
    for owner, why in (
        ('body_free', 'Havok unconstrained body step: pace deactivation check to world 30 Hz tick'),
        ('body_constr', 'Havok constrained body step: pace deactivation check to world 30 Hz tick'),
    ):
        off, orig_ldrb, load_x8, skip_off = f[owner]
        site = owners[owner] + off
        words(site, orig_ldrb)
        start = here()
        for w in (
            load_x8,                      # ldur/ldr x8, [x29/sp, #...] (hkpSolverInfo *) before sp changes
            0xa9bf2fea,                   # stp x10, x11, [sp, #-16]!
            0xb40001e8,                   # cbz x8, run_check (+15 insns)
            'adrp_state',                 # adrp x9, state
            0x910d0129, 0x5280010b,       # add x9, x9, #0x340; mov w11, #8
            0xf940052a, 0xcb08014a, 0xb40000aa, 0x91020129, 0x5100056b, 0x35ffff6b, 0x14000005,
            0xb940112a, 0x3500006a, 0xa8c12fea, 'b_skip',
            0xa8c12fea, orig_ldrb, 'b_back',
        ):
            if w == 'adrp_state': emit(ADRP(9, here(), state))
            elif w == 'b_skip': emit(B(here(), site + skip_off))
            elif w == 'b_back': emit(B(here(), site + 4))
            else: emit(w)
        ctx.put(site, [B(site, start)], why)


_reviewed_190 = {
    'vfr': 0xd6d0b8,
    'powf': 0x479768,
    'gpu_cuts': [(0x144, 0xb40000c0, 0x14000003), (0x19c, 0xb40000c0, 0x14000003)],
    'floor_cuts': [
        (0x100, 0x1e204160, 0x1e204140),
        (0x104, 0x71000b7f, 0x7100077f),
        (0x050, 0x52800078, 0x52800058),
        (0x13c, 0x71000d1f, 0x7100091f),
        (0x188, 0x71000d3f, 0x7100093f),
    ],
    'setter_w0': 0xa9be7bfd,
    'update_w0': 0xa9be7bfd,
    'ratio': 0xb4,
    'menu': (0x98, 0xbd400108, 8, 8),
    'world_st': (0x238, 0x394fbd0a, 0x54),
    'world_mt': (0x410, 0x394fbd0a, 0x54),
    'body_free': (0xb8c, 0x39403688, 0xf85883a8, 0x204),
    'body_constr': (0x74c, 0x39403748, 0xf9401fe8, 0x204),
}

MATCH_FRAME_STEP = {'main': [
    {'name': 'VFR frame step',
     'calls': '_ZN2nn2oe25TryPopNotificationMessageEPj',
     'others': ('update', 'interval_floor', 'setter', 'menu', 'world_st', 'world_mt', 'body_free', 'body_constr'),
     'find': find_clock, 'stub': clock_step, 'reviewed': [_reviewed_190]},   # 1.9.0
]}


def locate_render_scale(module):
    """Locate BotW's dynamic-resolution apply block via the uking_dynamic_resolution_ratio uniform string."""
    img, te, text = module.image, module.text_end, module.text
    needle = b'uking_dynamic_resolution_ratio\x00'
    pos = img.find(needle, te)
    if pos < 0 or img.find(needle, pos + 1) >= 0:
        raise MatchError('BotW render scale: expected unique uking_dynamic_resolution_ratio string')
    starts = sorted(module.functions)
    hits = []
    for i in range(len(text) - 1):
        if text[i] & 0x9f000000 != 0x90000000 or adrp_add_target(img, 4 * i) != pos:
            continue
        fn_start = _fn_of(starts, module.functions, 4 * i)
        if fn_start is None:
            continue
        fn = Function(module, fn_start, [])
        words = fn.words
        ref_i = (4 * i - fn_start) // 4
        # Scan backward inside the apply block for `ldrb wF, [xSelf, #0x280]; tbnz wF, #4, apply; b skip`.
        for k in range(ref_i - 1, max(0, ref_i - 64), -1):
            w_tbnz = words[k]
            if w_tbnz & 0xfff80000 != 0x37200000:   # tbnz wF, #4, apply
                continue
            wf = w_tbnz & 31
            w_ldrb = words[k - 1]
            if w_ldrb & 0xfffffc1f != (0x394a0000 | wf):   # ldrb wF, [xSelf, #0x280]
                continue
            self_reg = (w_ldrb >> 5) & 31
            w_b = words[k + 1]
            if w_b & 0xfc000000 != 0x14000000:   # b skip_target
                continue
            apply_i = k + _signed((w_tbnz >> 5) & 0x3fff, 14)
            skip_i = (k + 1) + _signed(w_b & 0x3ffffff, 26)
            if not (k + 4 <= apply_i < ref_i < skip_i < len(words)):
                continue
            # Forced 0.5 / 0.75 selector between skip_site + 4 and apply_site gives scale_reg.
            forced = words[k + 2:apply_i]
            f05 = next((u & 31 for u in forced if u & 0xffffffe0 == 0x1e2c1000), None)
            f75 = next((u & 31 for u in forced if u & 0xffffffe0 == 0x1e2d1000), None)
            fcsels = [u for u in forced if f05 is not None and f75 is not None
                      and u & 0xffffffe0 == (0x1e200c00 | (f05 << 16) | (f75 << 5))]
            if len(fcsels) != 1:
                continue
            scale_reg = fcsels[0] & 31
            if not (8 <= scale_reg <= 15):
                continue
            # Clear bit 4 of [xSelf, #0x280] right before skip_target.
            tail = words[max(ref_i, skip_i - 4):skip_i]
            if not any(u & 0xffffffe0 == (0xb9028000 | (self_reg << 5)) for u in tail):
                continue
            # Confirm apply_site instruction is non-PC-relative, multiplies by s<scale_reg>, and x8/s0/s1 are dead.
            orig = int(words[apply_i])
            if _pc_relative(orig):
                continue
            if not any(u & 0xffe0fc00 == 0x1e200800 and (((u >> 5) & 31) == scale_reg or ((u >> 16) & 31) == scale_reg)
                       for u in words[apply_i + 1:min(len(words), apply_i + 5)]):
                continue
            apply_addr, skip_addr = fn_start + 4 * apply_i, fn_start + 4 * skip_i
            if not (_overwrites_reg(module, apply_addr, {'x8', 'w8'})
                    and _overwrites_reg(module, skip_addr, {'x8', 'w8'})):
                continue
            if not (_reg_dead_before_read(fn, apply_i + 1, {'s0', 'd0', 'q0', 'v0'})
                    and _reg_dead_before_read(fn, apply_i + 1, {'s1', 'd1', 'q1', 'v1'})):
                continue
            hits.append((fn_start, {
                'apply': 4 * apply_i,
                'skip': 4 * (k + 1),
                'skip_target': 4 * skip_i,
                'orig': orig,
                'scale_reg': scale_reg,
            }))
            break
    if len(hits) != 1:
        raise MatchError(f'BotW render scale: found {len(hits)} dynamic-resolution apply blocks (need 1)')
    return hits[0]


def render_step(ctx):
    if not ctx.state:
        return
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    f = ctx.found
    apply_site = ctx.base + f['apply']
    skip_site = ctx.base + f['skip']
    skip_target = ctx.base + f['skip_target']
    orig, scale_reg = f['orig'], f['scale_reg']
    # Render scale (state +0x10, float written by the loader: DM_RENDER_SCALE, 1.0 by default; independent of the frame step).
    # The dynamic-resolution method keeps its scale in s<scale_reg> (0.8-1.0 rounded to 0.05 steps, or forced 0.75/0.5)
    # and applies it from apply_site to each view's scale and uking_dynamic_resolution_ratio. Setting s<scale_reg> there
    # keeps every consumer consistent; when the host factor != 1.0, skip_site enters the apply block every frame so the
    # factor holds with dynamic resolution off too. Factors above 1.0 are refused by the loader. x8, s0, s1 and flags are dead.
    fs_site(apply_site, struct.pack('<I', orig).hex())
    fs_site(skip_site, struct.pack('<I', B(skip_site, skip_target)).hex())
    apply = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xbd401100,                  # ldr s0,[x8,#0x10]      render scale
              0x1e202008,                  # fcmp s0,#0.0
              0x540000ad,                  # b.le orig (+5)         not set
              0x1e2e1001,                  # fmov s1,#1.0
              0x1e212000,                  # fcmp s0,s1
              0x54000040,                  # b.eq orig (+2)         1.0: the game's own scale
              0x1e204000 | scale_reg,      # fmov s<scale_reg>,s0   the host's scale
              orig):                       # original apply_site instruction
        emit(w)
    emit(B(here(), apply_site + 4))
    fs_put(apply_site, [B(apply_site, apply)], '3D view scale = the host render scale (1.0 = the game\'s dynamic resolution)')
    ctx.render_scale = 1
    start = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xb9401108,   # ldr w8,[x8,#0x10]      render scale (float bits)
              0x34000088,   # cbz w8,skip (+4)       not set
              0x52091908,   # eor w8,w8,#0x3f800000
              0x34000048):  # cbz w8,skip (+2)       1.0
        emit(w)
    emit(B(here(), apply_site)); emit(B(here(), skip_target))   # apply the host's scale; skip: the original branch
    fs_put(skip_site, [B(skip_site, start)], 'scale apply block taken every frame when the host render scale is not 1.0')


# Hand the frame over first, wait for the last one after, as in Tears of the Kingdom (its patches.py stub_hand_over; the host's side: hle_nvn.c SYNC_KEEP). procFrame wakes the
# presentation thread, which submits, in main+0xe944a8 (the wake at +0x21c), runs the game's logic, and ends in main+0xe949bc, which waits until the GPU has finished that frame
# (the wait at +0xd8) and then runs a callback under the graphics lock. So the GPU stood still from the end of a frame until the next was submitted, translated and committed.
# Here the wait's function only takes the fence and goes on to the callback, and the wake's waits for the fence once the thread is woken. The callback stays in front of the
# wake: it writes the light and shadow blocks of the frame about to be submitted (run behind it, they were two frames old in the copies the host takes at the submission, and
# terrain fell into shadow for single frames). Its memory was last read by the frame before the one still running, which the last turn's wait has seen finished.
# The window has two textures, so the sync of the next one, waited for in the same function just before (+0xc0), is signalled only when the GPU has finished the frame just
# presented: the same wait again. It is left out with the other; nvnWindowAcquireTexture settles an acquire nobody waited for at the next one (its pacing included).
_wait_code = (   # main+0xe94a44 to the end of the wait's function on 1.9.0
    0x90007d08, 0x911d2108, 0xf9400108, 0x9103e114, 0xaa1403e0, 0x94006d2c, 0xf9409e68, 0xb4000068, 0x2a1f03e0, 0xd63f0100,
    0xb9405268, 0x7100091f, 0x54000541, 0xf9409a60, 0x94001923, 0xb00076c8, 0xf940e260, 0x92800001, 0xf9463108, 0xf9400108,
    0xd63f0100, 0xf9409e68, 0xb4000068, 0x52800020, 0xd63f0100, 0xaa1403e0, 0x94006d1b, 0xf9409a60,
)
_kick_code = (   # main+0xe946a8: the presentation thread is woken, and the first instructions behind it
    0x39484268, 0x340000e8, 0xf940de60, 0x52800021, 0x2a1f03e2, 0xf9400008, 0xf9400d08, 0xd63f0100, 0xf0007ce8, 0x91342108, 0xf9400100, 0xb4000040,
)


def _locate_hand_over(module):
    wait, kick = find_code(module, _wait_code, 'the wait for the last frame'), find_code(module, _kick_code, 'the wake of the presentation thread')
    word = lambda at: struct.unpack_from('<I', module.image, at)[0]
    return wait, {'acquire': _clock_branch(module, wait + 0x38), 'acquire_bl': word(wait + 0x38), 'adrp': word(kick + 0x20)}, {'wake': kick}


def hand_over(ctx):
    here, emit, site, put, wait, kick = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.base, ctx.others['wake']
    acquire, callback, wake = wait + 0x38, wait + 0x54, kick + 0x20   # acquire: bl to nvnSyncWait on the window's next texture, reached with +0x50 = 2 (the thread presents)
    sync_wait = ctx.address(wait + 0x3c, wait + 0x48)
    site(acquire, struct.pack('<I', ctx.found['acquire_bl']).hex())
    start = here()
    for w in (0x39484a69,                  # ldrb w9,[x19,#0x212]
              0x12000529,                  # and w9,w9,#3
              0x7100053f): emit(w)         # cmp w9,#1              1: the wake's function does nothing
    emit(0x54000120)                       # b.eq own (+9)
    emit(ADRP(8, here(), sync_wait)); emit(LDRX(8, 8, (sync_wait & 0xfff) // 8))
    for w in (0xf9400108, 0xf940e260, 0x92800021, 0xd63f0100): emit(w)   # nvnSyncWait(the frame's sync, SYNC_KEEP)
    emit(0x34000040)                       # cbz w0,own (+2)
    emit(B(here(), callback))              # taken: past both waits, on with the game's callback
    emit(0xf9409a60)                       # own: ldr x0,[x19,#0x130]   the game's order
    emit(BL(here(), ctx.found['acquire'])); emit(B(here(), acquire + 4))
    put(acquire, [B(acquire, start)], 'take the last frame\'s fence and hand the new frame over before waiting for it')
    page = ctx.address(wake)
    start = here()
    emit(ADRP(8, here(), sync_wait)); emit(LDRX(8, 8, (sync_wait & 0xfff) // 8)); emit(0xf9400108)
    for w in (0xaa1f03e0, 0x92800041, 0xd63f0100): emit(w)   # nvnSyncWait(0, SYNC_KEPT)
    emit(ADRP(8, here(), page)); emit(B(here(), wake + 4))   # the original adrp
    site(wake, struct.pack('<I', ctx.found['adrp']).hex())
    put(wake, [B(wake, start)], 'wait for the last frame behind the hand-over')


# A picture of a taller screen's own shape (DM_SCREEN_ASPECT; upstream removed it in c04959938, kept here for the 16:10 screens of MacBooks). Its places are the 1.9.0
# executable's own: the locator reads every one before anything is written, so another build is left alone
def screen_shape(ctx):
    d = ctx.base - 0xc61ef4   # the code below counts in 1.9.0's addresses
    here, emit, FS_STATE_OFF = lambda: ctx.here() - d, ctx.emit, ctx.state - d
    fs_site, fs_put = lambda a, orig: ctx.site(a + d, orig), lambda a, words, why: ctx.put(a + d, words, why)
    # Screen shape: a screen taller than 16:9 (the iPhone Duo's, about 1.43:1) gets a picture of its own shape instead of a stretched
    # or cut one. The game's sizes are constants: the output size static [main+0x1e43dc0] (1920x1080; set in nnMain and by its getter main+0x1261880) that sizes the
    # framework's window textures, the layout size static [main+0x1e43dd0] (1280x720; nnMain, getter main+0x12618dc), and the display mode switch main+0x1266074, which
    # sets the display size and viewport for docked (1920x1080) and handheld (1280x720, and the 720.0 of its scaled case). Each height becomes the host's when it set one
    # (state +0x48 u32 output height, +0x4c u32 layout height, +0x50 float layout height; loader.c from DM_SCREEN_ASPECT; 0 = the game's own). The widths stay, so the
    # 3D views (1600 wide docked, scaled from the output size) grow in height too. x16 is free at every site: nnMain's sites follow a call through the PLT
    def taller(site, orig, load, apply, why):
        fs_site(site, orig)
        start = here(); emit(struct.unpack('<I', bytes.fromhex(orig))[0])   # the original instruction
        emit(ADRP(16, here(), FS_STATE_OFF))
        for w in (load, 0x34000050, apply):   # ldr w16,[x16,#off]; cbz w16,+8 (0: the game's size); the host's height
            emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], why)
    OUT, LAY, LAYF = 0xb9404a10, 0xb9404e10, 0xb9405210   # ldr w16,[x16,#0x48] / #0x4c / #0x50
    HI9, HI8, W4, W9 = 0xb3607e09, 0xb3607e08, 0x2a1003e4, 0x2a1003e9   # bfi x9 / x8,x16,#32,#32 (the pair's height); mov w4,w16; mov w9,w16
    for site, orig, load, apply, why in (
            (0xc61ef4, '0987c0f2', OUT, HI9, 'output size static, nnMain: 1920x1080 → the host\'s height'),
            (0xc61f28, '0987c0f2', OUT, HI9, 'output size static, nnMain (second path)'),
            (0x12618c4, '0987c0f2', OUT, HI9, 'output size static, its getter'),
            (0xc61f5c, '085ac0f2', LAY, HI8, 'layout size static, nnMain: 1280x720 → the host\'s layout height'),
            (0x1261920, '095ac0f2', LAY, HI9, 'layout size static, its getter'),
            (0x12660d4, '0887c0f2', OUT, HI8, 'docked display size 1920x1080'),
            (0x12660f0, '04878052', OUT, W4, 'docked viewport height 1080'),
            (0x1266124, '085ac0f2', LAY, HI8, 'handheld display size 1280x720'),
            (0x1266188, '045a8052', LAY, W4, 'handheld viewport height 720'),
            (0x1266134, '8986a852', LAYF, W9, 'scaled display height 720.0')):
        taller(site, orig, load, apply, why)
    # The game's conversions between output pixels and the 1280x720 layout space, and the layout objects built with that size: each takes the layout height too, while
    # its bit of state +0x54 is set (loader.c DM_SCREEN_ASPECT_SITES, all by default), so one build can try them one by one. 720.0 constants: main+0xdf19ac divides the
    # output size by (1280, 720) for the layout scale; the others pair 720.0 with 1280.0 the same way. 1280x720 pairs: layout objects' defaults
    def taller_bit(site, orig, bit, load, apply, why):
        fs_site(site, orig)
        start = here(); emit(struct.unpack('<I', bytes.fromhex(orig))[0])
        emit(ADRP(16, here(), FS_STATE_OFF))
        emit(0xb9405610); emit(0x36000000 | bit << 19 | 5 << 5 | 16)   # ldr w16,[x16,#0x54]; tbz w16,#bit,back (+5)
        emit(ADRP(16, here(), FS_STATE_OFF))
        for w in (load, 0x34000050, apply):
            emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], why)
    W8, W23, HI10 = 0x2a1003e8, 0x2a1003f7, 0xb3607e0a   # mov w8,w16; mov w23,w16; bfi x10,x16,#32,#32
    for bit, (site, orig, load, apply, why) in enumerate((
            (0xdf19ac, '8886a852', LAYF, W8, '720.0: output size / layout size (the layout scale)'),
            (0xde85dc, '8986a852', LAYF, W9, '720.0 with 1280.0 (screen position in layout space)'),
            (0xdea070, '8886a852', LAYF, W8, '720.0 with 1280.0 (screen position / layout size)'),
            (0xdea678, '8886a852', LAYF, W8, '720.0 with 1280.0'),
            (0xe27b44, '9786a852', LAYF, W23, '720.0 stored with 1280.0'),
            (0xf6e798, '8986a852', LAYF, W9, '720.0 with 1280.0 (screen position)'),
            (0x100817c, '8886a852', LAYF, W8, '720.0 with 1280.0 passed as a layout size'),
            (0x1544644, '8886a852', LAYF, W8, '720.0 with 1280.0'),
            (0x1059730, '085ac0f2', LAY, HI8, '1280x720 layout size of an object'),
            (0x106bb6c, '085ac0f2', LAY, HI8, '1280x720 default sizes of a layer'),
            (0x13f9704, '085ac0f2', LAY, HI8, '1280x720 passed as a size'),
            (0xef1388, '0a5ac0f2', LAY, HI10, '1280x720 in a descriptor'))):
        taller_bit(site, orig, bit, load, apply, why)
    # The field of view: the camera's projection takes its view's ratio, so a taller view keeps the vertical angle and shows less at the sides than at 16:9. To keep the 16:9
    # view's sides and show more above and below, sead::PerspectiveProjection (fovy +0xa0, sin / cos / tan of half of it +0xa4 / +0xa8 / +0xac, aspect +0xb0) takes a fovy
    # of 2 atan(tan(fovy / 2) x k) for a view of the screen's ratio, k = (16/9) / ratio, where setFovy_ (main+0xeb4898), the constructor (main+0xeb48f4) and set()
    # (main+0xeb49a4) compute the half angle. The widened fovy is stored too: what derives a frustum from the fovy and the ratio (the shadow cascades, culling) must see the
    # view as it is drawn (Mac, a Master Mode save: with only sin / cos / tan widened, the ground under the grass went black in patches that turned with the camera; with no
    # widening at all they were gone). A fovy read back from a widened view and set again (main+0xeefe68 copies one view's into another) must not widen twice: the last 64
    # fovys the stubs produced are kept at state +0x100 (+0xfc the next slot), and one of those stays as it is. Views of another ratio (cube maps, shadow maps, 16:9 render
    # targets) keep theirs. State +0x58 float screen ratio (0 = off), +0x5c float k, +0x60 float tolerance. Each site is followed by a call to sinf, so the calls to tanf and
    # atanf clobber nothing the function keeps in caller-saved registers; x19 is the projection at all three. The body (clang -c, `nop` where the ADRPs and BLs go):
    #     adrp x16,state; ldr s1,[x16,#0x58]; fcmp s1,#0; b.eq 9f; <s2 = this view's ratio>; fsub s2,s2,s1; fabs s2,s2; ldr s3,[x16,#0x60]; fcmp s2,s3; b.ge 9f
    #     ldr w9,[x19,#0xa0]; add x10,x16,#0x100; mov w11,#64; 1: ldr w12,[x10],#4; cmp w12,w9; b.eq 9f; subs w11,w11,#1; b.ne 1b
    #     fmov s0,<half>; bl tanf; adrp x16,state; ldr s1,[x16,#0x5c]; fmul s0,s0,s1; bl atanf; fmov <half>,s0; fadd s0,s0,s0; str s0,[x19,#0xa0]
    #     adrp x16,state; ldr w11,[x16,#0xfc]; and w12,w11,#63; add w11,w11,#1; str w11,[x16,#0xfc]; add x10,x16,#0x100; str s0,[x10,w12,uxtw #2]; 9: fmov s0,<half>
    TANF, ATANF = 0x159ff60, 0x15a0070
    FOV_BODY = (None, 0xbd405a01, 0x1e202028, 0x540003e0, 'ratio', 0x1e213842, 0x1e20c042, 0xbd406203, 0x1e232040, 0x5400032a,
                0xb940a269, 0x9104020a, 0x5280080b, 0xb840454c, 0x6b09019f, 0x54000260, 0x7100056b, 0x54ffff81,
                'half_to_s0', 'tanf', None, 0xbd405e01, 0x1e210800, 'atanf', 's0_to_half', 0x1e202800, 0xbd00a260,
                None, 0xb940fe0b, 0x1200156c, 0x1100056b, 0xb900fe0b, 0x9104020a, 0xbc2c5940, 'half_to_s0')
    def fov_stub(site, orig, aspect_word, half_to_s0, s0_to_half):
        fs_site(site, orig)
        start = here()
        for w in FOV_BODY:
            if w is None: emit(ADRP(16, here(), FS_STATE_OFF))
            elif w == 'tanf': emit(B(here(), TANF) | 0x80000000)
            elif w == 'atanf': emit(B(here(), ATANF) | 0x80000000)
            else: emit({'ratio': aspect_word, 'half_to_s0': half_to_s0, 's0_to_half': s0_to_half}.get(w, w))
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], 'sead::PerspectiveProjection fovy widened for a view of the screen\'s ratio (more above and below, 16:9 sides), stored widened')
    fov_stub(0xeb48b8, '0041201e', 0xbd40b262, 0x1e204100, 0x1e204008)   # setFovy_: ratio at [x19,#0xb0], half in s8
    fov_stub(0xeb4968, '0041201e', 0xbd40b262, 0x1e204100, 0x1e204008)   # constructor: the same
    fov_stub(0xeb49d0, '2041201e', 0x1e204102, 0x1e204120, 0x1e204009)   # set(): ratio still in s8 (stored after), half in s9
    # The camera's own fovy: the main camera's getter (main+0x10ee074, [camera]+0x74) feeds two horizontal culling tests (main+0x890238, main+0x97cd28: the horizontal angle
    # from the fovy and the viewport's ratio, main+0xd57cc0), and the degrees getter (main+0x10ee0a8) two more; they take the widened fovy too, or what stands at the picture's
    # sides is culled. x16 is free in both (getters with a frame); the degrees one reads its factor through x8 (adrp before the site), made again after the calls
    def cam_fovy(site, orig, x8_page, why):
        fs_site(site, orig)
        back = 17 if x8_page else 16   # the index of the branch back
        start = here(); emit(struct.unpack('<I', bytes.fromhex(orig))[0]); emit(ADRP(16, here(), FS_STATE_OFF))
        for w in (0xbd405a01, 0x1e202028, 0x54000000 | (back - 4) << 5,   # ldr s1,[x16,#0x58]; fcmp s1,#0.0; b.eq back (off)
                  0xbd406201, 0x1e202028, 0x54000004 | (back - 7) << 5,   # ldr s1,[x16,#0x60]; fcmp s1,#0.0; b.mi back (DM_SCREEN_FOV=off: a negative tolerance)
                  0x1e2c1001, 0x1e210800):                                # fmov s1,#0.5; fmul s0,s0,s1
            emit(w)
        emit(B(here(), TANF) | 0x80000000); emit(ADRP(16, here(), FS_STATE_OFF)); emit(0xbd405e01); emit(0x1e210800)   # bl tanf; ldr s1,[x16,#0x5c]; fmul s0,s0,s1
        emit(B(here(), ATANF) | 0x80000000); emit(0x1e202800)                                                         # bl atanf; fadd s0,s0,s0
        if x8_page: emit(ADRP(8, here(), x8_page))
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], why)
    cam_fovy(0x10ee094, '007440bd', 0, 'main camera fovy getter: widened like the projection (culling tests)')
    cam_fovy(0x10ee0cc, '007440bd', 0x16a0000, 'main camera fovy getter in degrees: widened like the projection')
    # The HUD's projection still came out 16:9 (its aspect is stored by other code too), so sead::PerspectiveProjection::doUpdateMatrix (main+0xeb4a44) builds the matrix of
    # a 16:9 projection with near 1 and far 10000, the HUD camera's, with the screen's ratio and tan(half angle) x k: the same widened vertical angle, nothing else changed.
    # State +0x74 float 16/9, +0x78 float its tolerance, +0x7c float 10000.0
    # A projection whose fovy the stubs above already widened (one of the last 64 at state +0x100: a copy of the HUD camera's, read back and set again with its 16:9
    # aspect) has its tan widened already: it takes the screen's ratio only, or its vertical angle came out widened twice (Mac, a Master Mode save: the map's footprint
    # trail drawn 0.8 times as tall as the terrain under it, more off the further from the middle). doUpdateMatrix is a leaf: x9-x12 are free
    fs_site(0xeb4a50, '0188552d')
    start = here(); emit(0x2d558801); emit(ADRP(16, here(), FS_STATE_OFF))   # ldp s1,s2,[x0,#0xac] (tan, aspect)
    for w in (0xbd405a10, 0x1e202208, 0x54000320, 0xbd407611, 0x1e313851, 0x1e20c231, 0xbd407a12, 0x1e322220, 0x5400026a,   # ratio on; aspect 16:9
              0x2d534811, 0x1e2e1013, 0x1e332220, 0x540001e1, 0xbd407e13, 0x1e332240, 0x54000181,                          # near 1, far 10000
              0x1e204202,                                                                                                  # aspect = ratio
              0xb940a009, 0x9104020a, 0x5280080b, 0xb840454c, 0x6b09019f, 0x540000a0, 0x7100056b, 0x54ffff81,             # fovy widened already: done
              0xbd405e11, 0x1e310821):                                                                                     # tan x k
        emit(w)
    emit(B(here(), 0xeb4a54))
    fs_put(0xeb4a50, [B(0xeb4a50, start)], 'PerspectiveProjection matrix: the HUD camera (16:9, near 1, far 10000) takes the screen\'s ratio and a widened vertical angle')
    # The HUD at the taller screen's edges and the full-screen panes (duo_anchor.c, two entry points; the layout library: pane parent +0x18, translation +0x30, size
    # +0x50, global matrix +0x70 (ty +0x8c), name +0xb8): duo_calc runs in Pane::Calculate (main+0x276a0) once a pane's global matrix has been computed and before its
    # children's (main+0x27ae0); it moves a HUD widget at the 720 space's top or bottom edge (or one of the HUD's corner clusters) out by the extra half-height with
    # everything below it, and stretches a full-screen background to the taller screen, both in the global matrix, which every way of drawing follows (text boxes and
    # the game's own picture classes draw from it, not through Pane::LoadMtx). duo_size runs at the entry of the two capture panes' Calculate (main+0xf60cc0,
    # main+0xf59b2c), which draw their children or the screen behind them into a texture of their own size, and makes a full-screen capture of children as tall as the
    # screen. Nothing changes inside a full-screen cut-out: the map's tiles, icons and the bounding pane its tiles are drawn through scroll and zoom (Mac, a Master Mode
    # save: the map's scrolling container, at y 1809, had taken the edge rule and its tiles left their icons behind; zoomed in, the bounding pane became full-screen and
    # its stretch stretched the tiles 1.24 times). The words: `clang -target arm64-apple-macos -O2 -ffreestanding -fno-builtin -fno-stack-protector -fno-jump-tables
    # -fno-asynchronous-unwind-tables -c duo_anchor.c`, its __text as 32-bit words (no relocations: constants are immediates, parameters at state +0x80..+0x9c),
    # duo_calc at +0, duo_size at +0x25b4
    ANCHOR_WORDS = (
        'bd4000201e20200854000041d65f03c03942e008340013685280326a72a0200a5293b8a972b023894a0901091b0a7d293942e40b34000b6b4a0b01291b0a7d293942e80b'
        '34000aeb4a0b01291b0a7d293942ec0b34000a6b4a0b01291b0a7d293942f00b340009eb4a0b01291b0a7d293942f40b3400096b4a0b01291b0a7d293942f80b340008eb'
        '4a0b01291b0a7d293942fc0b3400086b4a0b01291b0a7d293943000b340007eb4a0b01291b0a7d293943040b3400076b4a0b01291b0a7d293943080b340006eb4a0b0129'
        '1b0a7d2939430c0b3400066b4a0b01291b0a7d293943100b340005eb4a0b01291b0a7d293943140b3400056b4a0b01291b0a7d293943180b340004eb4a0b01291b0a7d29'
        '39431c0b3400046b4a0b01291b0a7d293943200b340003eb4a0b01291b0a7d293943240b3400036b4a0b01291b0a7d293943280b340002eb4a0b01291b0a7d2939432c0b'
        '3400026b4a0b01291b0a7d293943300b340001eb4a0b01291b0a7d293943340b3400016b4a0b01291b0a7d293943380b340000eb4a0b01291b0a7d2939433c0b3400006b'
        '4a0b01291b0a7d29528d5aaa72a0c4ca6b0a013f540006a1bd405002bd4070011e2108421e20c042bd4010231e232040540005cbbd408c021e20c0431e2690041e242060'
        '54000525bd4084031e202068540004c0bd40540452a882c81e2701051e2520805400010b52a883481e2701051e252080540000881e2010051f051004bd00540452a882c8'
        '1e2701051e2010061f06140552a883481e2701071f061c061e2520801e26a48254ffee681e3010051f0510001e2018809101d008fd403c040d4091016e18048191022008'
        'bd4080046e0c04644d4081044f8090216e1c04444f809080140004a1f940000aeb02015f54000681bd405001bd4070021e2208211e20c023bd4010211e212060540005ab'
        'bd405402bd4084011e2108421e20c044bd40142552a895e91e2701261e2620601e25a4885400046abd407c031e20c06352a844091e2701241e242060540003a5bd408c03'
        '1e20c0631e2701241e242060540003051e202028540002c01e2140401e2020481e224c0052a885e81e2701021e2220005290000872a886c81e2701021e22a40254ffe708'
        'bd40042052a886881e2701021e2208001e2140221e2020281e214c411e211800bd005400d65f03c0f9400c09eb06015f54000c81bd405001bd4070021e2208211e20c022'
        'bd4010211e21204054000babbd407c021e20c04252a8440b1e2701631e23204054000ae5bd408c021e20c0421e2701631e23204054000a455280030b52a895ec1e270183'
        'aa0003ec140000037100056b54000820f9400d8cb40007ecf940018deb0201bf54ffff41bd405182bd4071841e2408421e20c0441e21208054fffe8bbd405582bd408585'
        '1e2508421e20c045bd4014221e2320801e22a4a854fffd8bb40006e9f940012beb02017f54000681bd405123bd4071241e2408631e20c0631e212060540005cbbd405524'
        'bd4085251e2508841e20c08452a895eb1e2701651e2520601e22a488540004ab5280030b52a895ec1e270183aa0903ec140000037100056b54000280f9400d8cb400024c'
        'f940018deb0201bf54ffff41bd405184bd4071851e2508841e20c0841e21208054fffe8bbd405585bd4085861e2608a51e20c0a51e2320801e22a4a854fffdab1400000b'
        'bd405401bd4084021e2208231e2288241e2020681e234c8352a880eb1e2701641e2420605400152abd405402bd4084011e2108461e2188421e2020c81e264c42eb06015f'
        'f940140b9100800cfa431144fa4c1160fa440144fa421144fa4511441a9f17ed1e2020281a9f15ad3600064dbd405004bd4070031e2308871e2388841e2020e81e274c90'
        'bd4010251e2522005400024bbd407c041e20c08452a8440e1e2701d11e31208054000185bd408c041e20c0911e2701d21e32222052a880ee1e2701d11e3144485400008b'
        'bd4018311e31204054000b0937003a0d1e25220054003425bd408c041e20c0911e2690121e32222052a882ca1e2701511e3144485290000a72a886ca1e2701511e31a442'
        '540032a834001e48528d8a6a72ac8d2ab940b80b6b0a017f5400110152800a681400018d2957200f12005d0e528d2a8872ad8e886b0801ff540000a152884ca872a008e8'
        '6b0801df54000340528bea0872ada9286b0801ff540000a1528cec2872a00ca86b0801df54000240528bea0872ac29a86b0801ff540000a1528dcd2872a00ac86b0801df'
        '5400014012001de8528bea1072ac28506b1001ff54fff621528d6c6f72a008ef6b0f01df54fff5a1bd4004202d4e0c021e220800bd007000bd4004201e230800bd007400'
        'bd4004202d4f0c021e220800bd007800bd4004201e230800bd007c00bd400420bd4080021e220800bd008000bd4004201e210800bd008400bd4004202d5108011e210800'
        'bd008800bd4004201e220800bd008c00d65f03c0eb05015f54ffc860eb02015f54ffc820eb04015f54ffc7e0eb03015f54ffc7a0eb0c017f54ffc7615280030852a895e9'
        '1e270123aa0003e9140000037100050854001920f9400d29b40018e9f940012aeb02015f54ffff41bd405126bd4071271e2708c61e20c0c61e2520c054fffe8bbd405527'
        'bd4085301e3008e71e20c0e7bd4014301e2320c01e30a4e854fffd8b17fffe20bd4014241e2010051f0510041e2020481e24146054ffc3455ea1b8235e21d8631e233823'
        '52824de872a740681e2701041e242060529374c872a758881e2701041e24c46054ffc1c41e2028001e2140431e2020481e224c621e2218001e2028201e2c10011e212800'
        '1e25c00052a750081e2701011e212800bd005400d65f03c012001d6872181d7f54000c60b84b900b6b0a017f5400204072181d7f54000bc0b84ba00b6b0a017f54001fa0'
        '72181d7f54000b20b84bb00b6b0a017f54001f0072181d7f54000a80b940bc0b6b0a017f54001e6072181d7f540009e0b84bd00b6b0a017f54001dc072181d7f54000940'
        'b84be00b6b0a017f54001d2072181d7f540008a0b84bf00b6b0a017f54001c8072181d7f54000800b940c00b6b0a017f54001be072181d7f54000760b84c100b6b0a017f'
        '54001b4072181d7f540006c0b84c200b6b0a017f54001aa072181d7f54000620b84c300b6b0a017f54001a0072181d7f54000580b940c40b6b0a017f5400196072181d7f'
        '540004e0b84c500b6b0a017f540018c072181d7f54000440b84c600b6b0a017f5400182072181d7f540003a0b84c700b6b0a017f5400178072181d7f54000300b940c80b'
        '6b0a017f540016e072181d7f54000260b84c900b6b0a017f5400164072181d7f540001c0b84ca00b6b0a017f540015a072181d7f54000120b84cb00b6b0a017f54001500'
        '72181d7f54000080b940cc0b6b0a017f540014605280030a52a895eb1e270171aa0003eb140000037100054a540002a0f9400d6bb400026bf940016ceb02019f54ffff41'
        'bd405172bd4071731e330a521e20c2521e25224054fffe8bbd405573bd4085741e340a731e20c273bd4014341e3122401e34a66854fffd8b14000088bd407c111e214232'
        '1e2022281e314e521e2c10131e330a131e322a725290000a72a883aa1e2701531e33224054000f0b34004608528848ca72ac298ab940b80b6b0a017f540001a1528008c8'
        '1400007052a886881e2701031e232040540000a51e2010031f0308001e221800140002a4bd400420140002a212001d6872181d7f54004380b84b900b6b0a017f54000c00'
        '72181d7f540042e0b84ba00b6b0a017f54000b6072181d7f54004240b84bb00b6b0a017f54000ac072181d7f540041a0b940bc0b6b0a017f54000a2072181d7f54004100'
        'b84bd00b6b0a017f5400098072181d7f54004060b84be00b6b0a017f540008e072181d7f54003fc0b84bf00b6b0a017f5400084072181d7f54003f20b940c00b6b0a017f'
        '540007a072181d7f54003e80b84c100b6b0a017f5400070072181d7f54003de0b84c200b6b0a017f5400066072181d7f54003d40b84c300b6b0a017f540005c072181d7f'
        '54003ca0b940c40b6b0a017f5400052072181d7f54003c00b84c500b6b0a017f5400048072181d7f54003b60b84c600b6b0a017f540003e072181d7f54003ac0b84c700b'
        '6b0a017f5400034072181d7f54003a20b940c80b6b0a017f540002a072181d7f54003980b84c900b6b0a017f5400020072181d7f540038e0b84ca00b6b0a017f54000160'
        '72181d7f54003840b84cb00b6b0a017f540000c072181d7f540037a0b940cc0b6b0a017f5400374152a885ea1e2701521e3220405400352a1e2522005400058bbd407c03'
        '1e20c06352a8440a1e2701441e2420601e2701431e23444452a880ea1e2701431e23c4405400042539416c0a53020d4abd408c036f00e4101e2c10041e2408447100055f'
        '1e3c10111e3108511e311e107100095f1e300c901e3028701e2142111e2022081e304e311e31289152a872ca1e2701521e32222052a8774a1e2701521e32a62254000128'
        '1e20c071bd4008321e322220540028a452a8590a1e2701511e3120405400282c2d4608011e2208421f0108221e2a10011e212040fa40c92454ff98a01e20c0e21e20c0c3'
        '52a8590a1e2701441e2420601e2594481a9fb7ea5280030b52a895ec1e27018214000004aa0c03e97100056b540003a0f9400d2cb400036c2d4611231e2408841f031063'
        '1e21206054ff960cf940012deb0201bf54fffe81bd405123bd4071241e2408631e20c0631e25206054fffdcbbd405524bd4085261e2608841e20c084bd4014261e262080'
        '1a9fa7e91e2220601a9fa5292a0a01293707fc6917fffc9bbd408c011e2140221e2020281e214c42bd4008231e2320405400a8cabd400c231e2320407a40a90454001021'
        '3942e00834ff91c8bd407c025280326972a020095293b8aa72b0238a4a0a01081b097d083942e40a34000b6a4a0a01081b097d083942e80a34000aea4a0a01081b097d08'
        '3942ec0a34000a6a4a0a01081b097d083942f00a340009ea4a0a01081b097d083942f40a3400096a4a0a01081b097d083942f80a340008ea4a0a01081b097d083942fc0a'
        '3400086a4a0a01081b097d083943000a340007ea4a0a01081b097d083943040a3400076a4a0a01081b097d083943080a340006ea4a0a01081b097d0839430c0a3400066a'
        '4a0a01081b097d083943100a340005ea4a0a01081b097d083943140a3400056a4a0a01081b097d083943180a340004ea4a0a01081b097d0839431c0a3400046a4a0a0108'
        '1b097d083943200a340003ea4a0a01081b097d083943240a3400036a4a0a01081b097d083943280a340002ea4a0a01081b097d0839432c0a3400026a4a0a01081b097d08'
        '3943300a340001ea4a0a01081b097d083943340a3400016a4a0a01081b097d083943380a340000ea4a0a01081b097d0839433c0a3400006a4a0a01081b097d085280d889'
        '72a00ac96b09011f5400160c5280dda972b811a96b09011f54002ecc5293fe4972b558c96b09011f540037ac529781a972b2b2c96b09011f540042cc529948a972b156e9'
        '6b09011f5400574c5298e40972b116e96b09011f540084c052897d2972b139c9140002155280326972a020095293b8aa72b0238a4a0a01081b097d083942e40a34000b6a'
        '4a0a01081b097d083942e80a34000aea4a0a01081b097d083942ec0a34000a6a4a0a01081b097d083942f00a340009ea4a0a01081b097d083942f40a3400096a4a0a0108'
        '1b097d083942f80a340008ea4a0a01081b097d083942fc0a3400086a4a0a01081b097d083943000a340007ea4a0a01081b097d083943040a3400076a4a0a01081b097d08'
        '3943080a340006ea4a0a01081b097d0839430c0a3400066a4a0a01081b097d083943100a340005ea4a0a01081b097d083943140a3400056a4a0a01081b097d083943180a'
        '340004ea4a0a01081b097d0839431c0a3400046a4a0a01081b097d083943200a340003ea4a0a01081b097d083943240a3400036a4a0a01081b097d083943280a340002ea'
        '4a0a01081b097d0839432c0a3400026a4a0a01081b097d083943300a340001ea4a0a01081b097d083943340a3400016a4a0a01081b097d083943380a340000ea4a0a0108'
        '1b097d0839433c0a3400006a4a0a01081b097d08529fab4972bd76896b09011f5400020d528af54972aab1c96b09011f54000b0c529f81e972a674a96b09011f5400260c'
        '529fab6972bd76896b09011f54008a005280d8a972a00ac914000136529802a972b866c96b09011f54001bed5294d26972bcef496b09011f5400234c529802c972b866c9'
        '6b09011f540088205297034972bc2c69140001271e2228001e2218001e2140821e2022081e24cc421e222a02bd4080041e240804bd0080041e210801bd008401bd408801'
        '1e210801bd0088011e2e10011e2038201e2338411f010c00bd008c00d65f03c05286666972a762496b09011f54001d0c5288320972a322a96b09011f5400240c528fee69'
        '72a1daa96b09011f5400324c52887e2972a10ae96b09011f5400444c5280d8a972a00ac96b09011f54006f205291e34972a08ea96b09011f5400830152b870081e270103'
        '1e2328231e20c0631e2110041e24206054ff6b255298000872b880281e2701031e23204054ff6a8d5288000872b880081400030f528000091400000d529d09c972aefbe9'
        '6b09011f54001c0c528af56972aab1c96b09011f54007f20529cd78972aedbe9140000df5280002952a8868a1e2701451e252040540000a51e2010051f0508001e221800'
        '14000002bd40042037000d6934000f08528d892872aead88b940b8096b08013f54000ca072181d3f54000e20b84b90096b08013f54000c0072181d3f54000d80b84ba009'
        '6b08013f54000b6072181d3f54000ce0b84bb0096b08013f54000ac072181d3f54000c40b940bc096b08013f54000a2072181d3f54000ba0b84bd0096b08013f54000980'
        '72181d3f54000b00b84be0096b08013f540008e072181d3f54000a60b84bf0096b08013f5400084072181d3f540009c0b940c0096b08013f540007a072181d3f54000920'
        'b84c10096b08013f5400070072181d3f54000880b84c20096b08013f5400066072181d3f540007e0b84c30096b08013f540005c072181d3f54000740b940c4096b08013f'
        '5400052072181d3f540006a0b84c50096b08013f5400048072181d3f54000600b84c60096b08013f540003e072181d3f54000560b84c70096b08013f5400034072181d3f'
        '540004c0b940c8096b08013f540002a072181d3f54000420b84c90096b08013f5400020072181d3f54000380b84ca0096b08013f5400016072181d3f540002e0b84cb009'
        '6b08013f540000c072181d3f54000240b940cc096b08013f540001e1fc4740026e0260026e0404626e1c062291022008bd4080036e0c04234d4081034f8090416e1c0483'
        '4f8090603d801c013d802000d65f03c091022008bd4080026e0c04224d4081026e1c04824f8090403d802000d65f03c0529716c972b2df496b09011f54006ce05283e869'
        '72b388696b09011f54006c605280ddc972b811a9140000495282970972baeb096b09011f54000f2c5281ffe972ba8b096b09011f54001cec528b546972b898e96b09011f'
        '54002ccc5280ddc972b811a96b09011f540056a05281102972b831a96b09011f54006a4152a870481e2701031e2328231e20c0631e2110041e24206054ff526552a878a8'
        '1e2701031e23204054ff51ed52a879081400024b529d344972aa47696b09011f54000eac5291624972a821496b09011f54001bec5286fd8972a7c2496b09011f54002b4c'
        '5286668972a762496b09011f54005060528d194972a7c229140001595294d28972bcef496b09011f54006500529504e972bd0f491400000e529f820972a674a96b09011f'
        '5400642052910ec972a7428914000007529d09e972aefbe96b09011f54006340529d6ea972af3be96b09011f540062c017fffdd4529e914972b63e096b09011f5400188c'
        '52941fe972b5f3096b09011f5400296c5293fe6972b558c96b09011f540051a05285450972b596a96b09011f5400616152a8704814000241529e9e4972a5bbc96b09011f'
        '5400198c5289148972a4d0c96b09011f5400280c5288322972a322a96b09011f54005100529c4e4972a3cf696b09011f54005f2152a86fc81e2701031e2328231e20c063'
        '1e2110041e24206054ff47455290000872a873481e2701031e23204054ff46ad5290000872a873a8140001f052866f4972bd93496b09011f5400176c5283f3c972bc1069'
        '6b09011f540026ec5282972972baeb096b09011f54004e805282fbe972bb2b096b09011f54005b4152a86fe81e2701031e2328231e20c0631e2110041e24206054ff4365'
        '52a84c881e2701031e23204054ff42ed52a84f88140001d352934e0972ab87e96b09011f5400152c5284c32972aa68c96b09011f5400262c529d346972aa47696b09011f'
        '54003920528490e972aa48c9140001f35294dae972b516696b09011f5400278c529781c972b2b2c96b09011f54003b605282a98972b4cb696b09011f5400564152b86e08'
        '1e2701031e2328231e20c0641e2110031e232080540001655290000872a87b081e2701041e242040540000cd5290000872a87b681e2701041e2420405400536452b86f48'
        '1e2701041e2428241e20c0841e23208054ff3c655290000872a879e81e2701031e23204054ff3bcd5290000872a87a48140001995290532972a21aa96b09011f5400250c'
        '528fee8972a1daa96b09011f54004460529020e972a1faa96b09011f540050e152a86d681e2701031e2328231e20c0631e2110041e24206054ff39055290000872a87188'
        '1e2701031e23204054ff386d5290000872a871e81400017e528264a972bacb096b09011f5400248c5282000972ba8b096b09011f540042a05282326972baab096b09011f'
        '54004d8152a86fe81e2701031e2328231e20c0631e2110041e24206054ff35a552b84f881e2701031e23204054ff352d52b84c88140001655298f52972a928696b09011f'
        '5400244c5291626972a821496b09011f54003320529a644972a852a9140000af5282c6e972b737c96b09011f5400282c529e916972b63e096b09011f54003f8052933429'
        '72b721a96b09011f5400490152a86f681e2701031e2328231e20c0631e2110041e24206054ff312552a880881e2701031e23204054ff30ad5290000872a880a814000140'
        '52883b2972a699c96b09011f5400280c529e9e6972a5bbc96b09011f54002e80529f820972a674a96b09011f540045c11e36100314000165529eb74972bdd2696b09011f'
        '540028cc52866f6972bd93496b09011f540026c0529e850972bdb26914000156529bbf2972ad3b496b09011f5400298c52934e2972ab87e96b09011f54002420528680e9'
        '72ac22091400010d529948c972b156e96b09011f540039c052997b2972b176e96b09011f540041c152b86e281e2701031e2328231e20c0631e2110041e24206054ff29e5'
        '5288000872a882081e2701031e23204054ff294d5298000872a882281400010552887e4972a10ae96b09011f54002400528f8aa972a144296b09011f54003ee152a86f68'
        '1400006a528b548972b898e96b09011f540022c052956d4972b922296b09011f54003da152a86f681e2701031e2328231e20c0631e2110041e24206054ff25c552b84988'
        '1e2701031e23204054ff254d52b84688140000e65286fda972a7c2496b09011f54002540528d4ba972a7e2296b09011f54003b0152a86d681e2701031e2328231e20c063'
        '1e2110041e24206054ff23255290000872b871881e2701031e23204054ff228d5290000872b87128140000cf5294200972b5f3096b09011f540020e05294526972b61309'
        '140000b9528914a972a4d0c96b09011f54001c605282a86972a506496b09011f540037416f00e4031e2328231e2140641e2020281e234c831e2110041e24206052900008'
        '72a87b481e2701031e2344445290000872a87ba8140001a35283f3e972bc10696b09011f54002e20529d644972bcbca96b09011f5400348152a86f481e2701031e232823'
        '1e20c0631e2110041e24206054ff1ca55290000872a87dc81e2701031e23204054ff1c0d5290000872a87e281400009b5284c34972aa68c96b09011f540016c0528ac309'
        '72aa91c96b09011f540031a152a86b081e2701031e2328231e20c0631e2110041e24206054ff19c552b883281e2701031e23204054ff194d5290000872b882e814000085'
        '5294db0972b516696b09011f540014005293cc0972b538c96b09011f54002ee152a86d681e2701031e2328231e20c0631e2110041e24206054ff17055290000872a87128'
        '1e2701031e23204054ff166d5290000872a871881400006e5290534972a21aa96b09011f54002700529085a972a23aa96b09011f54002c0152a86d681e2701031e232823'
        '1e20c0631e2110041e24206054ff14255290000872b871e81e2701031e23204054ff138d5290000872b8718814000057528264c972bacb096b09011f540025c0528bfa09'
        '72bade296b09011f5400292152a86a881e2701031e2328231e20c0631e2110041e24206054ff11455290000872a87aa81e2701031e23204054ff10ad5290000872a87b08'
        '140000405298f54972a928696b09011f5400242052845e8972aa28c96b09011f5400264152a870481e2701031e2328231e20c0651e20c0431e2110041e2420a054000065'
        '1e2420605400244452a865c81e2701051e2528251e20c0a51e2420a05400012552b864081e2701041e242040540000ad52b863481e2701041e2420405400228452b86f28'
        '1e2701021e2228221e20c0441e2110021e22208054ff0b651e2220605400216417fff8585282c70972b737c96b09011f540002805282c04972b757a96b09011f54002101'
        '52b86f681e2701031e2328231e20c0631e2110041e24206054ff09255290000872b880a81e2701031e23204054ff088d52b880881e270103140000381e3610031400001e'
        '52883b4972a699c96b09011f540003005284cd0972a6c7e96b09011f54001de16f00e4031e2328231e2140641e2020281e234c831e2110041e24206052b850c81e270103'
        '1e23444452b84e88140000da529eb76972bdd2696b09011f54000080529ee9c972bdf2691400001152a86d681e2701031e2328231e20c0631e20c0421e2110041e242060'
        '1e24444054ff0365140000cc529bbf4972ad3b496b09011f54000200529abc8972ae76e96b09011f5400194152a86d681e2701031e2328231e20c0641e2110031e232080'
        '54ff01651e20c0421e2320405400174417fff80752b86f681e2701031e2328231e20c0631e2110041e2420605290000872b880a81e2701031e23444452b88088140000aa'
        '52b86cc81e2701031e2328231e20c0631e2110041e2420605290000872a87ce81e2701031e2344445290000872a87d481400009d52b86ac81400006152b86b8817ffffc8'
        '52a871081e2701031e2328231e20c0641e2110031e23208052b870a81e2701041e24444452b870481e2701041e24c440540011e452a86d881e2701041e2428241e20c084'
        '1e232080540001655290000872b870681e2701031e232040540000cd5290000872b870081e2701031e23204054000fe452a86b8817ffffbb52a86d681e2701031e232823'
        '1e20c0631e2110041e2420605290000872a871281e2701031e2344445290000872a871881400006d52a86f681e2701031e2328231e20c0631e2110041e24206052a867c8'
        '1e2701031e23444452a868881400006252a86fe817ffff8f52a86d681e2701031e2328231e20c0631e2110041e2420605290000872b871e81e2701031e23444452900008'
        '72b871881400005352a86fe81e2701031e2328231e20c0631e2110041e24206052b840881e2701031e2344441e3770031400004952a86f681e2701031e2328231e20c063'
        '1e2110041e24206052a880881e2701031e2344445290000872a880a81400003c52b870c81e2701031e2328231e20c0631e2110041e2420605288000872a882081e270103'
        '1e2344445298000872a882281400002f52a86f681e2701031e2328231e20c0631e2110041e24206052b868881e2701031e23444452b867c81400002452a86d681e270103'
        '1e2328231e20c0631e2110041e2420605290000872a871881e2701031e2344445290000872a871e81400001752a86fe81e2701031e2328231e20c0631e2110041e242060'
        '1e2770031e23444452a840881400000d52b86ba81e2701031e2328231e20c0631e2110041e2420605290000872a879081e2701031e2344445290000872a879681e270103'
        '1e23c44054fee9e51e2140021e2020281e22cc001e202820bd008c00d65f03c0528c226972bef4496b09011f5400028d528b8d0972a830096b09011f540006ad529aeec9'
        '72ae96e96b09011f54000e6d529b812972afc2496b09011f5400116c529aeee972ae96e96b09011f54ff9c605290dfa972af54a914000072529336c972b714896b09011f'
        '5400020c529022a972b544296b09011f540005ec5293042972b00d496b09011f54ffe2a0528fbe0972b504296b09011f54ffe220528ff06972b5242914000077529237a9'
        '72b7eb896b09011f5400076c529336e972b714896b09011f54000fe05289460972b714e96b09011f54000dc0528299a972b749696b09011f54fee1e152a86ca817fffefd'
        '5294866972a1acc96b09011f5400068c528c228972bef4496b09011f54000900529fc50972a03c296b09011f54ffde00529776e972a069e96b09011f54ffd5c017fff6fc'
        '529022c972b544296b09011f540001205290878972b584296b09011f540000a05290b9e972b5a4296b09011f54fede0152a86b881e2701031e2328231e20c0631e211004'
        '1e24206054fedd255290000872b87ba81e2701031e23204054fedc8d5290000872b87b4817fffe9f529237c972b7eb896b09011f540004005291656972ba9e296b09011f'
        '54ff90e0529c6ca972be1c291400002e5294868972a1acc96b09011f540002a05291c60972a42fa96b09011f54000520528a2c8972a750091400000b528b8d2972a83009'
        '6b09011f54ff8ea05284f98972a8b5496b09011f54ffce805297402972a9d2296b09011f54ff8da017fff6be52a86b881e2701031e2328231e20c0631e2110041e242060'
        '54fed6e55288000872b882a81e2701031e23204054fed64d5298000872b8826817fffe6d529b814972afc2496b09011f540000c05292d1c972afed496b09011f54ffd2c0'
        '17fff6a652a865c81e2701031e2328231e20c0631e2110041e24206054fed3e552b86f681e2701031e23204054fed36d52b86ea817fffe5752b86ea817fffe87bd400020'
        '1e20200854000041d65f03c0bd405001bd4010201e20202054ffff84bd400421bd405402bd4014231e3e10041f0110641e2320401e24544054fffe8abd4030041e20c084'
        '52a844081e2701051e25208054fffdcabd4034041e20c0841e2701051e25208054fffd2a5280030852a895e91e270124aa0003e9140000037100050854000280f9400d29'
        'b4000249f940012aeb02015f54ffff41bd405125bd4071261e2608a51e20c0a51e2020a054fffe8bbd405526bd4085271e2708c61e20c0c61e2420a01e23a4c854fffdab'
        '17ffffcf1e220820bd005400d65f03c0'
    )
    DUO_SIZE = 0x25b4   # duo_size's offset in ANCHOR_WORDS
    anchor_code = here(); hx = ''.join(ANCHOR_WORDS)
    for i in range(0, len(hx), 8):
        emit(int(hx[i:i + 8], 16))
    def vt(r, off): emit(ADRP(r, here(), off)); emit(ADDI(r, r, off & 0xfff))   # x<r> = main + off (a vtable)
    # x0-x17 and the caller-saved vector registers are free at main+0x27ae0 (the flags are loaded next; x19 = the pane, x20 / x21 the arguments; x30 saved at entry)
    fs_site(0x27ae0, '68624139')
    start = here(); emit(0xaa1303e0); emit(ADRP(1, here(), FS_STATE_OFF)); emit(0x91020021)   # mov x0,x19; x1 = state + 0x80
    vt(2, 0x1d0e788); vt(3, 0x1d0d7a8); vt(4, 0x1d0cec8); vt(5, 0x1d0de38); vt(6, 0x1d0ea58)   # the cut-out pane's, the capture panes', the bounding pane's and the window's vtables
    emit(B(here(), anchor_code) | 0x80000000); emit(0x39416268); emit(B(here(), 0x27ae4))   # bl duo_calc; ldrb w8,[x19,#0x58]; back
    fs_put(0x27ae0, [B(0x27ae0, start)], 'Pane::Calculate: a HUD widget at the edge moved to the taller screen\'s edge with its children, full-screen backgrounds stretched (duo_anchor.c)')
    # The two capture panes size their texture as their size x the framebuffer / the layout's own size (main+0xf5a0dc), and a capture of the screen behind it copies
    # the rect centred at half the layout's height (main+0xf5a4b8): both read the layout file's 1280x720, so on the taller screen a 720-unit capture copied its middle
    # band into a texture of the whole screen's rows, and one made as tall as the screen copied a rect 88 units too high (Mac, a Master Mode save: the inventory's title
    # bar brighter on the right, its bottom bar black, the weapon wheel's screenshot over the live HUD). Both take the screen's layout height (state +0x50) instead of a
    # shorter one while the screen ratio is on (+0x58). x16 is free at both; s16 / s17 and s20 / s21 are unused there. The other capture class's copy of the same code
    # (main+0xf66118 the texture, main+0xf66334 the copied rect; x16, s20 and s21 unused in it) is the dialog box's blurred backing: with 720 its rect stood 88 below
    # the box, so the copy's lower quarter read past the screen's bottom edge, black through the clamp-to-border sampler (an iPhone Duo: a dark band across an NPC's
    # dialog box from the 720 space's bottom edge down; on the Mac the copy's centre moved from v 0.9587 to 0.8605, the box's own, and the band went)
    for site, orig, words in ((0xf5a0dc, '2211452d', (0xbd405a10, 0x1e202208, 0x540000a0, 0xbd405211, 0x1e312080, 0x5400004a, 0x1e204224)),    # s4 = the height
                              (0xf5a4b8, '6006452d', (0xbd405a14, 0x1e202288, 0x540000a0, 0xbd405215, 0x1e352020, 0x5400004a, 0x1e2042a1)),    # s1 = the height
                              (0xf66118, '812f40bd', (0xbd405a14, 0x1e202288, 0x540000a0, 0xbd405215, 0x1e352020, 0x5400004a, 0x1e2042a1)),    # s1 = the height
                              (0xf66334, '8007452d', (0xbd405a14, 0x1e202288, 0x540000a0, 0xbd405215, 0x1e352020, 0x5400004a, 0x1e2042a1))):   # s1 = the height
        fs_site(site, orig)
        start = here()
        emit(struct.unpack('<I', bytes.fromhex(orig))[0]); emit(ADRP(16, here(), FS_STATE_OFF))
        for w in words:   # ldr s,[x16,#0x58]; fcmp s,#0.0; b.eq back; ldr s',[x16,#0x50]; fcmp height,s'; b.ge back; fmov height,s'
            emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], 'capture: the screen\'s layout height instead of the layout file\'s 720 (texture size, copied rect)')
    # the capture panes' Calculate, at entry (x0 = the pane, x1-x3 the arguments, kept on the stack around the call)
    for site, orig, cls in ((0xf60cc0, '08604139', 0), (0xf59b2c, '086c4339', 1)):
        fs_site(site, orig)
        start = here()
        for w in (0xa9bd7bfd, 0xa90107e0, 0xa9020fe2, 0x52800003 | cls << 5):   # stp x29,x30,[sp,#-0x30]!; stp x0,x1,[sp,#0x10]; stp x2,x3,[sp,#0x20]; mov w3,#cls
            emit(w)
        emit(ADRP(1, here(), FS_STATE_OFF)); emit(0x91020021); vt(2, 0x1d0e788); emit(B(here(), anchor_code + DUO_SIZE) | 0x80000000)   # bl duo_size
        for w in (0xa9420fe2, 0xa94107e0, 0xa8c37bfd, struct.unpack('<I', bytes.fromhex(orig))[0]):   # ldp x2,x3; ldp x0,x1; ldp x29,x30,[sp],#0x30; the original instruction
            emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], 'capture pane Calculate: a full-screen capture made as tall as the screen (duo_anchor.c)')
    # The map's footprint trail is drawn into a 2400x1140 target through an orthographic projection of the HUD's frame (main+0x127a2c8 copies the frame's rect to the
    # trail's viewport, +0xb0, and sets the projection, +0xd0, from it), and that target is shown on a 1280x720 pane over the terrain. The frame is the taller screen's
    # 1280x896 now, so the trail came out 720 / 896 = 0.8 times as tall as the terrain under it, more off the further from the middle and shifting as the map zoomed
    # (Mac, a Master Mode save: the viewport and projection held 448 / -448 against 360 / -360 at 16:9). The half-height is kept at the pane's 360 at most: s1 = half the
    # height, w9 and s6 are unused there (nothing changes at 16:9)
    fs_site(0x127a2f8, '2108221e')
    start = here()
    for w in (0x1e220821, 0x52a87689, 0x1e270126, 0x1e265821):   # fmul s1,s1,s2 (the original); mov w9,#0x43b40000 (360.0); fmov s6,w9; fmin s1,s1,s6
        emit(w)
    emit(B(here(), 0x127a2fc))
    fs_put(0x127a2f8, [B(0x127a2f8, start)], 'map footprint trail: its viewport and projection at the 720 pane\'s half-height, not the taller frame\'s')
    # A picture whose texture is projected from the screen fitted to the layout's size (the layout library's projection texture coordinates, main+0x2deb0: the size
    # from the layout, +0x28, main+0x2df28; x22 = the pane's global matrix, x3 = its size) maps the layout file's 1280x720 onto the texture: the menus' blurred
    # background (a 320x180 copy of the whole screen) on a full-screen pane stretched to the taller screen read rows -0.12..1.12 of it, and its top and bottom 88
    # units were the edge rows drawn on (Mac, a Master Mode save: the inventory's guide bar over vertical streaks). A pane as tall as the taller screen on it (720 x
    # the stretch, or a capture made 896 tall) takes the screen's layout height (state +0x50); a 720 one keeps the file's (the map's captures in its cut-out). s16-s18
    # and x16 are unused there (loaded after)
    fs_site(0x2df28, '0305452d')
    start = here(); emit(0x2d450503); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xbd405a10, 0x1e202208, 0x540001a0, 0xbd405210, 0x1e302020, 0x5400014a,   # ratio on (+0x58); s16 = the layout height (+0x50); the file's shorter
              0xbd400471, 0xbd4016d2, 0x1e320a31, 0x1e20c231, 0x1e201012, 0x1e322a31,   # s17 = |size.h x global sy| + 2
              0x1e302220, 0x5400004b, 0x1e204201):                                      # as tall as the screen: s1 = the layout height
        emit(w)
    emit(B(here(), 0x2df2c))
    fs_put(0x2df28, [B(0x2df28, start)], 'projected texture fitted to the layout: a pane as tall as the taller screen maps its whole height')
    # The camera rune's photo, and any other copy of the screen into a 16:9 picture (main+0xf759c4, its copy at main+0xf75ba4 through main+0xed81f4: x2 the
    # picture's viewport, sead::Viewport min +8 / max +0x10; x3 the texture coordinates' scale, uv = 0.5 + (corner / 2 + offset) x scale, the copy shader's
    # constants +0x60 / +0x58), copies the whole screen: on the taller screen 1.24 times as many rows went into the same 854 x 480 photo and it came out squashed
    # to 0.8 of its height (Mac, a Master Mode save: the photo matched the same photo at 16:9 only stretched by 1.24). When the picture is about 16:9 (state +0x74)
    # the vertical scale is divided by k, so it takes the screen's middle 16:9 band, which the widened view makes the same picture as at 16:9 (matched at 1.0
    # after). x16 and s16-s20 are free at the call
    fs_site(0xf75ba4, '9489fd97')
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xbd405a10, 0x1e202208, 0x54000200,                         # ldr s16,[x16,#0x58] (ratio); fcmp s16,#0; b.eq the call (off)
              0x2d414851, 0x2d425053, 0x1e313a73, 0x1e323a94, 0x1e341a73, # s19 = the picture's width / height
              0xbd407614, 0x1e343a73, 0x1e20c273, 0x1e281014, 0x1e342260, 0x540000aa,   # not 16:9 (|s19 - 16/9 (+0x74)| >= 0.125; 854 / 480 is 0.0014 off): the call
              0xbd400471, 0xbd405e12, 0x1e321a31, 0xbd000471):            # scale y /= k (+0x5c)
        emit(w)
    emit(B(here(), 0xed81f4))
    fs_put(0xf75ba4, [B(0xf75ba4, start) | 0x80000000], 'screen copy into a 16:9 picture (camera photo): the screen\'s middle 16:9 band, not the whole taller screen squashed into it')
    ctx.capabilities.add('SCREEN_ASPECT')


def _locate_screen_shape(module):
    sites, at = [], [0x1f00000]
    def emit(word): at[0] += 4
    screen_shape(SimpleNamespace(here=lambda: at[0], emit=emit, site=lambda a, orig: sites.append((a, orig)), put=lambda a, words, why: None, state=0x1f80000, base=0xc61ef4, capabilities=set()))
    wrong = [a for a, orig in sites if module.image[a:a + len(orig) // 2] != bytes.fromhex(orig)]
    if wrong: raise MatchError(f'{len(wrong)} of {len(sites)} places are not this build\'s, the first at {wrong[0]:#x}')
    return sites[0][0], {'sites': len(sites)}


MATCH_STUBS = {'main': [
    {'name': 'frame handed over before the wait for the last one',
     'anchor': "the main loop's wait for the GPU and its wake of the presentation thread",
     'others': ('wake',), 'locate': _locate_hand_over, 'stub': hand_over,
     'reviewed': [{'acquire': 0xe9af08, 'acquire_bl': 0x94001923, 'adrp': 0xf0007ce8}]},   # 1.9.0
    {'name': 'render scale',
     'locate': locate_render_scale,
     'anchor': 'references uking_dynamic_resolution_ratio',
     'stub': render_step,
     'reviewed': [{'apply': 0x19c, 'skip': 0x188, 'skip_target': 0x26c, 'orig': 0xf940ae88, 'scale_reg': 8}]},   # 1.9.0
    {'name': 'screen shape', 'locate': _locate_screen_shape, 'anchor': 'its places in 1.9.0', 'stub': screen_shape, 'reviewed': [{'sites': 38}]},
]}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md): what, its binding now, the loosest it could have (goal),
# purpose, why; blocked or kept: why the gap stays open (cannot close yet, or left open on purpose); checked: what was checked on game files (else a judgement)
BINDING = [
    {'what': "a picture of a taller screen's own shape (DM_SCREEN_ASPECT)", 'now': 'game', 'goal': 'game', 'purpose': 'rendering',
     'why': "the stubs follow this executable's render sizes, projections, layout methods and vtables, at the distances from each other they have in 1.9.0",
     'checked': 'all 38 places read before one is written, so another build is left alone; 2560x1600 on an M2 Pro'},
    {'what': 'frame handed over before the wait for the last one', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': "the order of the game's own main loop: its wait for the GPU, the callback behind it, and the wake of the thread that submits, both places found by their instructions (find_code), branch targets and addresses aside",
     'checked': '1.9.0 main: both places found once; 401 frames with every uniform copy equal to memory; 115 fps at 2560x1440 on an M2 Pro without a red line'},
    {'what': 'native interval controller and whole-vsync frame step', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'the native interval floor, ksys::VFR, menu repeat, and Havok deactivation pacing belong to this game\'s 60 fps frame step (no other supported 30->60 fps title on the drive shares Havok 2014\'s hkpWorld). The host supplies whole-vsync steps through the shared state page',
     'checked': '1.9.0 matches all 14 timing edits structurally (bit-exact with prior fingerprints); 1.0.0 fails closed; 0 false positives across 32 other local Switch mains'},
    {'what': 'render scale', 'now': 'game', 'goal': 'game', 'purpose': 'rendering',
     'why': "these stubs hook the game's dynamic-resolution apply block, anchored structurally on uking_dynamic_resolution_ratio",
     'checked': '1.9.0 matches both render-scale sites structurally (bit-exact with prior 1.9.0 fixed stubs); 1.0.0 fails closed; 0 false positives across 31 non-BotW local Switch mains (also matches BotW Switch 2 Edition)'},
]
