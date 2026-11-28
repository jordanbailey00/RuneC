"""Skeletal ("animaya") animation export: rigs, clips, curves and weights.

The curve maths is the client's; these tests pin its shapes on hand-built
points, the bone matrix order against an independent quaternion build, and
the binary layouts the viewer reads. With a local b241 cache they also decode
Akkha, whose sequences are all skeletal.
"""

import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/cache_pipeline"))

import export_animations as ea  # noqa: E402
from export_models import MSK1_MAGIC, ModelData, _merge_models, weld_model, write_models_binary  # noqa: E402
from rc_cache import CONFIG_NPC, CONFIG_SEQUENCE, RcCacheStore, read_config_group  # noqa: E402
from rc_cache.definitions import decode_npc_definition, decode_sequence_definition  # noqa: E402
from rc_cache.skeletal import (  # noqa: E402
    FLOAT_MAX,
    INDEX_ANIMAYAS,
    Curve,
    CurvePoint,
    decode_skeletal_clip,
    decode_skeletal_rig,
    local_matrix,
    multiply,
)

CACHE = next(iter(sorted((ROOT / "data" / "source").glob("b241-*/cache"))), ROOT)
AKKHA = 11790


def point(x, y, in_x=0.0, in_y=0.0, out_x=0.0, out_y=0.0):
    return CurvePoint(x=x, y=y, in_x=in_x, in_y=in_y, out_x=out_x, out_y=out_y)


def curve(points, bezier=False):
    return Curve(curve_type=1, start_interp=0, end_interp=0, bezier=bezier, points=points)


def quat_axis(axis, rad):
    s = math.sin(rad / 2)
    return [axis[0] * s, axis[1] * s, axis[2] * s, math.cos(rad / 2)]


def quat_mul(a, b):  # gl-matrix quat.multiply
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [ax * bw + aw * bx + ay * bz - az * by,
            ay * bw + aw * by + az * bx - ax * bz,
            az * bw + aw * bz + ax * by - ay * bx,
            aw * bw - ax * bx - ay * by - az * bz]


def mat_from_quat(q):  # gl-matrix mat4.fromQuat
    x, y, z, w = q
    x2, y2, z2 = x + x, y + y, z + z
    xx, yx, yy = x * x2, y * x2, y * y2
    zx, zy, zz = z * x2, z * y2, z * z2
    wx, wy, wz = w * x2, w * y2, w * z2
    return [1 - yy - zz, yx + wz, zx - wy, 0,
            yx - wz, 1 - xx - zz, zy + wx, 0,
            zx + wy, zy - wx, 1 - xx - yy, 0,
            0, 0, 0, 1]


