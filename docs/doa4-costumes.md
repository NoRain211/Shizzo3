# DOA4 costumes in DOA3 (reader and DOA2U-format front end)

`tools/doa4_costume.py` is the front half of the Dead or Alive 4 to Dead or Alive 3
costume pipeline. It reads Xbox 360 DOA4 costumes straight from the player's own
DOA4 disc (ISO, extracted disc folder, or loose `.tpr`/`.cat` folder), fits each
playable costume to its host DOA2U rig from the player's own DOA2U disc, and
yields decrypted DOA2U-format `.xpr`/`.cat` pairs at full texture resolution.
Those pairs feed directly into DOA3's DOA2U costume converter (`tools/doa2u_costume.py`).

Nothing from any game disc is stored in this repository.

## Public interface

```python
from pathlib import Path
from doa4_costume import Doa4Costume, iter_doa4_costumes

for costume in iter_doa4_costumes(source=Path("doa4.iso"), stock=Path("doa2u-disc"), only={"kas06"}):
    # costume.name:    "kas06"
    # costume.fighter: "kas"   (DOA4 three-letter prefix)
    # costume.host:    "kas"   (DOA2U fighter whose rig it was fitted to)
    # costume.xpr:     bytes   (decrypted DOA2U XPR0, full-resolution textures)
    # costume.cat:     bytes   (decrypted DOA2U CAT 0x20)
    # costume.notes:   list[str]
    ...
```

- `source` is a DOA4 Xbox 360 ISO, an extracted DOA4 disc folder containing
  `chrone.afs`, `chrtwo.afs`, and `chrthree.afs`, or a flat folder of
  `.tpr`/`.cat` files.
- `stock` is a DOA2U disc folder (or ISO) providing `DOA2/datahdd2.afs`, which
  supplies the stock `<host>00.cat` / `<host>00.xpr` templates, joint offsets,
  tag-5 shadow prisms, and Tengu's tag-0x10 wind effect pack.
- `only` optionally restricts conversion to a set of costume stems (case-insensitive).

## Source formats (Xbox 360 DOA4)

Costumes live as `<stem>.tpr` and `<stem>.cat` pairs inside three AFS archives
(`chrone.afs`, `chrtwo.afs`, `chrthree.afs`), read through `tools/disc_source.py`
and `tools/doa4_format.py` (`AfsReader`):

- **`.tpr` (big-endian `XPR2`, read by `tools/doa4_x360.py`)**: resource directory
  holding `USER` chunks (`MdlGeo`, `MdlInfo`, `Hie`), `VBUF`/`IBUF` geometry
  buffers (with half-float bone weights and `0xFFFF` primitive-restart strips),
  and Xenos-tiled `TX2D` textures (DXT1, DXT5, and ARGB8888).
- **`.cat` (big-endian `CAT\0`, read by `tools/doa4_x360.py` and `tools/doa4_physics.py`)**:
  - **Section A**: draw bytecode (`0x90` rigid draws for high/low/shadow lists,
    `0x91` joint meshes), big-endian `apa` pose tables, and tag-3 (`0x00030003`)
    per-costume material overrides (such as Helena's bow tint).
  - **Section B**: soft-body physics entries — kind-1 hanging chains, kind-2
    cloth grids (including yaw/tube limits), kind-3 rigid accessories, and
    `0xFA` high-to-low vertex copies.
  - **Section C**: `MPV`/`MPP` morph targets for right/left hands, eyes, mouth,
    and chest.
  - **Section D (`MULTI_CLOTH`)**: inspected only to keep referenced meshes and
    morph vertices intact; no DOA2U `.mcl` sidecar is emitted here.
- **Separate heads**: bodies whose high-detail draw list omits bone 1 (head)
  combine with `<prefix>aa.tpr` / `<prefix>aa.cat`. Helena's five head CATs
  (`helAA`..`helAE`) share `helAA.tpr` and supply per-costume bow overrides.

## Conversion flow

1. **Decode and merge** (`Costume` in `tools/doa4_costume.py`): unpack body and
   optional head meshes into bone-local space, untile textures into Xbox/DOA2U
   order (linear BC blocks, Morton-ordered ARGB8888), and sort Ayane's `ayaaa`
   blended fringe cards after rear hair so depth writes do not cut a crown gap.
2. **Prune unreferenced objects** (`prune_unused_objects`): drop objects not
   referenced by any draw list, joint, physics entry, morph target, or cloth
   write so high-object costumes (such as `tin03`) stay within the 128-object
   fighter slot table.
3. **Adapt skeleton** (`tools/doa4_rig.py`): measure the target DOA2U host's
   14 joint offsets from `DOA2/datahdd2.afs`, stretch DOA4 limbs to match within
   0.1 mm, and shift head/eye origins to the host's measured eye pivots. Hayate
   (`hyt`) targets Ein (`ein`). DOA2U has no Christie or Brad Wong, so `cri` is
   fitted to Hitomi's rig (`kor`) and `bra` to Jann Lee's (`jan`).
4. **Replace shadow meshes** (`replace_shadow_prisms`): swap DOA4's 3D shadow
   meshes in tag 5 for the host's 15 stock DOA2U shadow prisms.
5. **Convert materials, joints, morphs, and physics**:
   - Materials normalize ambient to 1.0, apply DOA2U female skin shading
     (`0xFF191926`) on female hosts, preserve Jann Lee's hair tag (`0xFF00004C`)
     and back-to-back sheet culling, and apply Helena's bow overrides.
   - Leg joints (bones 6, 12, 7, 13) emit continuous `D3DFVF_XYZB1` vertex
     weights (`nw = 1`, 36-byte vertices) and tag-1 `op = 2` blend draws instead
     of quantized section-D rings.
   - Shoulder joints (bones 8, 14) derive section-D spline pivots from open
     weight-0/16 mesh boundary centroids.
   - `MPV`/`MPP` morphs pack into DOA2U `APV` sets matched by `apa` codes with a
     geometric check that rejects repurposed DOA4 splayed hand poses, trimming
     only if needed to fit the `0xC0000` CAT budget.
   - Section-B chains, grids, colliders, yaw limits, and `0xFA` copies adapt
     through the skeleton shift and fit DOA2U's `0xC800` physics work pool.
6. **Emit and verify**: pack decrypted DOA2U `XPR0` (keeping full-resolution
   textures without downscaling) and `CAT 0x20`, then verify container bounds,
   vertex/texture/triangle readback, physics caps, APV rest poses, and joint
   ring coverage.

## Module layout

- `tools/doa4_costume.py`: `Doa4Costume`, `iter_doa4_costumes`, mesh/material/joint/morph/XPR/CAT builder and verifier.
- `tools/doa4_x360.py`: Xbox 360 `XPR2`, DOA4 `CAT`, material-override, and Xenos texture readers.
- `tools/doa4_rig.py`: stock DOA2U joint offset measurement and DOA4 skeleton/eye adaptation.
- `tools/doa4_physics.py`: DOA4 Section-B physics conversion.
- `tools/doa4_format.py`: AFS streaming reader, DOA2U MT19937 decryption, XPR0/APV/APA/physics helpers.
- `tools/disc_source.py` (existing): XDVDFS ISO and folder reader.
- `tools/test_doa4_costume.py`: synthetic-data unit tests.
