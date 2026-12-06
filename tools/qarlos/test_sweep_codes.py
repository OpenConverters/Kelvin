"""sweep.py names a sampled part's orderable codes (PEAS manufacturerInfo.orderableCodes,
2026-12-06), as printed, and refuses a malformed list.

    python3 -m pytest tools/qarlos/test_sweep_codes.py
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

import sweep

REC = {"semiconductor": {"mosfet": {"manufacturerInfo": {
    "name": "Texas Instruments", "reference": "CSD17578Q3A",
    "orderableCodes": [{"code": "CSD17578Q3AT", "packing": "tape-and-reel", "quantity": 250},
                       {"code": "CSD17578Q3A-R"}]}}}}


def test_order_codes_are_read_as_printed():
    mi = REC["semiconductor"]["mosfet"]["manufacturerInfo"]
    assert sweep.order_codes(mi) == ["CSD17578Q3AT", "CSD17578Q3A-R"]
    assert sweep.order_codes({"reference": "X"}) == []


@pytest.mark.parametrize("bad", ["CSD17578Q3AT", [], ["CSD17578Q3AT"], [{"packing": "tray"}],
                                 [{"code": 7}], [{"code": "  "}]])
def test_a_malformed_list_raises(bad):
    with pytest.raises(ValueError):
        sweep.order_codes({"reference": "X", "orderableCodes": bad})


def test_a_sample_names_its_codes(tmp_path):
    (tmp_path / "mosfets.ndjson").write_text(json.dumps(REC) + "\n")
    out = sweep.run({"file": "mosfets.ndjson", "all": [
        {"path": "semiconductor.mosfet.manufacturerInfo.orderableCodes.[].code",
         "op": "==", "value": "CSD17578Q3AT"}]}, data_dir=tmp_path)
    assert out["population"] == 1
    assert out["samples"] == ["Texas Instruments/CSD17578Q3A [CSD17578Q3AT, CSD17578Q3A-R]"]
