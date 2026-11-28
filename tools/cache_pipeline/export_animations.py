"""Export OSRS animation data from cache to a binary .anims file.

Supports both 317-format (tarnish) and modern OpenRS2 flat file caches.
Reads framebases, frame archives, and sequence (animation) definitions.
Outputs a compact binary consumable by osrs_pvp_anim.h.

317 cache sources:
  - framebases.dat: from config archive (index 0, file 2)
  - seq.dat: from config archive
  - frame archives: from cache index 2

Modern cache sources:
  - frame bases: index 1 (each group is a framebase)
  - sequences: config index 2, group 12
  - frame archives: index 0

Usage (317 cache):
    uv run python scripts/export_animations.py \
        --cache ../reference/tarnish/game-server/data/cache \
        --output data/equipment.anims

Usage (modern cache):
    uv run python scripts/export_animations.py \
        --modern-cache ../reference/osrs-cache-modern \
        --output data/equipment.anims
"""

import argparse
import gzip
import io
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from export_collision_map import (
    CONFIG_INDEX,
    CacheReader,
    decode_archive,
    hash_archive_name,
)
from modern_cache_reader import ModernCacheReader
from rc_cache import (
    CONFIG_SEQUENCE,
    RcCacheStore,
    decode_sequence_definition,
    load_required_frames,
    read_config_group,
)
from rc_cache.skeletal import (
    INDEX_ANIMAYAS,
    SkeletalClip,
    SkeletalRig,
    decode_skeletal_clip,
    decode_skeletal_rig,
)

CONFIG_ARCHIVE = 2
FRAME_CACHE_INDEX = 2  # cache index for animation frame archives (317)
MODERN_FRAME_INDEX = 0  # modern cache: frame archives
MODERN_FRAMEBASE_INDEX = 1  # modern cache: frame bases
SPOTANIM_BIN_MAGIC = 0x544F5053
OBJECT_ANIM_BIN_MAGIC = 0x4D4E414F
ITEM_RENDER_BIN_MAGIC = 0x4D455249
ITEM_RENDER_V2 = 2
MISSING_U32 = 0xFFFFFFFF


# --- binary reading helpers ---


def read_ubyte(buf: io.BytesIO) -> int:
    """Read unsigned byte from stream."""
    b = buf.read(1)
    if not b:
        return 0
    return b[0]


def read_ushort(buf: io.BytesIO) -> int:
    """Read big-endian unsigned short from stream."""
    b = buf.read(2)
    if len(b) < 2:
        return 0
    return (b[0] << 8) | b[1]


def read_short_smart(buf: io.BytesIO) -> int:
    """Read signed short smart (same as Java Buffer.readShortSmart).

    Single byte (peek < 128): value - 64 (range -64 to 63)
    Two bytes:                value - 0xC000 (range -16384 to 16383)
    """
    pos = buf.tell()
    peek = buf.read(1)
    if not peek:
        return 0
    val = peek[0]
    if val < 128:
        return val - 64
    buf.seek(pos)
    raw = struct.unpack(">H", buf.read(2))[0]
    return raw - 0xC000


def read_medium(buf: io.BytesIO) -> int:
    """Read 3-byte big-endian medium int."""
    b = buf.read(3)
    if len(b) < 3:
        return 0
    return (b[0] << 16) | (b[1] << 8) | b[2]


def read_int(buf: io.BytesIO) -> int:
    """Read big-endian signed 32-bit int."""
    b = buf.read(4)
    if len(b) < 4:
        return 0
    val = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]
    if val >= 0x80000000:
        val -= 0x100000000
    return val


# --- data structures ---


@dataclass
class FrameBaseDef:
    """Transform slot layout — defines which vertex groups each slot operates on.

    Each slot has a type (0=origin, 1=translate, 2=rotate, 3=scale, 5=alpha)
    and a list of vertex group label indices (frameMaps).
    """

    base_id: int = 0
    slot_count: int = 0
    types: list[int] = field(default_factory=list)
    frame_maps: list[list[int]] = field(default_factory=list)


@dataclass
class FrameDef:
    """Single animation frame — a list of transforms to apply.

    Each entry references a slot in the FrameBase and provides dx/dy/dz values.
    Origin slots (type 0) auto-inserted before non-origin transforms.
    """

    framebase_id: int = 0
    translator_count: int = 0
    slot_indices: list[int] = field(default_factory=list)
    dx: list[int] = field(default_factory=list)
    dy: list[int] = field(default_factory=list)
    dz: list[int] = field(default_factory=list)


@dataclass
class SequenceDef:
    """Animation sequence — ordered frames with timing and blend metadata.

    primaryFrameIds encode (groupId << 16 | fileId) for cache frame lookup.
    interleaveOrder defines which slots come from secondary (idle/walk) animation.
    """

    seq_id: int = 0
    frame_count: int = 0
    frame_delays: list[int] = field(default_factory=list)
    primary_frame_ids: list[int] = field(default_factory=list)
    frame_step: int = -1
    interleave_order: list[int] = field(default_factory=list)
    priority: int = 5
    loop_count: int = 99
    walk_flag: int = -1  # opcode 10: 0=stall movement, -1=default (derive from interleave)
    run_flag: int = -1   # opcode 9: 0=stall pre-anim steps, -1=default
    left_hand_item: int = -1   # opcode 6: 0 empties the hand, 512 up is an item
    right_hand_item: int = -1  # opcode 7: as above


# --- parsing ---


def parse_framebases(data: bytes) -> dict[int, FrameBaseDef]:
    """Parse framebases.dat from config archive.

    Format: u16 count, then for each: u16 id, u16 size, [size bytes of framebase data].
    """
    buf = io.BytesIO(data)
    count = read_ushort(buf)
    bases: dict[int, FrameBaseDef] = {}

    for _ in range(count):
        base_id = read_ushort(buf)
        file_size = read_ushort(buf)
        file_data = buf.read(file_size)

        fb = FrameBaseDef(base_id=base_id)
        fbuf = io.BytesIO(file_data)

        fb.slot_count = read_ubyte(fbuf)
        fb.types = [read_ubyte(fbuf) for _ in range(fb.slot_count)]

        map_lengths = [read_ubyte(fbuf) for _ in range(fb.slot_count)]
        fb.frame_maps = []
        for length in map_lengths:
            fb.frame_maps.append([read_ubyte(fbuf) for _ in range(length)])

        bases[base_id] = fb

    return bases


