"""Skeletal ("animaya") animation: bone rigs and curve clips.

Newer NPCs animate with bones instead of the classic per-label frames. Three
pieces of cache data work together:

- the rig, appended to the sequence's framemap in index 1 (the classic slot
  table first, then `u16 bone_count`, `u8 pose_count` and per bone a parent
  and a local bind matrix per pose);
- the clip, in index 22 (`anim_maya_id`: group << 16 | file), a list of
  curves, each driving one channel of one bone (rotation, translation or
  scale on x, y or z) or the transparency of one framemap slot;
- the model's per-vertex bone weights (`ModelData.animaya`).

A sequence plays its clip one frame per client cycle. The client samples
every curve at whole cycles when it loads a clip, so this module does the
same at export time and the viewer only looks values up. The curve code is a
port of the client's (rs-map-viewer's `Curve.ts` / `CurveInterp.ts`, checked
against the oldschool-clientc C port); names follow the client's numbered
locals where no meaning is known.

Outside a curve's own first and last point the client returns 0, not the bind
pose (its minimum and maximum are computed after the points are freed), so
the samples do too.
"""

from __future__ import annotations

import math
import struct
from dataclasses import dataclass, field

INDEX_ANIMAYAS = 22

TRANSFORM_BONE = 1
TRANSFORM_ALPHA = 4
# Channel slot per curve type: rotation x/y/z 0-2, translation 3-5, scale 6-8.
CURVE_INDICES = (-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 1, 2, 3, 4, 5, 0)

ULP = 1.1920929e-7
ULP2 = 2.0 * ULP
FLOAT_MAX = 3.4028234663852886e38
THIRD = 0.33333334
TWO_THIRDS = 0.6666667


class _Reader:
    def __init__(self, data: bytes, offset: int = 0) -> None:
        self.data = data
        self.offset = offset

    def u8(self) -> int:
        value = self.data[self.offset]
        self.offset += 1
        return value

    def u16(self) -> int:
        value = (self.data[self.offset] << 8) | self.data[self.offset + 1]
        self.offset += 2
        return value

    def s16(self) -> int:
        value = self.u16()
        return value - 0x10000 if value >= 0x8000 else value

    def f32(self) -> float:
        value = struct.unpack_from(">f", self.data, self.offset)[0]
        self.offset += 4
        return value

    def short_smart(self) -> int:
        # Signed smart: one byte over [-64, 63], else two over [-16384, 16383].
        if self.data[self.offset] < 128:
            return self.u8() - 64
        return self.u16() - 0xC000


# --- the rig ---


@dataclass
class SkeletalBone:
    parent: int
    local: list[list[float]]  # per pose, column-major 4x4


@dataclass
class SkeletalRig:
    base_id: int
    pose_count: int
    bones: list[SkeletalBone]

    def bind_defaults(self, pose: int) -> list[tuple[float, ...]]:
        """Per bone: rotation x/y/z, translation x/y/z, scale x/y/z."""
        out = []
        for bone in self.bones:
            local = bone.local[pose]
            rotation = euler_from_inverse(invert(local))
            translation = (local[12], local[13], local[14])
            scaling = tuple(
                math.sqrt(local[c * 4] ** 2 + local[c * 4 + 1] ** 2
                          + local[c * 4 + 2] ** 2)
                for c in range(3))
            out.append((*rotation, *translation, *scaling))
        return out

    def inverse_binds(self, pose: int) -> list[list[float]]:
        """Per bone, the inverse of its model-space bind matrix."""
        model: list[list[float] | None] = [None] * len(self.bones)

        def resolve(index: int, depth: int = 0) -> list[float]:
            if model[index] is None:
                bone = self.bones[index]
                parent = bone.parent
                if 0 <= parent < len(self.bones) and parent != index and depth < 256:
                    model[index] = multiply(resolve(parent, depth + 1),
                                            bone.local[pose])
                else:
                    model[index] = list(bone.local[pose])
            return model[index]

        return [invert(resolve(i)) for i in range(len(self.bones))]


