"""Tests for the 2026-12-22 code review findings in mcp/.

    python3 -m pytest mcp/test_review_mcp.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import pytest

from bomfile import _quantity, read_bom_file


# --- quantities (ABT #3929) ---------------------------------------------------------------------

@pytest.mark.parametrize("cell, count", [
    ("", None), ("7", 7), ("1000", 1000), ("0", 0),
    ("1,000", 1000), ("10,000", 10000), ("1,000,000", 1000000), ("1,234", 1234),
    ("1.000.000", 1000000), ("1 000", 1000), ("1\u00a0000", 1000), ("1'000", 1000),
    ("1,000.00", 1000), ("1,000.000", 1000), ("1.000,00", 1000), ("1.000,000", 1000),
    ("5.0", 5), ("5,0", 5), ("5,00", 5), ("1000.0", 1000),
])
def test_a_quantity_is_read_as_written(cell, count):
    assert _quantity(cell, 2) == count


@pytest.mark.parametrize("cell", [
    "1.000", "10.000", "1,5", "1.5", "0,500", "1,00,000", "1,0000.5", "-3", "1_000", "inf", "nan",
    "1e999999999", "9" * 30, "many",
])
def test_an_ambiguous_or_fractional_quantity_is_refused(cell):
    with pytest.raises(ValueError):
        _quantity(cell, 2)


def test_a_thousands_separator_is_said_in_the_notes(tmp_path):
    path = tmp_path / "list.csv"
    path.write_text('MPN,Qty\nRC0402FR-1310KL,"1,000"\nRC0402FR-132K2L,5\n', encoding="utf-8")
    doc = read_bom_file(path, "list.csv")
    assert [r["quantity"] for r in doc["rows"]] == [1000, 5]
    assert any("'1,000' as 1000" in n for n in doc["notes"])