def parse_frame_archive(
    group_id: int, data: bytes, framebases: dict[int, FrameBaseDef],
) -> dict[int, FrameDef]:
    """Parse a frame archive from cache index 2.

    Format: u16 highestFileId, then for each: u16 fileId, u24 fileSize, [fileSize bytes].
    Each frame is a NormalFrame referencing a FrameBase.
    """
    buf = io.BytesIO(data)
    highest_file_id = read_ushort(buf)
    frames: dict[int, FrameDef] = {}

    for _ in range(highest_file_id + 1):
        if buf.tell() >= len(data):
            break

        file_id = read_ushort(buf)
        file_size = read_medium(buf)

        if file_size <= 0 or buf.tell() + file_size > len(data):
            break

        file_data = buf.read(file_size)
        frame = _parse_normal_frame(group_id, file_id, file_data, framebases)
        if frame is not None:
            frames[file_id] = frame

        if file_id >= highest_file_id:
            break

    return frames


def _parse_normal_frame(
    group_id: int,
    file_id: int,
    data: bytes,
    framebases: dict[int, FrameBaseDef],
) -> FrameDef | None:
    """Parse a NormalFrame from raw bytes. Mirrors Java NormalFrame constructor."""
    fbuf = io.BytesIO(data)

    framebase_id = read_ushort(fbuf)
    slot_count = read_ubyte(fbuf)

    fb = framebases.get(framebase_id)
    if fb is None:
        return None

    types = fb.types

    # read attribute bytes (one per slot)
    attr_start = fbuf.tell()
    attributes = [read_ubyte(fbuf) for _ in range(slot_count)]

    # data stream starts after attributes
    dbuf = io.BytesIO(data)
    dbuf.seek(slot_count + attr_start)

    slot_indices: list[int] = []
    dx_list: list[int] = []
    dy_list: list[int] = []
    dz_list: list[int] = []

    last_i = -1
    for i in range(slot_count):
        attr = attributes[i]
        if attr <= 0:
            continue

        # get the slot type from the framebase
        slot_type = types[i] if i < len(types) else 0

        # auto-insert preceding origin slot (type 0) if this slot isn't an origin
        if slot_type != 0:
            for j in range(i - 1, last_i, -1):
                if j < len(types) and types[j] == 0:
                    slot_indices.append(j)
                    dx_list.append(0)
                    dy_list.append(0)
                    dz_list.append(0)
                    break

        slot_indices.append(i)

        default_val = 128 if slot_type == 3 else 0
        dx_list.append(read_short_smart(dbuf) if (attr & 1) else default_val)
        dy_list.append(read_short_smart(dbuf) if (attr & 2) else default_val)
        dz_list.append(read_short_smart(dbuf) if (attr & 4) else default_val)

        last_i = i

    frame = FrameDef(
        framebase_id=framebase_id,
        translator_count=len(slot_indices),
        slot_indices=slot_indices,
        dx=dx_list,
        dy=dy_list,
        dz=dz_list,
    )
    return frame


def parse_sequences(data: bytes) -> dict[int, SequenceDef]:
    """Parse seq.dat from config archive. Mirrors Java Animation.unpackConfig."""
    buf = io.BytesIO(data)
    highest_file_id = read_ushort(buf)
    seqs: dict[int, SequenceDef] = {}

    for _ in range(highest_file_id):
        if buf.tell() >= len(data):
            break

        seq_id = read_ushort(buf)
        if seq_id == 0xFFFF or seq_id >= 32767:
            continue

        anim_length = read_ushort(buf)
        anim_data = buf.read(anim_length)

        seq = _parse_sequence(seq_id, anim_data)
        if seq is not None:
            seqs[seq_id] = seq

        if seq_id >= highest_file_id:
            break

    return seqs


def _parse_sequence(seq_id: int, data: bytes) -> SequenceDef | None:
    """Parse a single animation sequence from opcode stream."""
    seq = SequenceDef(seq_id=seq_id)
    buf = io.BytesIO(data)

    while True:
        opcode = read_ubyte(buf)
        if opcode == 0:
            break
        elif opcode == 1:
            seq.frame_count = read_ushort(buf)
            seq.frame_delays = [read_ushort(buf) for _ in range(seq.frame_count)]
            file_ids = [read_ushort(buf) for _ in range(seq.frame_count)]
            group_ids = [read_ushort(buf) for _ in range(seq.frame_count)]
            seq.primary_frame_ids = [
                (group_ids[i] << 16) | file_ids[i] for i in range(seq.frame_count)
            ]
        elif opcode == 2:
            seq.frame_step = read_ushort(buf)
        elif opcode == 3:
            n = read_ubyte(buf)
            seq.interleave_order = [read_ubyte(buf) for _ in range(n)]
        elif opcode == 4:
            pass  # allowsRotation = true
        elif opcode == 5:
            seq.priority = read_ubyte(buf)
        elif opcode == 6:
            seq.left_hand_item = read_ushort(buf)
        elif opcode == 7:
            seq.right_hand_item = read_ushort(buf)
        elif opcode == 8:
            seq.loop_count = read_ubyte(buf)
        elif opcode == 9:
            seq.run_flag = read_ubyte(buf)
        elif opcode == 10:
            seq.walk_flag = read_ubyte(buf)
        elif opcode == 11:
            read_ubyte(buf)  # type
        elif opcode == 12:
            n = read_ubyte(buf)
            for _ in range(n):
                read_ushort(buf)
            for _ in range(n):
                read_ushort(buf)
        elif opcode == 13:
            n = read_ubyte(buf)
            for _ in range(n):
                read_medium(buf)
        elif opcode == 14:
            read_int(buf)  # skeletalFrameId
        elif opcode == 15:
            n = read_ushort(buf)
            for _ in range(n):
                read_ushort(buf)
                read_medium(buf)
        elif opcode == 16:
            read_ushort(buf)  # rangeBegin
            read_ushort(buf)  # rangeEnd
        elif opcode == 17:
            n = read_ubyte(buf)
            for _ in range(n):
                read_ubyte(buf)
        else:
            print(f"  warning: unknown seq opcode {opcode} for id {seq_id}", file=sys.stderr)
            break

    if seq.frame_count == 0:
        seq.frame_count = 1
        seq.primary_frame_ids = [-1]
        seq.frame_delays = [-1]

    return seq