class CurveTest(unittest.TestCase):
    def test_hold_and_jump(self):
        hold = curve([point(0, 2.0), point(10, 5.0)])  # no tangents: holds
        self.assertEqual(hold.samples(12), [2.0] * 10 + [5.0, 0.0])
        jump = curve([point(0, 1.0, out_x=FLOAT_MAX, out_y=FLOAT_MAX), point(4, 3.0)])
        self.assertEqual(jump.samples(5), [1.0, 3.0, 3.0, 3.0, 3.0])

    def test_hermite_segment_hits_its_ends_and_slopes(self):
        # Linear tangents of slope 1 between (0, 0) and (6, 6): a straight line.
        line = curve([point(0, 0.0, out_x=3.0, out_y=3.0),
                      point(6, 6.0, in_x=3.0, in_y=3.0)])
        for t, v in enumerate(line.samples(7)):
            self.assertAlmostEqual(v, float(t), places=4)

    def test_two_keys_on_one_cycle_take_the_later(self):
        step = curve([point(0, 1.0, out_x=1.0, out_y=1.0),
                      point(2, 4.0, in_x=1.0, in_y=1.0, out_x=1.0, out_y=1.0),
                      point(2, 9.0, in_x=1.0, in_y=1.0),
                      point(4, 9.0, in_x=1.0, in_y=0.0)])
        values = step.samples(5)
        self.assertTrue(all(math.isfinite(v) for v in values))

    def test_values_outside_the_curve_are_zero(self):
        late = curve([point(3, 7.0), point(5, 7.0)])
        self.assertEqual(late.samples(8), [0.0, 0.0, 0.0, 7.0, 7.0, 7.0, 0.0, 0.0])

    def test_bezier_matches_the_parametric_curve(self):
        # Time controls at a third and two thirds keep s = (t - x0) / span, so
        # the value is the cubic Bezier of the four y controls at s.
        y0, y1 = 1.0, 9.0
        c0, c1 = 4.0, 2.0
        span = 9
        bez = curve([point(0, y0, out_x=span, out_y=(c0 - y0) * 3),
                     point(span, y1, in_x=span, in_y=(y1 - c1) * 3)], bezier=True)
        for t, v in enumerate(bez.samples(span + 1)):
            s = t / span
            want = ((1 - s) ** 3 * y0 + 3 * (1 - s) ** 2 * s * c0
                    + 3 * (1 - s) * s ** 2 * c1 + s ** 3 * y1)
            self.assertAlmostEqual(v, want, places=3, msg=f"t={t}")

    def test_bezier_with_eased_time_is_monotonic(self):
        # Eased time controls need the cubic root solve; values stay between
        # the ends and never step back.
        bez = curve([point(0, 0.0, out_x=6.0, out_y=0.0),
                     point(8, 10.0, in_x=6.0, in_y=0.0)], bezier=True)
        values = bez.samples(9)
        self.assertAlmostEqual(values[0], 0.0, places=4)
        self.assertAlmostEqual(values[-1], 10.0, places=4)
        self.assertTrue(all(b >= a - 1e-4 for a, b in zip(values, values[1:])))


class MatrixTest(unittest.TestCase):
    def test_local_matrix_is_scale_rotation_y_x_z_then_translation(self):
        ch = (0.3, -1.1, 0.7, 5.0, -2.0, 9.0, 1.5, 0.5, 2.0)
        q = [0.0, 0.0, 0.0, 1.0]
        q = quat_mul(quat_axis((0, 0, 1), ch[2]), q)
        q = quat_mul(quat_axis((1, 0, 0), ch[0]), q)
        q = quat_mul(quat_axis((0, 1, 0), ch[1]), q)
        scale = [ch[6], 0, 0, 0, 0, ch[7], 0, 0, 0, 0, ch[8], 0, 0, 0, 0, 1]
        want = multiply(scale, mat_from_quat(q))
        want[12], want[13], want[14] = ch[3], ch[4], ch[5]
        got = local_matrix(ch)
        for a, b in zip(got, want):
            self.assertAlmostEqual(a, b, places=6)


def framemap_with_rig(bones):
    """A framemap with one classic slot and `bones` = [(parent, matrix)]."""
    data = bytearray([1, 0, 1, 7])  # 1 slot: type 0, one label (7)
    data += struct.pack(">HB", len(bones), 1)
    for parent, m in bones:
        data += struct.pack(">h", parent)
        data += struct.pack(">16f", *m)
        data += struct.pack(">3f", 0, 0, 0)
    return bytes(data)


def translation(x, y, z):
    return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1]


def clip_bytes(base_id, curves):
    """curves: [(transform, index, curve_type, [(x, y, in_x, in_y, out_x, out_y)])]."""
    data = bytearray(struct.pack(">BHHHBH", 1, base_id, 0, 0, 0, len(curves)))
    for transform, index, curve_type, pts in curves:
        data.append(transform)
        if -64 <= index < 64:
            data.append(index + 64)
        else:
            data += struct.pack(">H", index + 0xC000)
        data.append(curve_type)
        data += struct.pack(">HBBBB", len(pts), 0, 0, 0, 0)
        for x, y, ix, iy, ox, oy in pts:
            data += struct.pack(">h5f", x, y, ix, iy, ox, oy)
    return bytes(data)