def framemap_tail_offset(data: bytes) -> int:
    """Byte offset just past a framemap's classic slot table."""
    count = data[0]
    offset = 1 + count
    lengths = data[offset:offset + count]
    return offset + count + sum(lengths)


def decode_skeletal_rig(base_id: int, data: bytes) -> SkeletalRig | None:
    """The rig in a framemap's tail, or None for a classic-only framemap."""
    offset = framemap_tail_offset(data)
    if offset + 2 > len(data):
        return None
    reader = _Reader(data, offset)
    bone_count = reader.u16()
    if bone_count == 0:
        return None
    pose_count = reader.u8()
    bones = []
    for _ in range(bone_count):
        parent = reader.s16()
        poses = []
        for _ in range(pose_count):
            poses.append([reader.f32() for _ in range(16)])
            reader.offset += 12  # three floats the client never reads
        bones.append(SkeletalBone(parent=parent, local=poses))
    return SkeletalRig(base_id=base_id, pose_count=pose_count, bones=bones)


# --- matrix helpers (column-major 4x4, as gl-matrix) ---


def multiply(a: list[float], b: list[float]) -> list[float]:
    out = [0.0] * 16
    for c in range(4):
        for r in range(4):
            out[c * 4 + r] = (a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1]
                              + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3])
    return out


def invert(m: list[float]) -> list[float]:
    """gl-matrix mat4.invert; a singular matrix inverts to zeros."""
    a00, a01, a02, a03 = m[0], m[1], m[2], m[3]
    a10, a11, a12, a13 = m[4], m[5], m[6], m[7]
    a20, a21, a22, a23 = m[8], m[9], m[10], m[11]
    a30, a31, a32, a33 = m[12], m[13], m[14], m[15]
    b00 = a00 * a11 - a01 * a10
    b01 = a00 * a12 - a02 * a10
    b02 = a00 * a13 - a03 * a10
    b03 = a01 * a12 - a02 * a11
    b04 = a01 * a13 - a03 * a11
    b05 = a02 * a13 - a03 * a12
    b06 = a20 * a31 - a21 * a30
    b07 = a20 * a32 - a22 * a30
    b08 = a20 * a33 - a23 * a30
    b09 = a21 * a32 - a22 * a31
    b10 = a21 * a33 - a23 * a31
    b11 = a22 * a33 - a23 * a32
    det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06
    if det == 0.0:
        return [0.0] * 16
    det = 1.0 / det
    return [
        (a11 * b11 - a12 * b10 + a13 * b09) * det,
        (a02 * b10 - a01 * b11 - a03 * b09) * det,
        (a31 * b05 - a32 * b04 + a33 * b03) * det,
        (a22 * b04 - a21 * b05 - a23 * b03) * det,
        (a12 * b08 - a10 * b11 - a13 * b07) * det,
        (a00 * b11 - a02 * b08 + a03 * b07) * det,
        (a32 * b02 - a30 * b05 - a33 * b01) * det,
        (a20 * b05 - a22 * b02 + a23 * b01) * det,
        (a10 * b10 - a11 * b08 + a13 * b06) * det,
        (a01 * b08 - a00 * b10 - a03 * b06) * det,
        (a30 * b04 - a31 * b02 + a33 * b00) * det,
        (a21 * b02 - a20 * b04 - a23 * b00) * det,
        (a11 * b07 - a10 * b09 - a12 * b06) * det,
        (a00 * b09 - a01 * b07 + a02 * b06) * det,
        (a31 * b01 - a30 * b03 - a32 * b00) * det,
        (a20 * b03 - a21 * b01 + a22 * b00) * det,
    ]