# --- binary output ---


ANIM_MAGIC = 0x414E494D  # legacy v1 wrote this little-endian, producing bytes "MINA"
ANIM2_MAGIC = b"ANM2"
ANIM_FORMAT_VERSION = 4
ANIM_HEADER_SIZE = 24
ANIM_FLAG_NORMAL_FRAMES = 1 << 0
ANIM_FLAG_PRESENTATION_METADATA_OMITTED = 1 << 1
ANIM_FLAG_SKELETAL = 1 << 2
SKELETAL_CONSTANT = 0
SKELETAL_SAMPLES = 1


@dataclass
class AnimationWriteStats:
    framebase_count: int = 0
    sequence_count: int = 0
    sequence_frame_count: int = 0
    skeletal_sequence_count: int = 0
    skeletal_clip_count: int = 0
    skeletal_rig_count: int = 0
    skipped_missing_frames: list[int] = field(default_factory=list)


@dataclass
class SkeletalExport:
    """The rigs and clips the exported skeletal sequences play.

    `frames[clip_id]` is how many cycles of the clip any exported sequence
    reaches (its largest `anim_maya_end`); only those are sampled.
    """

    rigs: dict[int, SkeletalRig] = field(default_factory=dict)
    clips: dict[int, SkeletalClip] = field(default_factory=dict)
    frames: dict[int, int] = field(default_factory=dict)
    framebases: dict[int, FrameBaseDef] = field(default_factory=dict)


def _is_skeletal(seq) -> bool:
    return getattr(seq, "anim_maya_id", -1) >= 0


def load_skeletal_export(store: RcCacheStore, sequences: dict, seq_ids: set[int]) -> SkeletalExport:
    """Decode the clips and rigs behind the skeletal sequences in seq_ids."""
    export = SkeletalExport()
    groups: dict[int, dict[int, bytes]] = {}
    for seq_id in sorted(seq_ids):
        seq = sequences.get(seq_id)
        if seq is None or not _is_skeletal(seq):
            continue
        clip_id = seq.anim_maya_id
        end = max(1, seq.anim_maya_end)
        if clip_id in export.clips:
            export.frames[clip_id] = max(export.frames[clip_id], end)
            continue
        group = clip_id >> 16
        if group not in groups:
            try:
                groups[group] = store.read_group(INDEX_ANIMAYAS, group)
            except (KeyError, FileNotFoundError):
                groups[group] = {}
        data = groups[group].get(clip_id & 0xFFFF)
        if data is None:
            continue
        clip = decode_skeletal_clip(clip_id, data)
        if clip.base_id not in export.rigs:
            raw = store.read_container(MODERN_FRAMEBASE_INDEX, clip.base_id)
            rig = decode_skeletal_rig(clip.base_id, raw) if raw else None
            if rig is None or clip.pose_id >= rig.pose_count:
                continue
            export.rigs[clip.base_id] = rig
            export.framebases[clip.base_id] = parse_modern_framebase(clip.base_id, raw)
        export.clips[clip_id] = clip
        export.frames[clip_id] = end
    return export


def _quantize(values: list[float]) -> tuple[int, float, float, list[int]]:
    """(encoding, base, step, codes): base + code * step reproduces a value."""
    lo = min(values)
    hi = max(values)
    if lo == hi:
        return SKELETAL_CONSTANT, lo, 0.0, []
    step = (hi - lo) / 65535.0
    return SKELETAL_SAMPLES, lo, step, [
        max(0, min(65535, int(round((v - lo) / step)))) for v in values]


def _write_skeletal_sections(f, skeletal: SkeletalExport, clip_ids: list[int]) -> None:
    """Rigs, then clips, after the sequences (format v4, ANIM_FLAG_SKELETAL).

    rig:  u16 base_id, u16 bone_count, u8 pose_count, then per bone
          i16 parent and per pose 9 f32 bind defaults (rotation, translation,
          scale x/y/z) and 12 f32 of the inverse model bind (3x4,
          column-major).
    clip: u32 clip_id, u16 base_id, u8 pose_id, u16 frame_count,
          u16 bone_channels, u16 alpha_channels, then each channel:
          u16 bone (or framemap slot), u8 channel (0-8; 0 for alpha),
          u8 encoding, f32 base, f32 step, and for encoding 1 frame_count
          u16 codes (value = base + code * step).
    """
    rig_ids = sorted({skeletal.clips[c].base_id for c in clip_ids})
    f.write(struct.pack("<II", len(rig_ids), len(clip_ids)))
    for base_id in rig_ids:
        rig = skeletal.rigs[base_id]
        f.write(struct.pack("<HHB", base_id, len(rig.bones), rig.pose_count))
        defaults = [rig.bind_defaults(p) for p in range(rig.pose_count)]
        inverses = [rig.inverse_binds(p) for p in range(rig.pose_count)]
        for b, bone in enumerate(rig.bones):
            f.write(struct.pack("<h", bone.parent))
            for p in range(rig.pose_count):
                f.write(struct.pack("<9f", *defaults[p][b]))
                inv = inverses[p][b]
                f.write(struct.pack("<12f", inv[0], inv[1], inv[2], inv[4], inv[5], inv[6],
                                    inv[8], inv[9], inv[10], inv[12], inv[13], inv[14]))
    for clip_id in clip_ids:
        clip = skeletal.clips[clip_id]
        frames = skeletal.frames[clip_id]
        bone_channels = [(bone, slot, curve)
                         for bone, slots in sorted(clip.bone_curves.items())
                         for slot, curve in sorted(slots.items())]
        alpha_channels = [(group, 0, curve)
                          for group, curve in sorted(clip.alpha_curves.items())]
        f.write(struct.pack("<IHBHHH", clip_id, clip.base_id, clip.pose_id, frames,
                            len(bone_channels), len(alpha_channels)))
        for index, slot, curve in bone_channels + alpha_channels:
            encoding, base, step, codes = _quantize(curve.samples(frames))
            f.write(struct.pack("<HBBff", index, slot, encoding, base, step))
            if encoding == SKELETAL_SAMPLES:
                f.write(struct.pack(f"<{frames}H", *codes))


