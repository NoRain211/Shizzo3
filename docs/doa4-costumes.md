# DOA4 costumes in DOA3

`tools/import_costumes.py --doa4` installs Dead or Alive 4 (Xbox 360) costumes
in DOA3. It needs two discs of the player's own and numpy:

```
python tools/import_costumes.py --doa4 "<DOA4 ISO or folder>" --doa2u "<DOA2U ISO or folder>"
```

A costume is converted twice: `tools/doa4_costume.py` fits it to a DOA2U
skeleton and writes a decrypted DOA2U `.xpr`/`.cat` pair, then
`tools/doa2u_costume.py` turns that into a DOA3 one
([DOA2U costumes](doa2u-costumes.md)). Nothing from any game disc is stored in
this repository.

- Each disc is an ISO or the folder it was extracted to. Loose `.tpr`/`.cat`
  files are not read.
- DOA2U's `DOA2/datahdd2.afs` gives the rig: the `<host>00.cat` template, the
  joint offsets and the shadow volumes.
- 83 costumes of 17 DOA3 fighters convert. Hayate, Christie and Brad Wong are
  not in DOA2U, so they use the rig nearest their own skeleton: Ein's (`ein`),
  Hitomi's (`kor`) and Jann Lee's (`jan`). Tengu, Alpha-152, Eliot, Kokoro, La
  Mariposa, the Spartan and the cutscene extras have no DOA3 fighter and are
  left out.
- The importer first plans from the file names. Four workers then each read,
  convert and hand back one costume at a time; one takes about 300 MB. A costume
  that cannot be read or converted is listed with the reason, and the others
  install.
- `--remove --only kas00` removes both games' `kas00`; `doa4:kas00` or
  `doa2u:kas00` removes one.

All 83 were run in a fight on USA 3.0 and Japan 3.1, and looked at standing on
USA 3.0.

## Source formats (Xbox 360 DOA4)

Costumes live as `<stem>.tpr` and `<stem>.cat` pairs inside three AFS archives
(`chrone.afs`, `chrtwo.afs`, `chrthree.afs`), read through
`tools/disc_source.py`:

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
3. **Adapt skeleton** (`tools/doa4_rig.py`): measure the DOA2U host's 14 joint
   offsets from its own costumes, stretch DOA4 limbs to match within 0.1 mm, and
   shift head/eye origins to the host's measured eye pivots.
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

- `tools/doa4_costume.py`: reads one costume from the disc
  (`load_costume`), loads the stock rig, builds the DOA2U meshes, materials,
  joints, XPR and CAT, and checks the result.
- `tools/doa4_x360.py`: Xbox 360 `XPR2`, DOA4 `CAT`, material-override, and Xenos texture readers.
- `tools/doa4_rig.py`: stock DOA2U joint offset measurement and DOA4 skeleton/eye adaptation.
- `tools/doa4_physics.py`: DOA4 Section-B physics conversion, and DOA2U's limits for it.
- `tools/doa4_morphs.py`: face, chest and hand shapes, matched to DOA2U's and trimmed to fit.
- `tools/doa2u_format.py`: DOA2U disc files, decryption and the XPR, list and joint readers.
- `tools/disc_source.py`: XDVDFS ISO and disc folder readers.
- `tools/test_doa4_costume.py`, `tools/test_import_costumes.py`: synthetic-data unit tests.