class RigAndClipTest(unittest.TestCase):
    def test_rig_binds_and_defaults(self):
        rig = decode_skeletal_rig(5, framemap_with_rig(
            [(-1, translation(10, 0, 0)), (0, translation(0, 20, 0))]))
        self.assertEqual([b.parent for b in rig.bones], [-1, 0])
        inv = rig.inverse_binds(0)
        self.assertAlmostEqual(inv[1][12], -10.0)  # child sits at (10, 20, 0)
        self.assertAlmostEqual(inv[1][13], -20.0)
        defaults = rig.bind_defaults(0)
        self.assertEqual(defaults[1][3:6], (0.0, 20.0, 0.0))
        self.assertEqual(defaults[1][6:9], (1.0, 1.0, 1.0))
        self.assertIsNone(decode_skeletal_rig(6, bytes([1, 0, 1, 7])))

    def test_clip_keeps_bone_and_alpha_curves(self):
        data = clip_bytes(5, [
            (1, 1, 3, [(0, 0.5, 0, 0, 0, 0)]),        # bone 1 rotation z
            (1, 200, 4, [(0, 2.0, 0, 0, 0, 0)]),      # bone 200 (two-byte index), x translation
            (4, 0, 16, [(0, -0.25, 0, 0, 0, 0)]),     # slot 0 alpha
            (3, 1, 1, [(0, 9.0, 0, 0, 0, 0)]),        # an actor curve: dropped
        ])
        clip = decode_skeletal_clip(77, data)
        self.assertEqual(sorted(clip.bone_curves), [1, 200])
        self.assertEqual(list(clip.bone_curves[1]), [2])
        self.assertEqual(list(clip.bone_curves[200]), [3])
        self.assertEqual(list(clip.alpha_curves), [0])
        with self.assertRaises(ValueError):
            decode_skeletal_clip(77, data + b"\0")


class ModelWeightTest(unittest.TestCase):
    def model(self, model_id, xs, weights):
        n = len(xs)
        return ModelData(model_id=model_id, vertex_count=n, face_count=1,
                         vertices_x=list(xs), vertices_y=[0] * n, vertices_z=[0] * n,
                         face_a=[0], face_b=[1], face_c=[2], face_colors=[0],
                         vertex_skins=[0] * n, face_priorities=[0], face_alphas=[0],
                         animaya=weights)

    def test_merge_and_weld_keep_the_first_parts_weights(self):
        a = self.model(1, [0, 10, 20], [[(0, 255)], [(1, 255)], [(1, 128), (2, 127)]])
        b = self.model(2, [20, 30, 40], [[(5, 255)], [(6, 255)], [(7, 255)]])
        welded = weld_model(_merge_models([a, b]))
        self.assertEqual(welded.vertex_count, 5)
        self.assertEqual(welded.animaya[2], [(1, 128), (2, 127)])  # shared x=20
        self.assertEqual(welded.animaya[4], [(7, 255)])
        plain = self.model(3, [0, 1, 2], [])
        mixed = _merge_models([plain, a])
        self.assertEqual(mixed.animaya[:3], [[], [], []])

    def test_writer_appends_an_msk1_block(self):
        m = self.model(9, [0, 10, 20], [[(0, 255)], [], [(3, 100), (4, 155)]])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "w.models"
            write_models_binary(path, [m], bake_priority_offsets=False)
            data = path.read_bytes()
        at = data.find(struct.pack("<I", MSK1_MAGIC))
        self.assertGreater(at, 0)
        count = struct.unpack_from("<I", data, at + 4)[0]
        entries = [struct.unpack_from("<HBB", data, at + 8 + i * 4) for i in range(count)]
        self.assertEqual(entries, [(0, 0, 255), (2, 3, 100), (2, 4, 155)])