def _as_i8(value: int) -> int:
    return max(-128, min(127, int(value)))


def write_animations_binary(
    output_path: Path,
    framebases: dict[int, FrameBaseDef],
    all_frames: dict[int, dict[int, FrameDef]],
    sequences: dict[int, SequenceDef],
    needed_seq_ids: set[int],
    skeletal: SkeletalExport | None = None,
) -> AnimationWriteStats:
    """Write animation data to .anims binary format.

    Only exports sequences in needed_seq_ids and their referenced framebases/frames.
    A skeletal sequence is written with no frames and its clip id; the rigs
    and sampled clips follow the sequences (ANIM_FLAG_SKELETAL, see
    _write_skeletal_sections). Its framemap is kept for alpha channels.

    Binary layout:
      header:
        char[4] magic ("ANM2")
        uint16  version (=4)
        uint16  header_size
        uint32  framebase_count
        uint32  sequence_count
        uint32  sequence_frame_count
        uint32  flags

      framebases section (sorted by id):
        for each framebase:
          uint16 base_id
          uint8  slot_count
          uint8[slot_count] types
          for each slot:
            uint8 map_length
            uint8[map_length] frame_map entries

      sequences section:
        for each sequence:
          uint16 seq_id
          uint16 frame_count
          uint8  interleave_count (0 if none)
          uint8[interleave_count] interleave_order
          int8   walk_flag (-1=default, 0=stall movement during anim)
          uint16 left_hand_item, right_hand_item (0xFFFF = keep the hand)
          int32  clip_id (-1 = classic frames), then for a clip:
                 uint16 maya_start, uint16 maya_end, uint8 mask_bytes
                 (0 or 32), mask (bit b set: bone b plays the movement)
          for each frame in sequence:
            uint16 delay (game ticks)
            uint16 framebase_id
            uint8  translator_count
            for each translator:
              uint8  slot_index
              int16  dx
              int16  dy
              int16  dz
    """
    output_path.parent.mkdir(parents=True, exist_ok=True)

    # collect needed framebases from sequences
    needed_bases: set[int] = set()
    valid_seqs: list[SequenceDef] = []
    stats = AnimationWriteStats()
    skeletal_clip_ids: set[int] = set()
    for seq_id in sorted(needed_seq_ids):
        seq = sequences.get(seq_id)
        if seq is None:
            continue

        if _is_skeletal(seq):
            clip = skeletal.clips.get(seq.anim_maya_id) if skeletal else None
            if clip is None:
                stats.skipped_missing_frames.append(seq_id)
                continue
            skeletal_clip_ids.add(seq.anim_maya_id)
            needed_bases.add(clip.base_id)
            valid_seqs.append(seq)
            continue

        # check all frames exist
        has_frames = True
        seq_bases: set[int] = set()
        for fid in seq.primary_frame_ids:
            if fid == -1:
                continue
            group_id = fid >> 16
            file_id = fid & 0xFFFF
            group = all_frames.get(group_id)
            if group is None or file_id not in group:
                has_frames = False
                break
            seq_bases.add(group[file_id].framebase_id)

        if has_frames:
            needed_bases.update(seq_bases)
            valid_seqs.append(seq)
        else:
            stats.skipped_missing_frames.append(seq_id)

    # remap framebase IDs to compact indices
    if skeletal:
        framebases = {**skeletal.framebases, **framebases}
    sorted_bases = sorted(needed_bases)
    sequence_frame_count = sum(0 if _is_skeletal(seq) else seq.frame_count
                               for seq in valid_seqs)
    clip_ids = sorted(skeletal_clip_ids)
    flags = ANIM_FLAG_NORMAL_FRAMES | ANIM_FLAG_PRESENTATION_METADATA_OMITTED
    if clip_ids:
        flags |= ANIM_FLAG_SKELETAL
    stats.framebase_count = len(sorted_bases)
    stats.sequence_count = len(valid_seqs)
    stats.sequence_frame_count = sequence_frame_count
    stats.skeletal_sequence_count = sum(1 for seq in valid_seqs if _is_skeletal(seq))
    stats.skeletal_clip_count = len(clip_ids)
    stats.skeletal_rig_count = len({skeletal.clips[c].base_id for c in clip_ids})

    with open(output_path, "wb") as f:
        f.write(ANIM2_MAGIC)
        f.write(struct.pack("<HHIIII",
                            ANIM_FORMAT_VERSION,
                            ANIM_HEADER_SIZE,
                            len(sorted_bases),
                            len(valid_seqs),
                            sequence_frame_count,
                            flags))

        # framebases section
        for base_id in sorted_bases:
            fb = framebases[base_id]
            f.write(struct.pack("<H", base_id))
            f.write(struct.pack("B", fb.slot_count))
            for t in fb.types:
                f.write(struct.pack("B", t))
            for fmap in fb.frame_maps:
                f.write(struct.pack("B", len(fmap)))
                for entry in fmap:
                    f.write(struct.pack("B", entry))

        # sequences section
        for seq in valid_seqs:
            skeletal_seq = _is_skeletal(seq)
            f.write(struct.pack("<H", seq.seq_id))
            f.write(struct.pack("<H", 0 if skeletal_seq else seq.frame_count))

            il = seq.interleave_order
            f.write(struct.pack("B", len(il)))
            for v in il:
                f.write(struct.pack("B", v))

            # walk_flag: signed int8 (-1=default/no stall, 0=stall movement)
            # matches Animation.java walkFlag from opcode 10
            f.write(struct.pack("b", _as_i8(seq.walk_flag)))
            # What the hands hold while this plays; 0xFFFF leaves them alone.
            f.write(struct.pack("<HH", seq.left_hand_item & 0xFFFF,
                                seq.right_hand_item & 0xFFFF))
            if not skeletal_seq:
                f.write(struct.pack("<i", -1))
            else:
                f.write(struct.pack("<iHH", seq.anim_maya_id, seq.anim_maya_start,
                                    seq.anim_maya_end))
                masks = [m for m in seq.anim_maya_masks if 0 <= m < 256]
                if masks:
                    bits = bytearray(32)
                    for m in masks:
                        bits[m >> 3] |= 1 << (m & 7)
                    f.write(struct.pack("B", 32))
                    f.write(bytes(bits))
                else:
                    f.write(struct.pack("B", 0))
                continue

            for i in range(seq.frame_count):
                delay = seq.frame_delays[i]
                f.write(struct.pack("<H", max(0, delay)))

                fid = seq.primary_frame_ids[i]
                if fid == -1:
                    # empty frame
                    f.write(struct.pack("<H", 0xFFFF))
                    f.write(struct.pack("B", 0))
                    continue

                group_id = fid >> 16
                file_id = fid & 0xFFFF
                frame = all_frames[group_id][file_id]

                f.write(struct.pack("<H", frame.framebase_id))
                f.write(struct.pack("B", frame.translator_count))

                for j in range(frame.translator_count):
                    f.write(struct.pack("B", frame.slot_indices[j]))
                    f.write(struct.pack("<h", frame.dx[j]))
                    f.write(struct.pack("<h", frame.dy[j]))
                    f.write(struct.pack("<h", frame.dz[j]))

        if clip_ids:
            _write_skeletal_sections(f, skeletal, clip_ids)

    file_size = output_path.stat().st_size
    print(f"\nwrote {file_size:,} bytes to {output_path}")
    print(
        f"  ANM2 v{ANIM_FORMAT_VERSION}: {len(sorted_bases)} framebases, "
        f"{len(valid_seqs)} sequences, {sequence_frame_count} sequence frames"
    )
    if clip_ids:
        print(
            f"  skeletal: {stats.skeletal_sequence_count} sequences, "
            f"{stats.skeletal_clip_count} clips, {stats.skeletal_rig_count} rigs"
        )
    if stats.skipped_missing_frames:
        print(
            f"  warning: skipped {len(stats.skipped_missing_frames)} sequences "
            "with missing frame data"
        )
    return stats


