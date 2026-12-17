// The cross-reference table's row shaping, in plain Node (crossref-table.js itself connects to
// the MCP Apps host at import, so it cannot be loaded here).
//
//   node test-crossref-rows.mjs

import { group, selectionText, shape } from "./src/crossref-rows.js";

let failures = 0;
const check = (label, cond, detail = "") => {
  console.log(`  ${cond ? "ok  " : "FAIL"}  ${label}${detail ? ` — ${detail}` : ""}`);
  if (!cond) failures++;
};

// Lines as Kelvin's crossref_bom emits them: X3 is already the target maker's part and
// carries a note; R3 points at R1's answer (_sameAs) with a note of its own; R2 has none.
const NOTE_X3 = "from BOM sheet BOM_V13.xlsx (row 84)";
const lines = [
  { ref: "X3", status: "exact", mpn: "691214110002S", manufacturer: "Würth Elektronik",
    originalMpn: "691214110002S", kind: "connector", specs: { footprint: "691214110002S" },
    _identification: { certainty: "exact" }, _bomNote: NOTE_X3,
    notes: "identification: exact — already a Würth Elektronik part — nothing to substitute" },
  { ref: "R1", status: "recommended", mpn: "560112116005", manufacturer: "Würth Elektronik",
    originalMpn: "RC0402FR-132K2L", specs: { footprint: "R0402" },
    _identification: { certainty: "exact" }, notes: "identification: exact — matched",
    candidates: [{ mpn: "560112116005", status: "recommended", grade: "drop_in", params: [] }] },
  { ref: "R2", status: "recommended", mpn: "560112116005", manufacturer: "Würth Elektronik",
    originalMpn: "RC0402FR-132K2L", specs: { footprint: "R0402" },
    _identification: { certainty: "exact" }, _sameAs: "R1", notes: "identification: exact — as R1" },
  { ref: "R3", status: "recommended", mpn: "560112116005", manufacturer: "Würth Elektronik",
    originalMpn: "RC0402FR-132K2L", specs: { footprint: "R0402" },
    _identification: { certainty: "exact" }, _sameAs: "R1", notes: "identification: exact — as R1",
    _bomNote: "note three" },
];
const byRef = new Map(lines.map((l) => [l.ref, l]));
const shaped = lines.map((l) => shape(l, "Würth Elektronik", byRef));
const s = Object.fromEntries(shaped.map((g) => [g.ref, g]));

check("a line's BOM note is shaped as bomNote, even with a substitute",
  s.X3.bomNote === NOTE_X3 && s.X3.sub === "691214110002S", JSON.stringify(s.X3.bomNote));
check("a _sameAs line keeps ITS OWN note, not the answer line's",
  s.R3.bomNote === "note three" && s.R2.bomNote === null && s.R1.bomNote === null);

const groups = group(shaped);
const byId = Object.fromEntries(groups.map((g) => [g.id, g]));
check("positions with one answer but different notes stay separate rows",
  groups.length === 3 && byId.R1?.refs.join() === "R1,R2" && byId.R3?.refs.join() === "R3",
  groups.map((g) => g.refText).join(" | "));

const text = selectionText(byId.X3, "abcdef012345", "crossref_bom_line");
check("a selected row reports its BOM note to the model",
  text.includes(`[BOM note] ${NOTE_X3}`), text.split("\n")[2] ?? "");
check("a row without a note reports none",
  !selectionText(byId.R1, "", "crossref_bom_line").includes("[BOM note]"));

console.log(failures ? `\n${failures} FAILED` : "\nall row checks passed");
process.exit(failures ? 1 : 0);
