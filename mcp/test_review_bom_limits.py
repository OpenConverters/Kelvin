"""A BOM file cannot exhaust the machine that reads it (ABT #3930).

    python3 -m pytest mcp/test_review_bom_limits.py

The crafted files are read in a child process under an address-space limit, so a missing bound
fails here with a MemoryError or a timeout and cannot hurt the machine running the tests.
"""

import enum
import io
import random
import re
import resource
import subprocess
import sys
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import openpyxl
import pytest

import bomfile
from bomfile import LIMITS, BomLimit, BomTooLarge, expand_designators, read_bom_file

HERE = Path(__file__).resolve().parent
CHILD_BYTES = 2048 * 1024 * 1024
CHILD = """
import sys
sys.path.insert(0, sys.argv[1])
from pathlib import Path
from bomfile import BomTooLarge, read_bom_file
try:
    doc = read_bom_file(Path(sys.argv[2]), "bom")
    print("OK", len(doc["rows"]))
except BomTooLarge as error:
    print("LIMIT", error.limit.value)
except ValueError:
    print("REFUSED")
"""


def read_limited(path: Path, seconds: float = 60) -> str:
    """What reading `path` came to, in a child with a bounded address space."""
    def limit():
        resource.setrlimit(resource.RLIMIT_AS, (CHILD_BYTES, CHILD_BYTES))
    run = subprocess.run([sys.executable, "-c", CHILD, str(HERE), str(path)], preexec_fn=limit,
                         capture_output=True, text=True, timeout=seconds)
    assert run.returncode == 0, run.stderr[-600:]
    return run.stdout.strip()


def workbook(path: Path, sheet_xml: str | None = None, shared: str | None = None,
             fill=None) -> Path:
    """A real workbook, with the sheet's XML replaced, or `shared` strings put in, when given."""
    book = openpyxl.Workbook()
    book.active.append(["Designator", "MPN"])
    book.active.append(["R1", "RC0402FR-1310KL"])
    if fill:
        fill(book.active)
    plain = io.BytesIO()
    book.save(plain)
    with zipfile.ZipFile(plain) as src, zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as dst:
        for item in src.infolist():
            data = src.read(item)
            if item.filename == "xl/worksheets/sheet1.xml" and sheet_xml is not None:
                data = sheet_xml.encode()
            if item.filename == "xl/sharedStrings.xml":
                continue
            if item.filename == "[Content_Types].xml" and shared is not None:
                data = re.sub(rb'<Override PartName="/xl/sharedStrings.xml"[^>]*/>', b"", data)
                data = data.replace(b"</Types>", (
                    '<Override PartName="/xl/sharedStrings.xml" ContentType="application/vnd.'
                    'openxmlformats-officedocument.spreadsheetml.sharedStrings+xml"/></Types>'
                ).encode())
            dst.writestr(item.filename, data)
        if shared is not None:
            dst.writestr("xl/sharedStrings.xml", shared)
    return path


NS = 'xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"'


def sheet(rows: str, after: str = "") -> str:
    return (f'<worksheet {NS}><sheetData>'
            f'<row r="1"><c r="A1" t="inlineStr"><is><t>Designator</t></is></c>'
            f'<c r="B1" t="inlineStr"><is><t>MPN</t></is></c></row>{rows}</sheetData>{after}'
            f'</worksheet>')


R1 = ('<row r="2"><c r="A2" t="inlineStr"><is><t>R1</t></is></c>'
      '<c r="B2" t="inlineStr"><is><t>X1</t></is></c></row>')


# --- workbooks ----------------------------------------------------------------------------------

@pytest.mark.parametrize("cell", ["CV100000", "XFD1048576"])
def test_one_stray_cell_far_away_is_refused(tmp_path, cell):
    def fill(ws):
        ws[cell] = "x"
    path = workbook(tmp_path / "b.xlsx", fill=fill)
    assert path.stat().st_size < 10_000
    assert read_limited(path) == "LIMIT ROWS"


def test_a_stray_cell_in_the_last_column_does_not_fill_the_sheet(tmp_path):
    def fill(ws):
        ws["XFD2"] = "x"
    assert read_limited(workbook(tmp_path / "b.xlsx", fill=fill)) == "OK 1"


def test_a_merged_range_over_the_whole_sheet_creates_no_cells(tmp_path):
    path = workbook(tmp_path / "b.xlsx", sheet(
        R1, '<mergeCells count="1"><mergeCell ref="C3:XFD1048576"/></mergeCells>'))
    assert read_limited(path) == "OK 1"