# --- known animation IDs for PvP simulation ---

# player default animations
ANIM_IDLE = 808
ANIM_WALK = 819
ANIM_RUN = 824
ANIM_TURN_180 = 820
ANIM_TURN_CW = 821
ANIM_TURN_CCW = 822

# attack animations by weapon (from OSRS wiki)
ANIM_WHIP_ATTACK = 1658
ANIM_WHIP_SPEC = 1658
ANIM_STAFF_BASH = 393
ANIM_STAFF_SLAM = 414
ANIM_DAGGER_STAB = 376
ANIM_DAGGER_SPEC = 1062
ANIM_CROSSBOW_SHOOT = 4230
ANIM_SCIMITAR_SLASH = 390
ANIM_LONGSWORD_SLASH = 390
ANIM_2H_SLASH = 407
ANIM_MAUL_CRUSH = 1665
ANIM_MAUL_SPEC = 1667
ANIM_CLAWS_SLASH = 393
ANIM_CLAWS_SPEC = 7514
ANIM_GODSWORD_SLASH = 7045
ANIM_GODSWORD_READY = 7053
ANIM_GODSWORD_WALK = 7052
ANIM_GODSWORD_RUN = 7043
ANIM_GODSWORD_TURN = 7044
ANIM_GODSWORD_WALK_LEFT = 7048
ANIM_GODSWORD_WALK_RIGHT = 7047
ANIM_GODSWORD_BLOCK = 7056
ANIM_GODSWORD_SPEC_AGS = 7644
ANIM_BALLISTA_SHOOT = 7218
ANIM_DARK_BOW_SHOOT = 426
ANIM_JAVELIN_THROW = 806
ANIM_WARHAMMER_CRUSH = 401
ANIM_WARHAMMER_SPEC = 1378
ANIM_RAPIER_STAB = 8145
ANIM_MACE_CRUSH = 400
ANIM_INQUISITOR_SPEC = 1060
ANIM_ELDER_MAUL_CRUSH = 7516
ANIM_VOIDWAKER_SPEC = 1378
ANIM_VLS_SLASH = 390
ANIM_VLS_SPEC = 7515

# magic animations
ANIM_CAST_STANDARD = 1162
ANIM_CAST_ICE_BARRAGE = 1979
ANIM_CAST_BLOOD_BARRAGE = 1979
ANIM_CAST_VENGEANCE = 4410

# eating / potions
ANIM_EAT = 829
ANIM_DRINK = 829

# defensive
ANIM_BLOCK_SHIELD = 1156
ANIM_BLOCK_MELEE = 424
ANIM_DEATH = 836
ANIM_PUNCH = 422

# kodai wand
ANIM_KODAI_BASH = 414
ANIM_VOLATILE_SPEC = 8532

