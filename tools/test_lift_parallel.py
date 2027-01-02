# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/lift_parallel.py."""
import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

import lift_parallel

try:
    lift_parallel._ensure_lifter_path()
    from tools.recomp.translator import FunctionTranslator
    _HAS_LIFTER = True
except ImportError:
    FunctionTranslator = None
    _HAS_LIFTER = False


class LiftParallelManualTests(unittest.TestCase):
    def test_load_manual_functions_accepts_list_objects_and_pinned_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            bare = root / "bare.json"
            bare.write_text(json.dumps(["0x001B1130", 0x001B0E00]), encoding="utf-8")
            addrs, pinned = lift_parallel.load_manual_functions(bare)
            self.assertEqual(addrs, {0x001B1130, 0x001B0E00})
            self.assertEqual(pinned, {})

            objs = root / "objs.json"
            objs.write_text(
                json.dumps([{"start": "0x0016A650"}, {"address": "0x00164F50"}]),
                encoding="utf-8",
            )
            addrs, pinned = lift_parallel.load_manual_functions(objs)
            self.assertEqual(addrs, {0x0016A650, 0x00164F50})
            self.assertEqual(pinned, {})

            mapping = root / "map.json"
            mapping.write_text(
                json.dumps({"0x000A1380": "boundary_check", "0x000A9AC0": ""}),
                encoding="utf-8",
            )
            addrs, pinned = lift_parallel.load_manual_functions(mapping)
            self.assertEqual(addrs, {0x000A1380, 0x000A9AC0})
            self.assertEqual(pinned, {0x000A1380: "boundary_check"})

            self.assertEqual(lift_parallel.load_manual_functions(None), (set(), {}))

    def test_apply_manual_exclusions_handles_skip_wrap_and_referenced_names(self):
        func_db = {
            0x100: {"name": "pretty_skip"},
            0x200: {"name": "pretty_wrap"},
            0x300: {"name": "pretty_ref"},
            0x400: {"name": "sub_00000400"},
        }
        funcs = [(0x100, func_db[0x100]), (0x300, func_db[0x300]), (0x400, func_db[0x400])]
        # skip=0x100,0x200  wrap=0x200  referenced=0x300,0x200,0x999
        scan_result = ({0x100, 0x200}, {0x200}, {0x300, 0x200, 0x999})
        new_funcs, manual, renamed = lift_parallel._apply_manual_exclusions(
            func_db, owned=set(), funcs=funcs, manual={0x200, 0x400}, scan_result=scan_result
        )
        self.assertEqual(manual, {0x100, 0x400})
        self.assertEqual(func_db[0x200]["name"], "sub_00000200_gen")
        self.assertEqual(func_db[0x200]["wrapper_name"], "sub_00000200")
        self.assertEqual(func_db[0x300]["name"], "sub_00000300")
        self.assertEqual(renamed, {0x200, 0x300})
        self.assertIn(0x200, [addr for addr, _ in new_funcs])

    def test_translate_slice_skips_manual_functions_and_forwards_set(self):
        translated_calls = []

        class FakeLifter:
            def __init__(self):
                self.manual_functions = set()
                self.referenced_calls = {}
                self.unimplemented = {}

        class FakeFT:
            def __init__(self):
                self.lifter = FakeLifter()
                self.owned_function_starts = set()
                self._recovered_cfg = {}
                self.coalesced_function_starts = set()
                self._flag_tag_functions = set()

            def translate_function(self, addr, info):
                translated_calls.append((addr, set(self.lifter.manual_functions)))
                self.lifter.referenced_calls[0x30000] = "sub_00030000"
                self.lifter.unimplemented.setdefault("nop", []).append(addr)
                return f"void {info['name']}(void) {{}}"

        old_ft = lift_parallel._WORKER_FT
        old_funcs = lift_parallel._WORKER_FUNCS
        try:
            lift_parallel._WORKER_FT = FakeFT()
            lift_parallel._WORKER_FUNCS = {
                0x00020000: {"name": "sub_00020000"},
                0x00020100: {"name": "sub_00020100"},
            }
            payload = (
                [0x00020000, 0x00020100],
                {},
                set(),
                {},
                set(),
                set(),
                frozenset(),
                None,
                None,
                None,
                frozenset({0x00020100}),
            )
            translated, refs, unimpl = lift_parallel._translate_slice(payload)
        finally:
            lift_parallel._WORKER_FT = old_ft
            lift_parallel._WORKER_FUNCS = old_funcs

        self.assertEqual(list(translated.keys()), [0x00020000])
        self.assertEqual(translated_calls, [(0x00020000, {0x00020100})])
        self.assertEqual(refs, {0x30000: "sub_00030000"})
        self.assertEqual(unimpl, {"nop": [0x00020000]})