def euler_from_inverse(m: list[float]) -> tuple[float, float, float]:
    """The client's SkeletalBone.getRotation, applied to an inverted local."""
    x = -math.asin(max(-1.0, min(1.0, m[6])))
    if abs(math.cos(x)) > 0.005:
        y = math.atan2(m[2], m[10])
        z = math.atan2(m[4], m[5])
    else:
        y = math.atan2(m[1], m[0])
        if m[6] >= 0:
            y = -y
        z = 0.0
    return x, y, z


def local_matrix(channels: tuple[float, ...]) -> list[float]:
    """A bone's local matrix from its nine channels: S * R(y * x * z), then t."""
    ax, ay, az = channels[0], channels[1], channels[2]
    sa, ca = math.sin(ax), math.cos(ax)
    sb, cb = math.sin(ay), math.cos(ay)
    sc, cc = math.sin(az), math.cos(az)
    rows = (
        (cb * cc + sb * sa * sc, -cb * sc + sb * sa * cc, sb * ca),
        (ca * sc, ca * cc, -sa),
        (-sb * cc + cb * sa * sc, sb * sc + cb * sa * cc, cb * ca),
    )
    scale = channels[6:9]
    out = [0.0] * 16
    for r in range(3):
        for c in range(3):
            out[c * 4 + r] = scale[r] * rows[r][c]
    out[12], out[13], out[14] = channels[3], channels[4], channels[5]
    out[15] = 1.0
    return out


# --- curves ---


@dataclass
class CurvePoint:
    x: int
    y: float
    in_x: float   # field2
    in_y: float   # field3
    out_x: float  # field4
    out_y: float  # field5