# all animation IDs we want to export
NEEDED_ANIMATIONS = {
    ANIM_IDLE, ANIM_WALK, ANIM_RUN,
    ANIM_TURN_180, ANIM_TURN_CW, ANIM_TURN_CCW,
    ANIM_WHIP_ATTACK, ANIM_STAFF_BASH, ANIM_STAFF_SLAM,
    ANIM_DAGGER_STAB, ANIM_DAGGER_SPEC,
    ANIM_CROSSBOW_SHOOT, ANIM_SCIMITAR_SLASH,
    ANIM_2H_SLASH, ANIM_MAUL_CRUSH, ANIM_MAUL_SPEC,
    ANIM_CLAWS_SLASH, ANIM_CLAWS_SPEC,
    ANIM_GODSWORD_SLASH, ANIM_GODSWORD_READY, ANIM_GODSWORD_WALK,
    ANIM_GODSWORD_RUN, ANIM_GODSWORD_TURN, ANIM_GODSWORD_WALK_LEFT,
    ANIM_GODSWORD_WALK_RIGHT, ANIM_GODSWORD_BLOCK,
    ANIM_GODSWORD_SPEC_AGS,
    ANIM_BALLISTA_SHOOT, ANIM_DARK_BOW_SHOOT,
    ANIM_JAVELIN_THROW,
    ANIM_WARHAMMER_CRUSH, ANIM_WARHAMMER_SPEC,
    ANIM_RAPIER_STAB, ANIM_MACE_CRUSH, ANIM_INQUISITOR_SPEC,
    ANIM_ELDER_MAUL_CRUSH, ANIM_VOIDWAKER_SPEC,
    ANIM_VLS_SLASH, ANIM_VLS_SPEC,
    ANIM_CAST_STANDARD, ANIM_CAST_ICE_BARRAGE,
    ANIM_CAST_VENGEANCE,
    ANIM_EAT,
    ANIM_BLOCK_SHIELD, ANIM_BLOCK_MELEE,
    ANIM_DEATH, ANIM_PUNCH,
    ANIM_KODAI_BASH, ANIM_VOLATILE_SPEC,
    # spotanim effect animations (spell effects, projectiles)
    653,   # magic splash (GFX 85)
    1964,  # ice barrage projectile (GFX 368)
    1965,  # ice barrage impact (GFX 369)
    1967,  # blood barrage impact (GFX 377)
    # zulrah NPC animations
    5068, 5069, 5070, 5071, 5072,  # zulrah attack/idle/dive/surface
    5806, 5807,                     # zulrah additional anims
    # snakeling animations
    1721,  # snakeling idle
    140,   # snakeling melee attack
    185,   # snakeling magic attack
    138,   # snakeling death
    2405,  # snakeling walk
    # zulrah spotanim/projectile animations
    5358,  # GFX 1044 ranged projectile / GFX 1047 snakeling spawn orb
    3151,  # GFX 1045 toxic cloud
    6648,  # GFX 1046 magic projectile
    # player weapon attack animations (zulrah encounter)
    1167,  # trident cast wave (HUMAN_CASTWAVE_STAFF)
    1074,  # magic shortbow snapshot special
    5061,  # toxic blowpipe attack
    # player weapon projectile spotanim animations
    5460,  # GFX 665 trident casting effect
    5461,  # GFX 1042 trident impact
    5462,  # GFX 1040 trident projectile
    6622,  # GFX 1122 dragon dart projectile
    876,   # GFX 1043 blowpipe special attack
    # player balance set on a rope (the viewer's tightrope crossing)
    762,   # human_walk_logbalance
    763,   # human_walk_logbalance_ready
}


def parse_modern_framebase(base_id: int, data: bytes) -> FrameBaseDef:
    """Parse a single framebase from modern cache (index 1).

    Modern framebases are stored as individual entries. The format inside
    is the same as 317: u8 slot_count, u8[slot_count] types,
    u8[slot_count] map_lengths, then map entries.
    """
    fb = FrameBaseDef(base_id=base_id)
    fbuf = io.BytesIO(data)

    fb.slot_count = read_ubyte(fbuf)
    fb.types = [read_ubyte(fbuf) for _ in range(fb.slot_count)]

    map_lengths = [read_ubyte(fbuf) for _ in range(fb.slot_count)]
    fb.frame_maps = []
    for length in map_lengths:
        fb.frame_maps.append([read_ubyte(fbuf) for _ in range(length)])

    return fb


def load_modern_framebases(
    reader: ModernCacheReader, needed_base_ids: set[int],
) -> dict[int, FrameBaseDef]:
    """Load framebases from modern cache index 1.

    Each framebase is a separate group in index 1. Groups may contain
    multiple files — we use file 0 as the framebase data.
    """
    framebases: dict[int, FrameBaseDef] = {}

    for base_id in sorted(needed_base_ids):
        raw = reader.read_container(MODERN_FRAMEBASE_INDEX, base_id)
        if raw is None:
            print(f"  warning: framebase {base_id} not found in index {MODERN_FRAMEBASE_INDEX}")
            continue

        fb = parse_modern_framebase(base_id, raw)
        framebases[base_id] = fb

    return framebases


def load_modern_frame_archive(
    reader: ModernCacheReader,
    group_id: int,
    framebases: dict[int, FrameBaseDef],
) -> dict[int, FrameDef]:
    """Load a frame archive from modern cache index 0.

    In modern cache, frame archives are in index 0. Each group contains
    multiple files (one per frame). We use read_group to get all files,
    then parse each as a NormalFrame.
    """
    try:
        files = reader.read_group(MODERN_FRAME_INDEX, group_id)
    except (KeyError, FileNotFoundError):
        return {}

    frames: dict[int, FrameDef] = {}
    for file_id, file_data in files.items():
        if len(file_data) < 3:
            continue
        frame = _parse_normal_frame(group_id, file_id, file_data, framebases)
        if frame is not None:
            frames[file_id] = frame

    return frames


def load_sequences_from_modern_cache(
    store: RcCacheStore,
) -> dict[int, SequenceDef]:
    seq_files = read_config_group(store, CONFIG_SEQUENCE)
    return {
        seq_id: decode_sequence_definition(seq_id, entry_data)
        for seq_id, entry_data in seq_files.items()
    }


def export_animations_from_modern_cache(
    cache_path: Path,
    output_path: Path,
    needed_seq_ids: set[int],
) -> AnimationWriteStats:
    modern_store = RcCacheStore(cache_path)
    print(f"reading modern cache from {cache_path}")
    print("loading sequences...")
    sequences = load_sequences_from_modern_cache(modern_store)
    print(f"  loaded {len(sequences)} sequences")

    available = set(needed_seq_ids) & set(sequences.keys())
    missing = set(needed_seq_ids) - set(sequences.keys())
    if missing:
        print(f"  warning: {len(missing)} animations not found in cache: {sorted(missing)}")
    print(f"  {len(available)} needed animations available")

    needed_frame_ids = {
        fid
        for seq_id in available
        for fid in sequences[seq_id].primary_frame_ids
        if fid != -1
    }
    needed_groups = {fid >> 16 for fid in needed_frame_ids}
    print(f"loading {len(needed_groups)} frame archives from cache...")

    framebases, all_frames, missing_groups, missing_bases = load_required_frames(
        modern_store,
        needed_frame_ids,
    )
    loaded = len(all_frames)
    errors = len(missing_groups) + len(missing_bases)
    if missing_groups:
        print(
            f"  warning: {len(missing_groups)} frame archive groups missing "
            f"from index {MODERN_FRAME_INDEX}"
        )
    if missing_bases:
        print(
            f"  warning: {len(missing_bases)} framebases missing "
            f"from index {MODERN_FRAMEBASE_INDEX}"
        )
    print(f"  loaded {len(framebases)} framebases")
    print(
        f"  loaded {loaded} frame archives "
        f"({sum(len(v) for v in all_frames.values())} total frames), {errors} errors"
    )

    skeletal = load_skeletal_export(modern_store, sequences, available)
    print(f"  loaded {len(skeletal.clips)} skeletal clips on {len(skeletal.rigs)} rigs")

    return write_animations_binary(output_path, framebases, all_frames, sequences, available,
                                   skeletal=skeletal)


