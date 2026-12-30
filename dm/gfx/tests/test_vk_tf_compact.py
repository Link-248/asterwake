"""Unit tests for parallel multi-workgroup vka_tf_compact.comp (subgroup & no-subgroup fallback) and FSR 3.1 FP16 SPIR-V headers.
Validates every committed SPIR-V header with spirv-val (vulkan1.1 & vulkan1.3) and verifies exact bit-for-bit equivalence of the
2-pass multi-workgroup compaction algorithm against the reference serial lane-0 implementation."""
from pathlib import Path
import random
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

VKA = Path(__file__).resolve().parents[1] / 'vk_android'


def extract_arrays(path: Path):
    txt = path.read_text()
    out = {}
    for m in re.finditer(r'const uint32_t (\w+)\[\]\s*=\s*\{([^}]+)\}', txt):
        words = [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\d+', m.group(2))]
        out[m.group(1)] = struct.pack(f'<{len(words)}I', *words)
    return out


def tf_strip_add(ordinal: int, arity: int) -> int:
    return arity if ordinal + 1 >= arity else 0


def tf_strip_vertex(last: int, ordinal: int, arity: int, corner: int) -> int:
    if arity == 3 and (ordinal & 1) != 0 and corner < 2:
        corner = 1 - corner
    return last + 1 - arity + corner


def tf_gs_next(cursor: int, count: int, limit: int) -> int:
    return cursor + count if count < limit - cursor else limit


def run_serial_ref(inputs, per, arity, counts_plus1, ordinals, raw_words, words_per_v, limit):
    """Reference serial lane-0 compaction (previous vka_tf_compact.comp)."""
    if not counts_plus1 or counts_plus1[0] == 0:
        return None, None
    out = []
    written = 0
    for pid in range(inputs):
        if written >= limit:
            break
        n = min(counts_plus1[pid] - 1, per) if counts_plus1[pid] != 0 else 0
        slot = pid * per
        cnt = sum(tf_strip_add(ordinals[slot + e], arity) for e in range(n))
        cursor = written
        nxt = tf_gs_next(cursor, cnt, limit)
        for e in range(n):
            if cursor >= limit:
                break
            ord_v = ordinals[slot + e]
            if tf_strip_add(ord_v, arity) == 0:
                continue
            for c in range(arity):
                v = tf_strip_vertex(slot + e, ord_v, arity, c)
                out.extend(raw_words[v * words_per_v:(v + 1) * words_per_v])
                cursor += 1
        written = nxt
    return written, out


def wg_scan_sim(vals, sg_size):
    """Simulates wg_scan() in vka_tf_compact.comp for any subgroup size (or sg_size=0 for TF_NO_SUBGROUP Hillis-Steele)."""
    assert len(vals) == 256
    if sg_size == 0:
        buf = list(vals)
        off = 1
        while off < 256:
            nxt = [buf[i] + (buf[i - off] if i >= off else 0) for i in range(256)]
            buf = nxt
            off <<= 1
        return [buf[i] - vals[i] for i in range(256)], buf[255]
    n_sg = (256 + sg_size - 1) // sg_size
    sg_excl = [0] * 256
    sg_sums = [0] * n_sg
    for sg in range(n_sg):
        acc = 0
        for lane in range(sg_size):
            idx = sg * sg_size + lane
            if idx >= 256:
                break
            sg_excl[idx] = acc
            acc += vals[idx]
        sg_sums[sg] = acc
    if n_sg <= sg_size:
        acc = 0
        for i in range(n_sg):
            s = sg_sums[i]
            sg_sums[i] = acc
            acc += s
        total = acc
    else:
        acc = 0
        for i in range(n_sg):
            s = sg_sums[i]
            sg_sums[i] = acc
            acc += s
        total = acc
    return [sg_sums[i // sg_size] + sg_excl[i] for i in range(256)], total


def run_parallel_2pass(inputs, per, arity, counts_plus1, ordinals, raw_words, words_per_v, limit, sg_size):
    """Simulates the exact 2-pass multi-workgroup + wg_scan algorithm of vka_tf_compact.comp."""
    if not counts_plus1 or counts_plus1[0] == 0:
        return None, None
    nwg = min((inputs + 255) // 256, 256)
    per_wg = (inputs + nwg - 1) // nwg

    def count_input(pid):
        n = min(counts_plus1[pid] - 1, per) if pid < inputs and counts_plus1[pid] != 0 else 0
        slot = pid * per
        return n, slot, sum(tf_strip_add(ordinals[slot + e], arity) for e in range(n))

    wg_totals = [0] * nwg
    if nwg > 1:
        # Pass 1 (phase == 0)
        for wg in range(nwg):
            wg_begin = wg * per_wg
            wg_end = min(wg_begin + per_wg, inputs)
            accs = [0] * 256
            chunk = wg_begin
            while chunk < wg_end:
                for lane in range(256):
                    pid = chunk + lane
                    c = count_input(pid)[2] if pid < wg_end else 0
                    accs[lane] = tf_gs_next(accs[lane], c, limit)
                chunk += 256
            _, wg_sum = wg_scan_sim(accs, sg_size)
            wg_totals[wg] = min(wg_sum, limit)

    # Pass 2 (phase == 1) or single pass (phase == 2)
    dst = {}
    final_written = None
    for wg in range(nwg):
        wg_begin = wg * per_wg
        wg_end = min(wg_begin + per_wg, inputs)
        if nwg > 1:
            t_in = [wg_totals[l] if l < nwg else 0 for l in range(256)]
            prefs, tot = wg_scan_sim(t_in, sg_size)
            written = min(prefs[wg], limit)
            wg_final = min(tot, limit)
        else:
            written = 0
            wg_final = 0
        chunk = wg_begin
        while chunk < wg_end and written < limit:
            cnts = [0] * 256
            meta = [(0, 0)] * 256
            for lane in range(256):
                pid = chunk + lane
                if pid < wg_end:
                    n, slot, c = count_input(pid)
                    cnts[lane] = c
                    meta[lane] = (n, slot)
            rels, chunk_sum = wg_scan_sim(cnts, sg_size)
            for lane in range(256):
                n, slot = meta[lane]
                cursor = tf_gs_next(written, rels[lane], limit)
                for e in range(n):
                    if cursor >= limit:
                        break
                    ord_v = ordinals[slot + e]
                    if tf_strip_add(ord_v, arity) == 0:
                        continue
                    for c in range(arity):
                        v = tf_strip_vertex(slot + e, ord_v, arity, c)
                        for j in range(words_per_v):
                            pos = cursor * words_per_v + j
                            assert pos not in dst, f'write collision at output word {pos}'
                            dst[pos] = raw_words[v * words_per_v + j]
                        cursor += 1
            written = tf_gs_next(written, chunk_sum, limit)
            chunk += 256
        if wg == 0:
            final_written = wg_final if nwg > 1 else written

    out = [dst[i] for i in range(final_written * words_per_v)]
    return final_written, out


class TfCompactAndFsr3Test(unittest.TestCase):
    @unittest.skipUnless(shutil.which('spirv-val') and shutil.which('glslangValidator'), 'needs spirv-val and glslangValidator')
    def test_tf_compact_spirv_matches_source_and_validates(self):
        src = VKA / 'vka_tf_compact.comp'
        committed = extract_arrays(VKA / 'vka_tf_compact_spv.h')
        self.assertEqual(set(committed), {'tf_compact_spv', 'tf_compact_nosub_spv'})
        with tempfile.TemporaryDirectory() as d:
            for name, extra in (('tf_compact_spv', []), ('tf_compact_nosub_spv', ['-DTF_NO_SUBGROUP'])):
                spv_p = Path(d) / f'{name}.spv'
                subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-Os', '-g0', *extra, '-o', str(spv_p), str(src)], check=True, capture_output=True)
                compiled = spv_p.read_bytes()
                self.assertEqual(committed[name], compiled, f'{name} in vka_tf_compact_spv.h is stale')
                for env in ('vulkan1.1', 'vulkan1.3'):
                    subprocess.run(['spirv-val', '--target-env', env], input=compiled, check=True)

    @unittest.skipUnless(shutil.which('spirv-val'), 'needs spirv-val')
    def test_all_fsr3_fp16_and_fp32_headers_validate(self):
        fsr_dir = VKA / 'fsr3'
        fp16_files = sorted(fsr_dir.glob('*_fp16.h'))
        self.assertEqual(len(fp16_files), 6)
        for p in sorted(fsr_dir.glob('*.h')):
            arrs = extract_arrays(p)
            self.assertEqual(len(arrs), 1, p.name)
            blob = next(iter(arrs.values()))
            for env in ('vulkan1.1', 'vulkan1.3'):
                subprocess.run(['spirv-val', '--target-env', env], input=blob, check=True)

    def test_parallel_2pass_matches_serial_reference(self):
        rng = random.Random(20261230)
        for inputs, per, arity, limit_kind in (
            (1, 3, 3, 'full'),
            (64, 4, 3, 'full'),
            (255, 4, 3, 'full'),
            (256, 4, 3, 'half'),
            (257, 4, 3, 'full'),
            (513, 5, 3, 'partial'),
            (1024, 3, 2, 'zero'),
            (2050, 4, 1, 'full'),
            (300, 4, 3, 'suppressed'),
        ):
            counts = [0 if (limit_kind == 'suppressed' and i == 0) else rng.randint(1, per + 1) for i in range(inputs)]
            if limit_kind != 'suppressed' and counts[0] == 0:
                counts[0] = 1
            ordinals = []
            for _ in range(inputs):
                o = 0
                for _e in range(per):
                    if rng.random() < 0.25:
                        o = 0   # EndPrimitive strip reset
                    ordinals.append(o)
                    o += 1
            words_per_v = 3
            raw = [rng.randint(0, 0xffffffff) for _ in range(inputs * per * words_per_v)]
            if limit_kind == 'zero':
                limit = 0
            elif limit_kind == 'half':
                limit = (inputs * arity) // 2 - ((inputs * arity) // 2) % arity
            elif limit_kind == 'partial':
                limit = 37 * arity
            else:
                limit = 1000000 - (1000000 % arity)

            ref_w, ref_out = run_serial_ref(inputs, per, arity, counts, ordinals, raw, words_per_v, limit)
            for sg_size in (0, 4, 8, 16, 32, 64, 256):
                par_w, par_out = run_parallel_2pass(inputs, per, arity, counts, ordinals, raw, words_per_v, limit, sg_size)
                self.assertEqual((par_w, par_out), (ref_w, ref_out), f'mismatch inputs={inputs} arity={arity} limit={limit_kind} sg={sg_size}')


if __name__ == '__main__':
    unittest.main()