BASE = 0x10000


def _translator(code, ends):
    func_db = {start: {"_addr": start, "end": end} for start, end in ends.items()}
    ft = FunctionTranslator(code, func_db, {}, {}, {}, seh_prolog=0, seh_epilog=0)
    ft._read_func_bytes = lambda start, end: code[start - BASE:end - BASE]
    return ft


class LiftParallelPassTests(unittest.TestCase):
    def setUp(self):
        self.addCleanup(setattr, lift_parallel, "_WORKER_FT", lift_parallel._WORKER_FT)
        self.addCleanup(setattr, lift_parallel, "_WORKER_FUNCS", lift_parallel._WORKER_FUNCS)

    def use_worker(self, ft):
        lift_parallel._WORKER_FT = ft
        lift_parallel._WORKER_FUNCS = ft.func_db

    def test_chunks_of_round_robins_and_clamps(self):
        self.assertEqual(lift_parallel._chunks_of([0, 1, 2, 3, 4], 3), [[0, 3], [1, 4], [2]])
        self.assertEqual(lift_parallel._chunks_of([0, 1], 8), [[0], [1]])
        self.assertEqual(lift_parallel._chunks_of([0, 1], 0), [[0, 1]])

    @unittest.skipUnless(_HAS_LIFTER, "pinned lifter and capstone not installed")
    def test_scan_marks_only_split_switches_for_ownership(self):
        jmp = "ff248500000200"  # jmp [eax*4 + 0x20000]
        code = bytes.fromhex("7410" + jmp + "7400" + jmp)
        ft = _translator(code, {BASE: BASE + 9, BASE + 9: BASE + 18})
        self.use_worker(ft)

        scan = lift_parallel._scan_slice([BASE, BASE + 9])

        self.assertTrue(scan[(BASE, BASE + 9)][3])
        self.assertFalse(scan[(BASE + 9, BASE + 18)][3])
        self.assertEqual([i.address for i in scan[(BASE, BASE + 9)][2]], [BASE + 2])

    def test_table_candidates_and_rejections(self):
        def jmp(table):
            return SimpleNamespace(operands=[SimpleNamespace(mem_disp=table)])

        func_db = {0x100: {"end": 0x110}, 0x200: {"end": 0x210},
                   0x300: {"end": 0x400}, 0x400: {"end": 0x410}}
        scan_map = {(0x100, 0x110): (0, 0, [jmp(0x120)]),
                    (0x200, 0x210): (0, 0, [jmp(0x900)]),  # table elsewhere
                    (0x300, 0x400): (0, 0, [jmp(0x3F0)])}  # no gap
        items = lift_parallel._table_candidates(func_db, scan_map, set())
        self.assertEqual(items, [(0x100, 0x110, 0x200)])
        self.assertEqual(lift_parallel._table_candidates(func_db, scan_map, {0x100}), [])

        def recover(end, tables):
            return lambda *args: ([SimpleNamespace(end_address=end)], tables, set())

        for end, tables, dropped in ((0x180, {0x120: []}, False),
                                     (0x180, {}, True), (0x110, {0x120: []}, True)):
            lift_parallel._WORKER_FT = SimpleNamespace(_recover_cfg=recover(end, tables))
            self.assertEqual(lift_parallel._table_slice(items),
                             {(0x100, 0x200)} if dropped else set())


if __name__ == "__main__":
    unittest.main()