def read_spotanim_sequence_ids(path: Path) -> set[int]:
    data = path.read_bytes()
    if len(data) < 12:
        raise ValueError(f"spotanim file too small: {path}")
    magic, _version, count = struct.unpack_from("<III", data, 0)
    if magic != SPOTANIM_BIN_MAGIC:
        raise ValueError(f"bad spotanim magic in {path}")
    pos = 12
    row_size = struct.calcsize("<IiiIIIii")
    out: set[int] = set()
    for _ in range(count):
        if pos + row_size > len(data):
            raise ValueError(f"truncated spotanim row in {path}")
        _gfx_id, _model_id, anim_id, _sx, _sz, _rot, _bright, _shadow = (
            struct.unpack_from("<IiiIIIii", data, pos)
        )
        pos += row_size
        if anim_id >= 0:
            out.add(anim_id)
    return out


def iter_object_anim_paths(paths: list[Path]):
    for path in paths:
        if path.is_dir():
            yield from sorted(path.rglob("*.oanim"))
        else:
            yield path


def read_object_anim_sequence_ids(paths: list[Path]) -> set[int]:
    out: set[int] = set()
    row_size = struct.calcsize("<IIiiiBBBBffff")
    for path in iter_object_anim_paths(paths):
        if not path.exists():
            continue
        data = path.read_bytes()
        if len(data) < 12:
            raise ValueError(f"object anim file too small: {path}")
        magic, _version, count = struct.unpack_from("<III", data, 0)
        if magic != OBJECT_ANIM_BIN_MAGIC:
            raise ValueError(f"bad object anim magic in {path}")
        pos = 12
        for _ in range(count):
            if pos + row_size > len(data):
                raise ValueError(f"truncated object anim row in {path}")
            _model_id, _obj_id, anim_id, *_rest = struct.unpack_from(
                "<IIiiiBBBBffff", data, pos)
            pos += row_size
            if anim_id >= 0:
                out.add(anim_id)
    return out


def read_item_render_sequence_ids(path: Path) -> set[int]:
    out: set[int] = set()
    if not path.exists():
        return out
    data = path.read_bytes()
    if len(data) < 16:
        raise ValueError(f"item render map too small: {path}")
    magic, version, count, body_count = struct.unpack_from("<IIII", data, 0)
    if magic != ITEM_RENDER_BIN_MAGIC or version < ITEM_RENDER_V2:
        raise ValueError(f"bad item render map header in {path}")
    pos = 16 + body_count * 4
    row_size = struct.calcsize("<IIIIIIIIIIIII")
    for _ in range(count):
        if pos + row_size > len(data):
            raise ValueError(f"truncated item render row in {path}")
        fields = struct.unpack_from("<IIIIIIIIIIIII", data, pos)
        pos += row_size
        for anim_id in fields[10:13]:
            if anim_id != MISSING_U32 and 0 < anim_id <= 0xFFFF:
                out.add(int(anim_id))
    return out


def read_combat_visual_sequence_ids(path: Path) -> set[int]:
    out: set[int] = set()
    if not path.exists():
        return out
    for raw in path.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("kind|"):
            continue
        parts = line.split("|")
        for idx in (3, 8, 30):
            if idx >= len(parts):
                continue
            value = parts[idx].strip()
            if not value or value == "-":
                continue
            try:
                anim_id = int(value)
            except ValueError:
                continue
            if 0 < anim_id <= 0xFFFF:
                out.add(anim_id)
    return out


def read_block_sequence_ids(path: Path) -> set[int]:
    out = {424}  # unarmed block, the default
    for raw in path.read_text().splitlines():
        parts = raw.split("|")
        if len(parts) >= 3 and parts[0].isdigit():
            out.add(int(parts[2]))
    return out


def read_npc_attack_sequence_ids(path: Path) -> set[int]:
    out: set[int] = set()
    if not path.exists():
        return out
    previous = -1
    saw_header = False
    for raw in path.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line == "stand_anim|attack_anim|note":
            saw_header = True
            continue
        parts = line.split("|")
        if len(parts) != 3:
            raise ValueError(f"malformed NPC attack animation row in {path}")
        stand_anim = int(parts[0])
        attack_anim = int(parts[1])
        if stand_anim <= previous or attack_anim <= 0 or attack_anim > 0xFFFF:
            raise ValueError(f"invalid NPC attack animation row in {path}")
        previous = stand_anim
        out.add(attack_anim)
    if not saw_header or not out:
        raise ValueError(f"empty NPC attack animation table: {path}")
    return out


def read_npc_def_sequence_ids(path: Path) -> set[int]:
    out: set[int] = set()
    if not path.exists():
        return out
    data = path.read_bytes()
    if len(data) < 12:
        raise ValueError(f"npc def file too small: {path}")
    magic, version, count = struct.unpack_from("<III", data, 0)
    if magic != 0x4E444546:
        raise ValueError(f"bad npc def magic in {path}")
    pos = 12
    for _ in range(count):
        if pos + 4 + 1 + 2 + 2 + 12 + 20 + 1 > len(data):
            raise ValueError(f"truncated npc def row in {path}")
        pos += 4  # npc id
        pos += 1  # size
        pos += 2  # combat level
        pos += 2  # hp
        pos += 12  # stats[6]
        anims = struct.unpack_from("<5i", data, pos)
        pos += 20
        for anim_id in anims:
            if anim_id >= 0:
                out.add(int(anim_id))
        name_len = data[pos]
        pos += 1 + name_len
        if pos > len(data):
            raise ValueError(f"truncated npc def name in {path}")
        if version >= 2:
            pos += 10
        if version >= 3:
            if pos >= len(data):
                raise ValueError(f"truncated npc def model count in {path}")
            model_count = data[pos]
            pos += 1 + 4 * model_count
        if version >= 4:
            for _option in range(5):
                if pos >= len(data):
                    raise ValueError(f"truncated npc def option in {path}")
                option_len = data[pos]
                pos += 1 + option_len
        if version >= 5:
            if pos + 21 > len(data):
                raise ValueError(f"truncated npc def v5 policy in {path}")
            transform_count = struct.unpack_from("<H", data, pos + 19)[0]
            pos += 21 + transform_count * 4
        if pos > len(data):
            raise ValueError(f"truncated npc def row in {path}")
    return out