@dataclass
class Curve:
    curve_type: int
    start_interp: int
    end_interp: int
    bezier: bool
    points: list[CurvePoint]
    # interpolation state, as the client keeps it between calls
    point_index: int = 0
    point_index_updated: bool = True
    interp_linear: bool = False
    v: list[float] = field(default_factory=lambda: [0.0] * 10)

    @property
    def start_tick(self) -> int:
        return self.points[0].x

    @property
    def end_tick(self) -> int:
        return self.points[-1].x

    def _find_point(self, t: int) -> int:
        points = self.points
        index = self.point_index
        if not (index < 0 or points[index].x > t
                or (index + 1 < len(points) and points[index + 1].x <= t)):
            return index
        if not (self.start_tick <= t <= self.end_tick):
            return -1
        found = index
        lo, hi = 0, len(points) - 1
        while lo <= hi:
            mid = (lo + hi) >> 1
            if t < points[mid].x:
                if t > points[mid - 1].x:
                    found = mid - 1
                    break
                hi = mid - 1
            else:
                if t <= points[mid].x or t < points[mid + 1].x:
                    found = mid
                    break
                lo = mid + 1
        if found != self.point_index:
            self.point_index = found
            self.point_index_updated = True
        return self.point_index

    def value(self, t: int) -> float:
        """interpolateCurve for a tick inside [start_tick, end_tick]."""
        index = self._find_point(t)
        if index < 0 or index >= len(self.points):
            return 0.0
        point = self.points[index]
        nxt = self.points[index + 1] if index + 1 < len(self.points) else None
        hold = jump = False
        if point.out_x == 0.0 and point.out_y == 0.0:
            hold = True
        elif point.out_x == FLOAT_MAX and point.out_y == FLOAT_MAX:
            jump = True
        elif nxt is None:
            hold = True
        elif self.point_index_updated:
            self._fit(point, nxt)
            self.point_index_updated = False
        if hold:
            return point.y
        if jump:
            return nxt.y if point.x != t and nxt is not None else point.y
        v = self.v
        if self.bezier:
            return _evaluate_bezier(self, t)
        d = t - v[0]
        return v[5] + d * ((d * v[2] + v[3]) * d + v[4])

    def _fit(self, point: CurvePoint, nxt: CurvePoint) -> None:
        v = self.v
        x0 = float(point.x)
        y0 = point.y
        cx0 = point.out_x * THIRD + x0
        cy0 = point.out_y * THIRD + y0
        x1 = float(nxt.x)
        y1 = nxt.y
        cx1 = x1 - nxt.in_x * THIRD
        cy1 = y1 - nxt.in_y * THIRD
        if self.bezier:
            ny0, ny1 = cy0, cy1
            span = x1 - x0
            if span != 0.0:
                ctrl = [(cx0 - x0) / span, (cx1 - x0) / span]
                self.interp_linear = ctrl[0] == THIRD and ctrl[1] == TWO_THIRDS
                raw0, raw1 = ctrl
                if ctrl[0] < 0.0:
                    ctrl[0] = 0.0
                if ctrl[1] > 1.0:
                    ctrl[1] = 1.0
                if ctrl[0] > 1.0 or ctrl[1] < -1.0:
                    _clamp_controls(ctrl)
                if ctrl[0] != raw0 and raw0 != 0.0:
                    ny0 = (cy0 - y0) * ctrl[0] / raw0 + y0
                if raw1 != ctrl[1] and raw1 != 1.0:
                    ny1 = y1 - (1.0 - ctrl[1]) * (y1 - cy1) / (1.0 - raw1)
                v[0] = x0
                v[1] = x1
                a, b = ctrl
                d0 = a - 0.0
                d1 = b - a
                d2 = 1.0 - b
                dd = d1 - d0
                v[5] = d2 - d1 - dd
                v[4] = dd + dd + dd
                v[3] = d0 + d0 + d0
                v[2] = 0.0
                d0 = ny0 - y0
                d1 = ny1 - ny0
                d2 = y1 - ny1
                dd = d1 - d0
                v[9] = d2 - d1 - dd
                v[8] = dd + dd + dd
                v[7] = d0 + d0 + d0
                v[6] = y0
        else:
            v[0] = x0
            dx = x1 - x0
            dy = y1 - y0
            if dx == 0.0:
                # Two keys on one cycle: the client divides by zero here
                # (and skips the bad pose); the later key wins instead.
                v[2] = v[3] = v[4] = 0.0
                v[5] = y1
                return
            slope0 = slope1 = 0.0
            if cx0 - x0 != 0.0:
                slope0 = (cy0 - y0) / (cx0 - x0)
            if x1 - cx1 != 0.0:
                slope1 = (y1 - cy1) / (x1 - cx1)
            inv = 1.0 / (dx * dx)
            m0 = slope0 * dx
            m1 = slope1 * dx
            v[2] = inv * (m0 + m1 - dy - dy) / dx
            v[3] = inv * (dy + dy + dy - m0 - m0 - m1)
            v[4] = slope0
            v[5] = y0

    def samples(self, frame_count: int) -> list[float]:
        """The client's per-cycle values over [0, frame_count)."""
        out = []
        for t in range(frame_count):
            if self.start_tick <= t <= self.end_tick:
                out.append(self.value(t))
            else:
                out.append(0.0)
        return out


def _clamp_controls(ctrl: list[float]) -> None:
    """method3282: keep a Bezier's time controls monotonic."""
    ctrl[1] = 1.0 - ctrl[1]
    if ctrl[0] < 0.0:
        ctrl[0] = 0.0
    if ctrl[1] < 0.0:
        ctrl[1] = 0.0
    if ctrl[0] > 1.0 or ctrl[1] > 1.0:
        disc = 1.0 + ctrl[0] * (ctrl[0] - 2.0 + ctrl[1]) + (ctrl[1] - 2.0) * ctrl[1]
        if disc + ULP > 0.0:
            if ULP + ctrl[0] < 1.3333334:
                p = ctrl[0] - 2.0
                q = ctrl[0] - 1.0
                root = math.sqrt(max(0.0, p * p - 4.0 * q * q))
                upper = 0.5 * (root + -p)
                if ctrl[1] + ULP > upper:
                    ctrl[1] = upper - ULP
                else:
                    lower = (-p - root) * 0.5
                    if ctrl[1] < lower + ULP:
                        ctrl[1] = lower + ULP
            else:
                ctrl[0] = 1.3333334 - ULP
                ctrl[1] = 0.33333334 - ULP
    ctrl[1] = 1.0 - ctrl[1]


