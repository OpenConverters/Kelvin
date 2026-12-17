/**
 * The cross-reference table's rows: payload lines shaped into the fields the table shows,
 * grouped by identical answer, and the text a selected row reports to the model.
 *
 * Kept apart from crossref-table.js, which connects to the MCP Apps host at import, so the
 * shaping can be tested in plain Node: node test-crossref-rows.mjs
 */

/**
 * One payload line as the fields the table shows. Every field is read, not inferred.
 *
 * TWO PRODUCERS, ONE CONTRACT MODE. Faraday's crossref_board and Kelvin's crossref_bom both
 * answer in the contract's `bom` mode, and this file is shipped by both servers (each from
 * its own repo). They agree on the contract fields (ref, status, mpn, manufacturer,
 * originalMpn, kind, value, specs, notes) and differ in their underscore extras:
 *
 *   Faraday crossref_board          Kelvin crossref_bom
 *   _grade, _flags                  candidates[0].grade, candidates[0].params[].verdict
 *   _match                          _identification.certainty
 *   _originalManufacturer           (not carried)
 *   _alternates                     candidates.length - 1 + _candidatesHeldBack
 *   every line answers for itself   _sameAs: <ref> — the answer is on that earlier line
 *
 * A `_sameAs` naming a line that is not in the payload throws, and the widget says so: a
 * row drawn without its answer would read as an answer.
 */
export function shape(line, target, byRef) {
  let base = line;
  if (line._sameAs) {
    base = byRef.get(line._sameAs);
    if (!base) throw new Error(`${line.ref} points at ${line._sameAs}, which is not in the payload`);
  }
  const specs = line.specs ?? {};
  const cands = base.candidates ?? [];
  const best = cands.length && cands[0].status !== undefined ? cands[0] : null;
  const flags = line._flags
    ?? (best?.params ?? []).filter((p) => p.verdict === "warn" || p.verdict === "fail").map((p) => p.name);
  return {
    ref: line.ref,
    // A merged line (Kelvin: the same part on several rows of a designator-less BOM) carries
    // every reference in _refs and the summed quantity in _quantity.
    refs: line._refs ?? [line.ref],
    quantity: line._quantity ?? null,
    status: line.status,
    original: line.originalMpn ?? null,
    originalMaker: line._originalManufacturer ?? null,
    kind: line.kind ?? null,
    value: line.value ?? null,
    pkg: specs.package ?? specs.footprint ?? null,
    sub: line.mpn ?? null,
    subMaker: line.mpn ? (line.manufacturer ?? target ?? null) : null,
    grade: line._grade ?? best?.grade ?? null,
    flags,
    match: line._match ?? line._identification?.certainty ?? null,
    // Kelvin opens every note with the identification it already carries in _identification;
    // the table has a column for that, so the sentence after it is what is shown.
    notes: (base.notes ?? "").replace(/^identification: [^—]*— /, ""),
    // The BOM's own note for THIS position (the file's Note/Source column), never the
    // shared answer's: a _sameAs line carries its own. Part of the grouping key, so two
    // positions with the same answer but different notes stay two rows.
    bomNote: line._bomNote ?? null,
    alternates: line._alternates
      ?? (best ? cands.length - 1 + (base._candidatesHeldBack ?? 0) : 0),
    rows: line._rows ?? (cands.length && !best ? cands.length + (base._rowsHeldBack ?? 0) : 0),
  };
}

export const naturalRef = (a, b) => a.localeCompare(b, undefined, { numeric: true, sensitivity: "base" });

/** "C1, C2, C3, C5" -> "C1–C3, C5": consecutive numbers under one prefix collapse. */
export function compactRefs(refs) {
  const sorted = [...refs].sort(naturalRef);
  const out = [];
  let run = null;
  const flush = () => {
    if (!run) return;
    out.push(run.to - run.from >= 2 ? `${run.prefix}${run.from}–${run.prefix}${run.to}`
      : run.to > run.from ? `${run.prefix}${run.from}, ${run.prefix}${run.to}`
      : `${run.prefix}${run.from}`);
    run = null;
  };
  for (const r of sorted) {
    const m = /^(.*?)(\d+)$/.exec(r);
    if (!m) { flush(); out.push(r); continue; }
    const [prefix, n] = [m[1], Number(m[2])];
    if (run && run.prefix === prefix && n === run.to + 1 && String(n) === m[2]) run.to = n;
    else { flush(); run = { prefix, from: n, to: n }; }
    if (String(n) !== m[2]) flush();          // a zero-padded number never joins a range
  }
  flush();
  return out.join(", ");
}

/** Positions that got the same answer, as one row. */
export function group(lines) {
  const byKey = new Map();
  for (const l of lines) {
    const { ref, refs, quantity, ...answer } = l;
    const key = JSON.stringify(answer);
    if (!byKey.has(key)) byKey.set(key, { ...answer, refs: [], quantity: null, counted: true });
    const g = byKey.get(key);
    g.refs.push(...refs);
    // A quantity is shown only when every line in the group states one; otherwise the
    // positions are counted (a designator BOM) or the cell says nothing (a line-id BOM).
    if (quantity === null) g.counted = false; else g.quantity = (g.quantity ?? 0) + quantity;
  }
  return [...byKey.values()].map((g) => ({
    ...g, refs: g.refs.sort(naturalRef), refText: compactRefs(g.refs), id: g.refs[0],
    qty: g.counted ? g.quantity : g.refs.length,
  }));
}

/** What a selected row reports to the model, line by line. */
export function selectionText(g, crossref, lineTool) {
  return [
    `[user selected] ${g.refText} (${g.refs.length} position${g.refs.length === 1 ? "" : "s"})`
      + ` — status ${g.status}.`,
    `[original] ${g.original ?? "(no part number)"}${g.originalMaker ? ` (${g.originalMaker})` : ""}`
      + (g.value ? `, value ${g.value}` : "") + (g.pkg ? `, ${g.pkg}` : ""),
    g.bomNote ? `[BOM note] ${g.bomNote}` : null,
    g.sub ? `[substitute] ${g.sub}${g.subMaker ? ` (${g.subMaker})` : ""}`
      + (g.grade ? `, grade ${g.grade}` : "") + (g.flags.length ? `, flags ${g.flags.join(", ")}` : "")
      : null,
    g.notes ? `[notes] ${g.notes}` : null,
    crossref ? `[full line] ${lineTool}(crossref='${crossref}', ref='${g.id}')` : null,
  ].filter(Boolean).join("\n");
}