def main() -> None:
    """Export animation data from OSRS cache."""
    parser = argparse.ArgumentParser(description="export OSRS animations from cache")
    cache_group = parser.add_mutually_exclusive_group(required=True)
    cache_group.add_argument("--cache", type=Path, help="path to 317 tarnish cache directory")
    cache_group.add_argument("--modern-cache", type=Path, help="path to modern OpenRS2 cache directory")
    parser.add_argument("--output", required=True, help="output .anims file path")
    parser.add_argument("--spotanims", type=Path,
                        help="include sequence ids referenced by a SPOT binary")
    parser.add_argument("--object-anims", type=Path, nargs="*",
                        help="include sequence ids referenced by OANM binaries or directories")
    parser.add_argument("--item-render-map", type=Path,
                        help="include BAS sequence ids referenced by item_render.map")
    parser.add_argument("--combat-visuals", type=Path,
                        help="include attack/projectile sequence ids from combat_visuals.tsv")
    parser.add_argument("--block-anims", type=Path,
                        help="include player block sequence ids from block_anims.tsv")
    parser.add_argument("--npc-attack-anims", type=Path,
                        help="include attack sequence ids from npc_attack_anims.tsv")
    parser.add_argument("--npc-defs", type=Path,
                        help="include stand/walk/run/attack/death sequence ids from npc_defs.bin")
    args = parser.parse_args()

    output_path = Path(args.output)
    use_modern = args.modern_cache is not None
    cache_path = args.modern_cache if use_modern else args.cache

    if use_modern:
        needed = set(NEEDED_ANIMATIONS)
        if args.spotanims:
            spotanim_ids = read_spotanim_sequence_ids(args.spotanims)
            needed |= spotanim_ids
            print(f"including {len(spotanim_ids)} spotanim sequence IDs")
        if args.object_anims:
            object_anim_ids = read_object_anim_sequence_ids(args.object_anims)
            needed |= object_anim_ids
            print(f"including {len(object_anim_ids)} object animation sequence IDs")
        if args.item_render_map:
            item_render_ids = read_item_render_sequence_ids(args.item_render_map)
            needed |= item_render_ids
            print(f"including {len(item_render_ids)} item render BAS sequence IDs")
        if args.combat_visuals:
            combat_visual_ids = read_combat_visual_sequence_ids(args.combat_visuals)
            needed |= combat_visual_ids
            print(f"including {len(combat_visual_ids)} combat visual sequence IDs")
        if args.block_anims:
            block_ids = read_block_sequence_ids(args.block_anims)
            needed |= block_ids
            print(f"including {len(block_ids)} player block sequence IDs")
        if args.npc_attack_anims:
            npc_attack_ids = read_npc_attack_sequence_ids(args.npc_attack_anims)
            needed |= npc_attack_ids
            print(f"including {len(npc_attack_ids)} NPC attack sequence IDs")
        if args.npc_defs:
            npc_def_ids = read_npc_def_sequence_ids(args.npc_defs)
            needed |= npc_def_ids
            print(f"including {len(npc_def_ids)} NPC definition sequence IDs")
        export_animations_from_modern_cache(
            cache_path,
            output_path,
            needed,
        )
        return
    else:
        cache = CacheReader(cache_path)

    # 1. load sequences
    print("loading sequences...")
    raw = cache.get(CONFIG_INDEX, CONFIG_ARCHIVE)
    if raw is None:
        sys.exit("could not read config archive")

    archive = decode_archive(raw)
    seq_hash = hash_archive_name("seq.dat") & 0xFFFFFFFF
    seq_data = archive.get(seq_hash) or archive.get(hash_archive_name("seq.dat"))
    if seq_data is None:
        sys.exit("seq.dat not found in config archive")

    sequences = parse_sequences(seq_data)
    print(f"  loaded {len(sequences)} sequences")

    # filter to needed animations
    available = NEEDED_ANIMATIONS & set(sequences.keys())
    missing = NEEDED_ANIMATIONS - set(sequences.keys())
    if missing:
        print(f"  warning: {len(missing)} animations not found in cache: {sorted(missing)}")
    print(f"  {len(available)} needed animations available")

    # 2. collect needed frame group IDs from sequences
    needed_groups: set[int] = set()
    for seq_id in available:
        seq = sequences[seq_id]
        for fid in seq.primary_frame_ids:
            if fid != -1:
                needed_groups.add(fid >> 16)

    print(f"loading {len(needed_groups)} frame archives from cache...")

    # 3. 317 path: load framebases from config archive first
    print("loading framebases...")
    raw = cache.get(CONFIG_INDEX, CONFIG_ARCHIVE)
    if raw is None:
        sys.exit("could not read config archive")

    archive = decode_archive(raw)
    fb_hash = hash_archive_name("framebases.dat") & 0xFFFFFFFF
    fb_data = archive.get(fb_hash) or archive.get(hash_archive_name("framebases.dat"))
    if fb_data is None:
        sys.exit("framebases.dat not found in config archive")

    framebases = parse_framebases(fb_data)
    print(f"  loaded {len(framebases)} framebases")

    # 4. load frame archives
    all_frames = {}
    loaded = 0
    errors = 0
    for group_id in sorted(needed_groups):
        raw = cache.get(FRAME_CACHE_INDEX, group_id)
        if raw is None:
            print(f"  warning: frame archive group {group_id} not found in cache index {FRAME_CACHE_INDEX}")
            errors += 1
            continue

        # frame archives are gzip-compressed in the cache
        if raw[:2] == b"\x1f\x8b":
            raw = gzip.decompress(raw)

        frames = parse_frame_archive(group_id, raw, framebases)
        if frames:
            all_frames[group_id] = frames
            loaded += 1

    print(f"  loaded {loaded} frame archives ({sum(len(v) for v in all_frames.values())} total frames), {errors} errors")

    # 5. write output
    write_animations_binary(output_path, framebases, all_frames, sequences, available)


if __name__ == "__main__":
    main()