def test_many_wide_rows_are_refused(tmp_path):
    rows = "".join(f'<row r="{n}"><c r="XFD{n}"><v>1</v></c></row>' for n in range(3, 5000))
    assert read_limited(workbook(tmp_path / "b.xlsx", sheet(R1 + rows))) == "LIMIT CELLS"


def test_a_row_number_past_the_last_spreadsheet_row_is_refused(tmp_path):
    path = workbook(tmp_path / "b.xlsx", sheet(R1 + '<row r="99999999999"><c><v>1</v></c></row>'))
    assert read_limited(path) == "LIMIT ROWS"


def test_formatted_empty_rows_to_the_end_of_the_sheet_are_read(tmp_path):
    # What Excel writes when whole columns are formatted.
    rows = "".join(f'<row r="{n}" s="1"/>' for n in range(3, 1_048_577))
    assert read_limited(workbook(tmp_path / "b.xlsx", sheet(R1 + rows))) == "OK 1"


def test_a_decompression_bomb_is_refused(tmp_path):
    path = workbook(tmp_path / "b.xlsx", sheet(R1) + " " * (80 * 1024 * 1024))
    assert path.stat().st_size < 200_000
    assert read_limited(path) == "LIMIT EXPANDED_BYTES"


def test_a_row_of_millions_of_empty_tags_is_refused(tmp_path):
    path = workbook(tmp_path / "b.xlsx", sheet(R1 + '<row r="3">' + "<c/>" * 3_100_000 + "</row>"))
    assert read_limited(path) == "LIMIT XML_TAGS"


def test_the_most_tags_allowed_in_one_row_fit_in_memory(tmp_path):
    path = workbook(tmp_path / "b.xlsx", sheet(R1 + '<row r="3">' + "<c/>" * 2_900_000 + "</row>"))
    assert read_limited(path).startswith(("OK", "LIMIT"))


def test_one_long_shared_string_used_by_many_cells_is_refused(tmp_path):
    # Leading blank: stripping it makes a new copy per cell.
    shared = f'<sst {NS}><si><t xml:space="preserve"> {"a" * 30_000}</t></si></sst>'
    rows = "".join(f'<row r="{n}">' + '<c t="s"><v>0</v></c>' * 50 + "</row>"
                   for n in range(3, 2000))
    path = workbook(tmp_path / "b.xlsx", sheet(R1 + rows), shared)
    assert read_limited(path) == "LIMIT TEXT_CHARS"


def test_a_document_type_in_a_workbook_is_refused(tmp_path):
    xml = '<!DOCTYPE x [<!ENTITY a "aaaaaaaaaa">]>' + sheet(R1)
    assert read_limited(workbook(tmp_path / "b.xlsx", xml)) == "REFUSED"


def test_a_damaged_workbook_is_refused_not_crashed(tmp_path):
    assert read_limited(workbook(tmp_path / "a.xlsx", sheet(R1)[:-30])) == "REFUSED"
    cut = tmp_path / "b.xlsx"
    cut.write_bytes(workbook(tmp_path / "c.xlsx").read_bytes()[:-200])
    assert read_limited(cut) == "REFUSED"


def test_a_wrong_declared_dimension_truncates_nothing(tmp_path):
    xml = sheet(R1).replace("<sheetData>", '<dimension ref="A1:A1"/><sheetData>')
    doc = read_bom_file(workbook(tmp_path / "b.xlsx", xml), "b.xlsx")
    assert [(r["ref"], r["partNumber"]) for r in doc["rows"]] == [("R1", "X1")]


# --- text files ---------------------------------------------------------------------------------