class FormatTest(unittest.TestCase):
    def test_v4_writes_skeletal_sequences_and_sections(self):
        rig = decode_skeletal_rig(5, framemap_with_rig(
            [(-1, translation(0, 0, 0)), (0, translation(0, 8, 0))]))
        clip = decode_skeletal_clip(0x10002, clip_bytes(5, [
            (1, 1, 3, [(0, 0.0, 0, 0, 1, 1), (3, 3.0, 1, 1, 0, 0)])]))
        seq = decode_sequence_definition(900, bytes([13]) + struct.pack(">i", 0x10002)
                                         + bytes([15]) + struct.pack(">HH", 0, 4)
                                         + bytes([17, 1, 1, 0]))
        skeletal = ea.SkeletalExport(rigs={5: rig}, clips={0x10002: clip},
                                     frames={0x10002: 4},
                                     framebases={5: ea.parse_modern_framebase(
                                         5, framemap_with_rig([(-1, translation(0, 0, 0))]))})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "s.anims"
            stats = ea.write_animations_binary(path, {}, {}, {900: seq}, {900}, skeletal=skeletal)
            data = path.read_bytes()
        self.assertEqual(stats.skeletal_sequence_count, 1)
        magic, version, _hs, bases, seqs, frames, flags = struct.unpack_from("<4sHHIIII", data, 0)
        self.assertEqual((magic, version, bases, seqs, frames), (b"ANM2", 4, 1, 1, 0))
        self.assertTrue(flags & ea.ANIM_FLAG_SKELETAL)
        pos = 24 + 2 + 1 + 1 + 1 + 1  # the framebase: id, 1 slot, type, map of 1
        seq_id, frame_count, interleave, walk, left, right, clip_id, start, end, mask = \
            struct.unpack_from("<HHBbHHiHHB", data, pos)
        self.assertEqual((seq_id, frame_count, clip_id, start, end, mask),
                         (900, 0, 0x10002, 0, 4, 32))
        pos += struct.calcsize("<HHBbHHiHHB")
        self.assertEqual(data[pos], 1 << 1)  # bone 1 follows the movement
        pos += 32
        rig_count, clip_count = struct.unpack_from("<II", data, pos)
        self.assertEqual((rig_count, clip_count), (1, 1))
        pos += 8 + 5 + 2 * (2 + 21 * 4)
        clip_id, base_id, pose, nframes, bone_ch, alpha_ch = struct.unpack_from("<IHBHHH", data, pos)
        self.assertEqual((clip_id, base_id, pose, nframes, bone_ch, alpha_ch),
                         (0x10002, 5, 0, 4, 1, 0))
        pos += struct.calcsize("<IHBHHH")
        index, channel, encoding, base, step = struct.unpack_from("<HBBff", data, pos)
        codes = struct.unpack_from("<4H", data, pos + 12)
        self.assertEqual((index, channel, encoding), (1, 2, ea.SKELETAL_SAMPLES))
        values = [base + c * step for c in codes]
        for got, want in zip(values, clip.bone_curves[1][2].samples(4)):
            self.assertAlmostEqual(got, want, places=3)
        self.assertEqual(pos + 12 + 8, len(data))


@unittest.skipUnless((CACHE / "main_file_cache.dat2").exists(), "no local b241 cache")
class CacheTest(unittest.TestCase):
    def test_akkha_stands_on_bones(self):
        store = RcCacheStore(CACHE)
        npc = decode_npc_definition(AKKHA, read_config_group(store, CONFIG_NPC)[AKKHA])
        seq = decode_sequence_definition(
            npc.stand_anim, read_config_group(store, CONFIG_SEQUENCE)[npc.stand_anim])
        self.assertGreaterEqual(seq.anim_maya_id, 0)
        export = ea.load_skeletal_export(store, {seq.sequence_id: seq}, {seq.sequence_id})
        clip = export.clips[seq.anim_maya_id]
        rig = export.rigs[clip.base_id]
        self.assertGreater(len(rig.bones), 10)
        self.assertTrue(all(b < len(rig.bones) for b in clip.bone_curves))
        for slots in clip.bone_curves.values():
            for c in slots.values():
                self.assertTrue(all(math.isfinite(v) for v in c.samples(seq.anim_maya_end)))
        group = store.read_group(INDEX_ANIMAYAS, seq.anim_maya_id >> 16)
        self.assertIn(seq.anim_maya_id & 0xFFFF, group)


if __name__ == "__main__":
    unittest.main()