def _evaluate_bezier(curve: Curve, t: int) -> float:
    """method8290: solve the time cubic for s, then evaluate the value cubic."""
    v = curve.v
    if v[0] == t:
        u = 0.0
    elif t == v[1] or v[1] == v[0]:
        u = 1.0
    else:
        u = (t - v[0]) / (v[1] - v[0])
    if curve.interp_linear:
        s = u
    else:
        roots = [0.0] * 5
        status = _polynomial_roots([v[2] - u, v[3], v[4], v[5]], 3, 0.0, True,
                                   1.0, True, roots)
        s = roots[0] if status == 1 else 0.0
    return s * (v[7] + s * (s * v[9] + v[8])) + v[6]


def _horner(coeffs: list[float], last: int, x: float) -> float:
    """method6869: coefficients in ascending powers."""
    out = coeffs[last]
    for i in range(last - 1, -1, -1):
        out = out * x + coeffs[i]
    return out


def _polynomial_roots(coeffs: list[float], degree: int, lo: float, lo_closed: bool,
                      hi: float, hi_closed: bool, out: list[float]) -> int:
    """method5023: real roots of a polynomial in [lo, hi], in order."""
    total = sum(abs(coeffs[i]) for i in range(degree + 1))
    eps = (abs(lo) + abs(hi)) * (degree + 1) * ULP
    if total <= eps:
        return -1
    norm = [(1.0 / total) * coeffs[i] for i in range(degree + 1)]
    while degree >= 0 and abs(norm[degree]) < eps:
        degree -= 1
    if degree <= 0:
        return 0
    if degree == 1:
        out[0] = -norm[0] / norm[1]
        lo_ok = lo < out[0] + eps if lo_closed else lo < out[0] - eps
        hi_ok = hi > out[0] - eps if hi_closed else hi > out[0] + eps
        status = 1 if lo_ok and hi_ok else 0
        if status > 0:
            if lo_closed and out[0] < lo:
                out[0] = lo
            elif hi_closed and out[0] > hi:
                out[0] = hi
        return status

    poly, poly_degree = norm, degree
    derivative = [0.0] * (degree + 1)
    for i in range(1, degree + 1):
        derivative[i - 1] = i * norm[i]
    turning = [0.0] * (degree + 1)
    turning_count = _polynomial_roots(derivative, degree - 1, lo, False, hi, False,
                                      turning)
    if turning_count == -1:
        return 0

    status = 0
    skip = False
    f_right = 0.0
    x_right = 0.0
    for s in range(turning_count + 1):
        if status > degree:
            return status
        if s == 0:
            x_left = lo
            f_left = _horner(norm, degree, lo)
            if abs(f_left) <= eps and lo_closed:
                out[status] = lo
                status += 1
        else:
            x_left = x_right
            f_left = f_right
        if turning_count == s:
            x_right = hi
            skip = False
        else:
            x_right = turning[s]
        f_right = _horner(norm, degree, x_right)
        if skip:
            skip = False
        elif abs(f_right) < eps:
            if turning_count != s or hi_closed:
                out[status] = x_right
                status += 1
                skip = True
        elif (f_left < 0.0 < f_right) or (f_left > 0.0 > f_right):
            slot = status
            status += 1
            out[slot] = _bracketed_root(poly, poly_degree, x_left, x_right)
            if status > 1 and out[status - 2] >= out[status - 1] - eps:
                out[status - 2] = 0.5 * (out[status - 2] + out[status - 1])
                status -= 1
    return status