@pytest.mark.parametrize("body, want", [
    ("Designator,MPN\nD1-D2000,X\n", "OK 2000"),
    ("Designator,MPN\nD1-D2001,X\n", "LIMIT RANGE_REFS"),
    ("Designator,MPN\nD1-D999999999999,X\n", "LIMIT RANGE_REFS"),
    ("Designator,MPN\n" + "".join(f"{p}1-{p}2000,X{p}\n" for p in "ABCDEFGHIJ"), "OK 20000"),
    ("Designator,MPN\n" + "".join(f"{p}1-{p}2000,X{p}\n" for p in "ABCDEFGHIJK"),
     "LIMIT TOTAL_REFS"),
    ("Designator,MPN\n" + "".join(f'"{" ".join(["C1"] * 100)}",X\n' for _ in range(201)),
     "LIMIT TOTAL_REFS"),
    ("Designator,MPN\n" + "D" * 30_000 + "1-2000,X\n", "LIMIT DESIGNATOR_CHARS"),
    ("Designator,MPN\nR1," + "a" * 32_767 + "\n", "OK 1"),
    ("Designator,MPN\nR1," + "a" * 32_768 + "\n", "LIMIT CELL_CHARS"),
    ("Designator,MPN\nR1," + "a" * 200_000 + "\n", "LIMIT CELL_CHARS"),
    ("Designator,MPN\nR1-R2000," + "a" * 30_000 + "\n", "LIMIT TEXT_CHARS"),
    ("Designator,MPN\nR1,X\n" + "," * 1_000_001 + "\n", "LIMIT CELLS"),
    ("Designator,MPN\nR1,X\n" + "\n" * 1_000_000, "OK 1"),
    ("Designator,MPN\nR1,X\n" + "\n" * 30_000 + "R2,X\n", "LIMIT ROWS"),
    ("Designator,MPN\n" + "".join(f"R{n},X\n" for n in range(20_000)), "LIMIT ROWS"),
    ("MPN,Description," + ",".join(f"c{n}" for n in range(600)) + "\nX,Y\n", "LIMIT COLUMNS"),
    ("Designator,MPN\nR1,X\n" + "a" * (10 * 1024 * 1024) + "\n", "LIMIT FILE_BYTES"),
    ("Designator,MPN\nR1,X\rR2,Y\n", "REFUSED"),
], ids=range(18))
def test_text_files_are_bounded(tmp_path, body, want):
    path = tmp_path / "b.csv"
    path.write_text(body, encoding="utf-8", newline="")
    assert read_limited(path) == want


def test_a_file_that_reads_as_one_huge_cell_under_another_separator_is_read(tmp_path):
    # No comma or tab: under those, the quoted cell is one of 40,000 characters.
    path = tmp_path / "b.csv"
    wide = ";".join(["x" * 1000] * 40)
    path.write_text(f"Designator;MPN\nR1;X1;{wide}\n", encoding="utf-8")
    assert [r["ref"] for r in read_bom_file(path, "b.csv")["rows"]] == ["R1"]


def test_spaces_around_a_dash_cost_linear_time():
    begin = time.monotonic()
    expand_designators("R1" + " " * 1_000_000 + "x", 2)
    assert time.monotonic() - begin < 2


def test_dashes_are_read_as_before():
    rng = random.Random(3930)
    for _ in range(5000):
        cell = "".join(rng.choice("R1 2-–—,\t\u00a0") for _ in range(12))
        old = re.sub(r"\s*[-–—]\s*", "-", cell.strip())
        try:
            want = [t for t in re.split(r"[,;\s]+", old) if t and not bomfile._RANGE.match(t)]
            got = [t for t in expand_designators(cell, 1) if "-" in t or t in want]
        except ValueError:
            continue
        assert [t for t in got if t in want] == want or bomfile._RANGE.search(old), cell


def test_many_rows_of_one_part_with_different_notes_are_merged_quickly(tmp_path):
    path = tmp_path / "b.csv"
    path.write_text("Item,MPN,Note\n" + "".join(f"{n},X1,note {n} {'z' * 200}\n"
                                                for n in range(19_000)), encoding="utf-8")
    begin = time.monotonic()
    doc = read_bom_file(path, "b.csv")
    assert time.monotonic() - begin < 10
    line, = doc["rows"]
    assert len(line["refs"]) == 19_000 and line["note"].count(" · ") == 18_999


# --- what a refusal says, and the header Jev mapped -----------------------------------------------

def test_every_limit_has_a_value_and_a_wording():
    assert issubclass(BomLimit, enum.Enum)
    for limit in BomLimit:
        error = BomTooLarge(limit, "bom.csv")
        assert error.limit is limit and f"{LIMITS[limit]:,}" in str(error)


def test_a_designator_bom_whose_header_jev_mapped_is_read(tmp_path, monkeypatch):
    monkeypatch.setattr(bomfile, "_jev_decide", lambda state, questions: {
        "c0": {"choice": "ref"}, "c1": {"choice": "mpn"}})
    path = tmp_path / "b.csv"
    path.write_text("Bauteil,Bestellcode\nR1,X1\nR2,X2\nBauteil,Bestellcode\nR3,X3\n",
                    encoding="utf-8")
    doc = read_bom_file(path, "b.csv")
    assert [r["ref"] for r in doc["rows"]] == ["R1", "R2", "R3"]
    assert doc["skipped"] == {"repeated header": 1}