def _bracketed_root(poly: list[float], degree: int, a: float, b: float) -> float:
    """The client's Brent-style refinement of a root bracketed by [a, b]."""
    fa = _horner(poly, degree, a)
    if abs(fa) < ULP:
        return a
    fb = _horner(poly, degree, b)
    if abs(fb) < ULP:
        return b
    c = fc = d = e = 0.0
    reset = True
    for _ in range(200):  # the client loops until it converges
        if reset:
            c = a
            fc = fa
            d = b - a
            e = d
            reset = False
        if abs(fc) < abs(fb):
            a, b, c = b, c, b
            fa, fb, fc = fb, fc, fb
        tol = ULP2 * abs(b) + 0.0
        mid = 0.5 * (c - b)
        if not (abs(mid) > tol and fb != 0.0):
            break
        if abs(e) < tol or abs(fa) <= abs(fb):
            d = mid
            e = mid
        else:
            ratio = fb / fa
            if a == c or fc == 0.0:
                p = mid * 2.0 * ratio
                q = 1.0 - ratio
            else:
                qa = fa / fc
                rb = fb / fc
                p = ratio * (mid * 2.0 * qa * (qa - rb) - (rb - 1.0) * (b - a))
                q = (rb - 1.0) * (qa - 1.0) * (ratio - 1.0)
            if p > 0.0:
                q = -q
            else:
                p = -p
            prev_e = e
            e = d
            if 2.0 * p < 3.0 * mid * q - abs(q * tol) and p < abs(q * prev_e * 0.5):
                d = p / q
            else:
                d = mid
                e = mid
        a = b
        fa = fb
        if abs(d) > tol:
            b += d
        elif mid > 0.0:
            b += tol
        else:
            b -= tol
        fb = _horner(poly, degree, b)
        if fc != 0.0 and fb * (fc / abs(fc)) > 0.0:
            reset = True
    return b


def decode_curve(reader: _Reader, curve_type: int) -> Curve:
    count = reader.u16()
    reader.u8()  # the curve's own type byte, unused by the client
    start_interp = reader.u8()
    end_interp = reader.u8()
    bezier = reader.u8() != 0
    points = []
    for _ in range(count):
        points.append(CurvePoint(
            x=reader.s16(), y=reader.f32(), in_x=reader.f32(), in_y=reader.f32(),
            out_x=reader.f32(), out_y=reader.f32()))
    return Curve(curve_type=curve_type, start_interp=start_interp,
                 end_interp=end_interp, bezier=bezier, points=points)


# --- clips ---


@dataclass
class SkeletalClip:
    clip_id: int
    version: int
    base_id: int
    pose_id: int
    bone_curves: dict[int, dict[int, Curve]] = field(default_factory=dict)
    alpha_curves: dict[int, Curve] = field(default_factory=dict)

    @property
    def end_tick(self) -> int:
        ends = [c.end_tick for slots in self.bone_curves.values()
                for c in slots.values() if c.points]
        ends += [c.end_tick for c in self.alpha_curves.values() if c.points]
        return max(ends) if ends else 0


def decode_skeletal_clip(clip_id: int, data: bytes) -> SkeletalClip:
    reader = _Reader(data)
    version = reader.u8()
    base_id = reader.u16()
    reader.u16()
    reader.u16()
    pose_id = reader.u8()
    clip = SkeletalClip(clip_id=clip_id, version=version, base_id=base_id,
                        pose_id=pose_id)
    for _ in range(reader.u16()):
        transform = reader.u8()
        index = reader.short_smart()
        curve_type = reader.u8()
        curve = decode_curve(reader, curve_type)
        slot = CURVE_INDICES[curve_type] if 0 <= curve_type < len(CURVE_INDICES) else -1
        if not curve.points:
            continue
        if transform == TRANSFORM_BONE and slot >= 0 and index >= 0:
            clip.bone_curves.setdefault(index, {})[slot] = curve
        elif transform == TRANSFORM_ALPHA and index >= 0:
            clip.alpha_curves[index] = curve
    if reader.offset != len(data):
        raise ValueError(
            f"skeletal clip {clip_id}: {len(data) - reader.offset} trailing bytes")
    return clip
