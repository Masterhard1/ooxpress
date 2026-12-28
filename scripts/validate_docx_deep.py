#!/usr/bin/env python3
"""Deep diagnostic validator for .docx (ECMA-376 / OPC) files.

Unlike validate_docx.py (CI gate), this tool is a *diagnostics* instrument:
it inspects the ZIP container, the OPC package rules, cross-part references
and a set of desktop-Word strictness heuristics, and prints a detailed,
severity-ranked report so that a broken file can be debugged quickly.

Usage:
    python validate_docx_deep.py file.docx [more.docx ...] [--xsd-dir DIR] [--json]

Exit codes: 0 = no problems, 1 = problems found, 2 = usage/runtime error.

Dependencies: stdlib only; lxml is optional and enables full XSD validation.
"""

from __future__ import annotations

import argparse
import io
import json
import re
import struct
import sys
import zlib
from dataclasses import dataclass, field
from pathlib import PurePosixPath
from xml.etree import ElementTree as StdET

SEVERITY_ORDER = {"ERROR": 0, "WARN": 1, "INFO": 2}

try:
    from lxml import etree as LxmlET  # type: ignore
    HAVE_LXML = True
except Exception:  # pragma: no cover
    HAVE_LXML = False


@dataclass
class Issue:
    severity: str  # ERROR / WARN / INFO
    part: str
    message: str

    def key(self):
        return (SEVERITY_ORDER[self.severity], self.part, self.message)


@dataclass
class ZipEntry:
    name: str
    flags: int
    method: int
    crc: int
    csize: int
    usize: int
    data: bytes = b""
    local_header_offset: int = 0


class DocxReport:
    def __init__(self, path: str) -> None:
        self.path = path
        self.issues: list[Issue] = []
        self.entries: dict[str, ZipEntry] = {}
        self.stats: dict[str, object] = {}

    def add(self, severity: str, part: str, message: str) -> None:
        self.issues.append(Issue(severity, part, message))

    @property
    def verdict(self) -> str:
        if any(i.severity == "ERROR" for i in self.issues):
            return "FAIL"
        if any(i.severity == "WARN" for i in self.issues):
            return "WARN"
        return "PASS"


# ---------------------------------------------------------------------------
# 1. ZIP container layer
# ---------------------------------------------------------------------------

SIG_LOCAL = b"PK\x03\x04"
SIG_CDIR = b"PK\x01\x02"
SIG_EOCD = b"PK\x05\x06"
SIG_DESCRIPTOR = b"PK\x07\x08"


def check_zip_layer(rep: DocxReport, raw: bytes) -> None:
    part = "<zip container>"
    if not raw.startswith(SIG_LOCAL):
        rep.add("ERROR", part, "file does not start with a ZIP local header (PK\\x03\\x04)")
        return

    eocd = raw.rfind(SIG_EOCD)
    if eocd < 0:
        rep.add("ERROR", part, "no End Of Central Directory record — not a complete ZIP")
        return
    (disk_no, cd_disk, cd_count_disk, cd_count, cd_size, cd_offset) = struct.unpack(
        "<HHHHII", raw[eocd + 4 : eocd + 20]
    )
    if disk_no or cd_disk or (cd_count_disk and cd_count_disk != cd_count):
        rep.add("ERROR", part, "multi-disk or inconsistent EOCD disk fields")

    # parse central directory
    pos = cd_offset
    central = {}
    for _ in range(cd_count):
        if raw[pos : pos + 4] != SIG_CDIR:
            rep.add("ERROR", part, f"central directory entry #{_} at {pos}: bad signature")
            break
        (_, ver_made, ver_need, flags, method, mtime, mdate, crc, csize, usize,
         nlen, elen, clen, disk, iattr, eattr, lofs) = struct.unpack("<IHHHHHHIIIHHHHHII", raw[pos : pos + 46])
        name = raw[pos + 46 : pos + 46 + nlen].decode("utf-8", "replace")
        central[name] = ZipEntry(name, flags, method, crc, csize, usize, b"", lofs)
        pos += 46 + nlen + elen + clen

    rep.stats["zip_entries"] = len(central)
    rep.entries = central

    seen = set()
    for name, ce in central.items():
        if name in seen:
            rep.add("ERROR", part, f"duplicate central-directory entry: {name}")
        seen.add(name)
        if ce.flags & 0x0001:
            rep.add("ERROR", name, "entry is flagged as encrypted (bit 0)")
        if ce.flags & 0x0008:
            # data descriptor must exist and carry the optional-but-expected signature
            data_start = ce.local_header_offset + 30
            lh = raw[ce.local_header_offset : ce.local_header_offset + 30]
            (_, _, lflags, lmethod, _, _, lcrc, lcsize, lusize, lnlen, lelen) = struct.unpack("<IHHHHHIIIHH", lh)
            data_start += lnlen + lelen
            dd = raw[data_start + ce.csize : data_start + ce.csize + 16]
            if dd[:4] != SIG_DESCRIPTOR:
                rep.add("ERROR", name, "flag bit 3 (data descriptor) set but PK\\x07\\x08 signature not found after data")
            else:
                dcrc, dcsize, dusize = struct.unpack("<III", dd[4:16])
                if (dcrc, dcsize, dusize) != (ce.crc, ce.csize, ce.usize):
                    rep.add("ERROR", name, f"data descriptor mismatch: {dcrc:#x}/{dcsize}/{dusize} vs central {ce.crc:#x}/{ce.csize}/{ce.usize}")

    # walk local headers sequentially and compare against central directory
    pos = 0
    local_seen = []
    while raw[pos : pos + 4] == SIG_LOCAL:
        (_, ver, flags, method, mtime, mdate, crc, csize, usize, nlen, elen) = struct.unpack(
            "<IHHHHHIIIHH", raw[pos + 0 : pos + 30]
        )
        name = raw[pos + 30 : pos + 30 + nlen].decode("utf-8", "replace")
        extra_len = elen
        data_start = pos + 30 + nlen + extra_len
        # if flag bit 3 set, sizes in the local header are zero — take from central
        ce = central.get(name)
        if ce is None:
            rep.add("ERROR", name, "local header without a matching central-directory entry")
            break
        use_csize = ce.csize if (flags & 0x0008) else csize
        if (flags & 0x0008) and (crc or csize or usize):
            rep.add("WARN", name, "flag bit 3 set but local header still contains crc/sizes (must be zero)")
        if (flags & 0x0008) == 0:
            if (crc, csize, usize) != (ce.crc, ce.csize, ce.usize):
                rep.add("ERROR", name, f"local header crc/sizes {crc:#x}/{csize}/{usize} != central {ce.crc:#x}/{ce.csize}/{ce.usize}")
        if flags & 0x0001:
            rep.add("ERROR", name, "local header flags encrypted")
        if method != ce.method:
            rep.add("ERROR", name, f"compression method mismatch local={method} central={ce.method}")
        data = raw[data_start : data_start + use_csize]
        try:
            if method == 8:
                plain = zlib.decompress(data, -15)
            elif method == 0:
                plain = data
            else:
                rep.add("ERROR", name, f"unsupported compression method {method}")
                plain = None
        except Exception as exc:
            rep.add("ERROR", name, f"decompression failed: {exc}")
            plain = None
        if plain is not None:
            if len(plain) != ce.usize:
                rep.add("ERROR", name, f"uncompressed size mismatch: got {len(plain)}, central says {ce.usize}")
            if zlib.crc32(plain) & 0xFFFFFFFF != ce.crc:
                rep.add("ERROR", name, f"CRC mismatch: computed {zlib.crc32(plain) & 0xFFFFFFFF:#010x}, central {ce.crc:#010x}")
            ce.data = plain
        if (flags & 0x0800) == 0 and any(ord(c) > 127 for c in name):
            rep.add("WARN", name, "non-ASCII name without the UTF-8 flag (bit 11)")
        local_seen.append(name)
        # advance past data and possible descriptor
        nxt = data_start + use_csize
        if flags & 0x0008:
            if raw[nxt : nxt + 4] == SIG_DESCRIPTOR:
                nxt += 16
            else:
                nxt += 12  # signature-less descriptor
        pos = nxt

    for name in central:
        if name not in local_seen:
            rep.add("WARN", name, "central-directory entry without a visited local header")

    if "[Content_Types].xml" not in central:
        rep.add("ERROR", part, "OPC package without [Content_Types].xml")
    if cd_count != len(central):
        rep.add("ERROR", part, f"EOCD claims {cd_count} entries, central directory has {len(central)}")


# ---------------------------------------------------------------------------
# 2. OPC package layer
# ---------------------------------------------------------------------------

CT_NS = "{http://schemas.openxmlformats.org/package/2006/content-types}"
REL_NS = "{http://schemas.openxmlformats.org/package/2006/relationships}"
KNOWN_RELS_TYPES = {
    "officeDocument", "styles", "settings", "webSettings", "fontTable",
    "numbering", "footnotes", "endnotes", "comments", "theme",
    "core-properties", "extended-properties", "custom-properties",
    "header", "footer", "image", "chart", "hyperlink", "slide", "worksheet", "package",
}


def parse_xml(rep: DocxReport, part: str, data: bytes):
    """Parse XML, reporting well-formedness and encoding problems."""
    if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
        rep.add("ERROR", part, "UTF-16 BOM: desktop Word stores XML parts in UTF-8")
    if data[:3] == b"\xef\xbb\xbf":
        rep.add("INFO", part, "UTF-8 BOM present (legal, Word omits it)")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        rep.add("ERROR", part, f"not valid UTF-8: {exc}")
        return None
    bad = [f"U+{ord(c):04X}" for c in text if ord(c) < 0x20 and c not in "\t\n\r"]
    if bad:
        rep.add("ERROR", part, f"XML 1.0 invalid control characters: {', '.join(sorted(set(bad))[:5])}")
    if b"<!DOCTYPE" in data or b"<!ENTITY" in data:
        rep.add("ERROR", part, "DOCTYPE/ENTITY found — OPC forbids DTDs (also an XXE vector)")
    try:
        root = StdET.fromstring(text)
    except StdET.ParseError as exc:
        rep.add("ERROR", part, f"XML not well-formed: {exc}")
        return None
    return root


def check_opc_layer(rep: DocxReport) -> dict:
    parts = {n: e.data for n, e in rep.entries.items() if e.data and not n.endswith("/")}
    ct = parse_xml(rep, "[Content_Types].xml", parts.get("[Content_Types].xml", b""))
    defaults: dict[str, str] = {}
    overrides: dict[str, str] = {}
    if ct is not None:
        for el in ct:
            if el.tag == CT_NS + "Default":
                ext = el.get("Extension", "").lower()
                if ext in defaults:
                    rep.add("ERROR", "[Content_Types].xml", f"duplicate Default for extension '{ext}'")
                defaults[ext] = el.get("ContentType", "")
            elif el.tag == CT_NS + "Override":
                name = "/" + el.get("PartName", "").lstrip("/")
                if name in overrides:
                    rep.add("ERROR", "[Content_Types].xml", f"duplicate Override for '{name}'")
                overrides[name] = el.get("ContentType", "")
                if name.lstrip("/") not in parts:
                    rep.add("WARN", "[Content_Types].xml", f"Override points to a missing part: {name}")

    rels_parts = {n: d for n, d in parts.items()
                  if n == "_rels/.rels" or PurePosixPath(n).parent.name == "_rels"}
    all_rels: dict[str, dict[str, dict]] = {}
    for rp, data in sorted(rels_parts.items()):
        root = parse_xml(rep, rp, data)
        rels = {}
        if root is not None:
            seen_ids = set()
            base_dir = str(PurePosixPath(rp).parent.parent)
            for rel in root:
                rid = rel.get("Id")
                if rid in seen_ids:
                    rep.add("ERROR", rp, f"duplicate relationship Id '{rid}'")
                seen_ids.add(rid)
                target = rel.get("Target", "")
                external = rel.get("TargetMode", "Internal") == "External"
                entry = {"id": rid, "type": rel.get("Type", ""), "target": target, "external": external}
                rels[rid] = entry
                if not external:
                    if target.startswith("/"):
                        segments = target.lstrip("/").split("/")
                    else:
                        base = [] if base_dir == "." else base_dir.split("/")
                        segments = base + target.split("/")
                    # normalize: resolve ./ and ../ segments the way OPC consumers do
                    normalized = []
                    for seg in segments:
                        if seg == "..":
                            if normalized and normalized[-1] != "..":
                                normalized.pop()
                            else:
                                normalized.append(seg)
                        elif seg != ".":
                            normalized.append(seg)
                    resolved = "/".join(normalized)
                    entry["resolved"] = resolved
                    if resolved not in parts:
                        rep.add("ERROR", rp, f"relationship '{rid}' targets a missing part: {target}")
                rt = entry["type"].rsplit("/", 1)[-1]
                if rt not in KNOWN_RELS_TYPES:
                    rep.add("INFO", rp, f"unusual relationship type '{entry['type']}'")
        all_rels[rp] = rels

    def rels_for(part: str) -> dict:
        p = PurePosixPath(part)
        parent = str(p.parent)
        if parent in ("", "."):
            return all_rels.get("_rels/.rels", {})
        return all_rels.get(f"{parent}/_rels/{p.name}.rels", {})

    # every non-XML-media part must have a content type
    for name in parts:
        if name == "[Content_Types].xml":
            continue
        ext = name.rsplit(".", 1)[-1].lower()
        has = ("/" + name in overrides) or (ext in defaults)
        if not has:
            rep.add("ERROR", name, f"no content type: no Override and extension '{ext}' not in Defaults")

    rep.stats["parts"] = len(parts)
    rep.stats["relationships"] = sum(len(r) for r in all_rels.values())
    return {"parts": parts, "rels": all_rels, "rels_for": rels_for}


# ---------------------------------------------------------------------------
# 3. WordprocessingML content layer
# ---------------------------------------------------------------------------

W = "{http://schemas.openxmlformats.org/wordprocessingml/2006/main}"
R_NS = "{http://schemas.openxmlformats.org/officeDocument/2006/relationships}"

# strict xsd:sequence children of the common property bags (subset Word validates hard)
SEQUENCE_ORDER = {
    "rPr": ["rStyle", "rFonts", "b", "bCs", "i", "iCs", "caps", "smallCaps", "strike", "dstrike",
            "outline", "shadow", "emboss", "imprint", "noProof", "snapToGrid", "vanish", "webHidden",
            "color", "spacing", "w", "kern", "position", "sz", "szCs", "highlight", "u", "effect",
            "bdr", "shd", "fitText", "vertAlign", "rtl", "cs", "em", "lang", "eastAsianLayout",
            "specVanish", "oMath"],
    "pPr": ["pStyle", "keepNext", "keepLines", "pageBreakBefore", "framePr", "widowControl",
            "numPr", "suppressLineNumbers", "pBdr", "shd", "tabs", "suppressAutoHyphens",
            "kinsoku", "wordWrap", "overflowPunct", "topLinePunct", "autoSpaceDE", "autoSpaceDN",
            "bidi", "adjustRightInd", "snapToGrid", "spacing", "ind", "contextualSpacing",
            "mirrorIndents", "suppressOverlap", "jc", "textDirection", "textAlignment",
            "textboxTightWrap", "outlineLvl", "divId", "cnfStyle", "rPr", "sectPr", "pPrChange"],
    "tcPr": ["cnfStyle", "tcW", "gridSpan", "hMerge", "vMerge", "tcBorders", "shd", "noWrap",
             "tcMar", "textDirection", "tcFitText", "vAlign", "hideMark", "headers", "cellIns",
             "cellDel", "cellMerge", "tcPrChange"],
    "trPr": ["cnfStyle", "divId", "gridBefore", "gridAfter", "wBefore", "wAfter", "cantSplit",
             "trHeight", "tblHeader", "tblCellSpacing", "jc", "hidden", "ins", "del", "trPrChange"],
    "tblPr": ["tblStyle", "tblpPr", "tblOverlap", "bidiVisual", "tblStyleRowBandSize",
              "tblStyleColBandSize", "tblW", "jc", "tblCellSpacing", "tblInd", "tblBorders",
              "shd", "tblLayout", "tblCellMar", "tblLook", "tblCaption", "tblDescription",
              "tblPrChange"],
}


def check_ordering(rep: DocxReport, root, part: str) -> None:
    for tag, order in SEQUENCE_ORDER.items():
        for holder in root.iter(W + tag):
            children = [c.tag.split("}", 1)[-1] for c in holder if isinstance(c.tag, str)]
            known = [c for c in children if c in order]
            rank = [order.index(c) for c in known]
            if rank != sorted(rank):
                rep.add("ERROR", part,
                        f"<w:{tag}> children violate xsd:sequence order: present order {'/'.join(known)} "
                        f"(expected per ECMA-376: {'/'.join(sorted(known, key=order.index))})")


def check_document(rep: DocxReport, ctx: dict) -> None:
    parts = ctx["parts"]
    rels_for = ctx["rels_for"]

    doc_part = next((p for p in parts if p.startswith("word/") and p.endswith("document.xml")), None)
    if not doc_part:
        rep.add("ERROR", "<package>", "no word/document.xml — not a WordprocessingML package")
        return
    root = parse_xml(rep, doc_part, parts[doc_part])
    if root is None:
        return

    check_ordering(rep, root, doc_part)

    # bookmarks: paired ids, unique names
    starts, ends, names = {}, [], {}
    for el in root.iter():
        if el.tag == W + "bookmarkStart":
            bid = el.get(W + "id")
            if bid in starts:
                rep.add("ERROR", doc_part, f"duplicate bookmarkStart id '{bid}'")
            starts[bid] = el.get(W + "name")
            nm = el.get(W + "name")
            if nm in names:
                rep.add("WARN", doc_part, f"duplicate bookmark name '{nm}'")
            names[nm] = True
        elif el.tag == W + "bookmarkEnd":
            ends.append(el.get(W + "id"))
    for bid in starts:
        if bid not in ends:
            rep.add("ERROR", doc_part, f"bookmarkStart id={bid} ({starts[bid]}) has no bookmarkEnd")
    for bid in ends:
        if bid not in starts:
            rep.add("ERROR", doc_part, f"bookmarkEnd id={bid} without bookmarkStart")

    # hyperlink anchors must reference existing bookmarks
    for hl in root.iter(W + "hyperlink"):
        anchor = hl.get(W + "anchor")
        if anchor and anchor not in names:
            rep.add("ERROR", doc_part, f"hyperlink anchor '{anchor}' has no matching bookmark")

    # drawing ids must be unique across the part
    seen_docpr = {}
    for el in root.iter():
        tag = el.tag.split("}")[-1]
        if tag == "docPr":
            did = el.get("id")
            if did in seen_docpr:
                rep.add("ERROR", doc_part, f"duplicate wp:docPr id '{did}'")
            seen_docpr[did] = True

    # tables: gridSpan sums must match tblGrid, vMerge chains must start correctly
    for t_i, tbl in enumerate(el_iter(root, W + "tbl")):
        grid = tbl.find(W + "tblGrid")
        ncols = len(grid.findall(W + "gridCol")) if grid is not None else None
        # Direct children only: iter() also descends into nested tables inside a cell,
        # which mixed rows/cells of the inner table into the outer table (L-3 false positive)
        rows = list(tbl.findall(W + "tr"))
        for r_i, tr in enumerate(rows):
            span_sum = 0
            for tc in tr.findall(W + "tc"):
                tcpr = tc.find(W + "tcPr")
                gs = tcpr.find(W + "gridSpan") if tcpr is not None else None
                span_sum += int(gs.get(W + "val")) if gs is not None else 1
            if ncols is not None and span_sum != ncols:
                rep.add("ERROR", doc_part, f"table #{t_i} row {r_i}: gridSpan sum {span_sum} != {ncols} gridCol columns")
        for c_i in range(ncols or 0):
            chain = []
            for r_i, tr in enumerate(rows):
                tcs = tr.findall(W + "tc")
                # find the tc covering column c_i
                col = 0
                target = None
                for tc in tcs:
                    tcpr = tc.find(W + "tcPr")
                    gs = tcpr.find(W + "gridSpan") if tcpr is not None else None
                    span = int(gs.get(W + "val")) if gs is not None else 1
                    if col <= c_i < col + span:
                        target = tcpr
                    col += span
                if target is not None:
                    vm = target.find(W + "vMerge")
                    val = vm.get(W + "val") if vm is not None else None
                    chain.append("restart" if (vm is not None and val in (None, "restart")) else ("continue" if vm is not None else ""))
                else:
                    chain.append("?")
            open_chain = False
            for r_i, st in enumerate(chain):
                if st == "restart":
                    open_chain = True
                elif st == "continue":
                    if not open_chain:
                        rep.add("ERROR", doc_part, f"table #{t_i} column {c_i} row {r_i}: vMerge continue without a restart above")
                        break
                elif st == "":
                    open_chain = False

    # numbering references
    numbering = parts.get("word/numbering.xml")
    if numbering is not None:
        nroot = parse_xml(rep, "word/numbering.xml", numbering)
        if nroot is not None:
            num_ids = {n.get(W + "numId") for n in nroot.iter(W + "num")}
            used = {n.get(W + "val") for n in root.iter(W + "numId") if n.get(W + "val")}
            for u in sorted(used - num_ids):
                rep.add("ERROR", doc_part, f"paragraph references numId '{u}' missing from word/numbering.xml")
    else:
        used = {n.get(W + "val") for n in root.iter(W + "numId") if n.get(W + "val")}
        if used:
            rep.add("ERROR", doc_part, f"document uses numId {sorted(used)} but word/numbering.xml is missing")

    # r:id / r:embed references vs the part's relationships
    check_relationship_references(rep, ctx, root, doc_part)

    # footnotes / endnotes / comments consistency
    for secondary, container_tag, prefix in (("word/footnotes.xml", "footnoteReference", "footnote"),
                                             ("word/endnotes.xml", "endnoteReference", "endnote"),
                                             ("word/comments.xml", "commentReference", "comment")):
        if secondary not in parts:
            continue
        sroot = parse_xml(rep, secondary, parts[secondary])
        if sroot is None:
            continue
        defined = {el.get(W + "id") for el in sroot.iter() if el.tag.split("}")[-1] == prefix}
        referenced = {el.get(W + "id") for el in root.iter() if el.tag.split("}")[-1] == container_tag}
        for rid in sorted(referenced - defined, key=lambda x: (len(x), x)):
            rep.add("ERROR", doc_part, f"{container_tag} id={rid} has no matching entry in {secondary}")
        for rid in sorted(defined - referenced - {"0", "-1", "1"}, key=lambda x: (len(x), x)):
            rep.add("INFO", secondary, f"orphan {prefix} id={rid} never referenced from the document")

    # headers/footers referenced from sectPr must exist in rels
    for hf in root.iter(W + "headerReference") , root.iter(W + "footerReference"):
        pass  # covered by generic relationship check below


def el_iter(root, tag):
    return (el for el in root.iter() if el.tag == tag)


def check_relationship_references(rep: DocxReport, ctx: dict, root, part: str) -> None:
    rels = ctx["rels_for"](part)
    used = set()
    for el in root.iter():
        if not isinstance(el.tag, str):
            continue
        for attr, val in el.attrib.items():
            if attr.startswith(R_NS) and attr.rsplit("}", 1)[-1] in ("id", "embed", "link", "pict"):
                used.add(val)
    for rid in sorted(used - set(rels)):
        rep.add("ERROR", part, f"references relationship '{rid}' which is not defined in its .rels")
    for rid in sorted(set(rels) - used):
        rel = rels[rid]
        if not rel["external"]:
            rt = rel["type"].rsplit("/", 1)[-1]
            if rt in ("image", "chart", "hyperlink", "header", "footer"):
                rep.add("INFO", part, f"relationship '{rid}' ({rt} -> {rel['target']}) is never referenced")


# ---------------------------------------------------------------------------
# 4. Desktop-Word strictness heuristics (MS-OI29500 and friends)
# ---------------------------------------------------------------------------

def check_word_strictness(rep: DocxReport, ctx: dict) -> None:
    parts = ctx["parts"]
    app = parts.get("docProps/app.xml")
    if app is not None:
        root = parse_xml(rep, "docProps/app.xml", app)
        if root is not None:
            av = root.find("{http://schemas.openxmlformats.org/officeDocument/2006/extended-properties}AppVersion")
            if av is not None:
                val = av.text or ""
                if not re.fullmatch(r"[0-9]+\.[0-9]{4}", val):
                    rep.add("ERROR", "docProps/app.xml",
                            f"AppVersion '{val}' does not match the NN.NNNN format required by desktop Word "
                            "(MS-OI29500) — Word will refuse to open the document")
    core = parts.get("docProps/core.xml")
    if core is not None:
        root = parse_xml(rep, "docProps/core.xml", core)
        if root is not None:
            DCTERMS = "{http://purl.org/dc/terms/}"
            for tag in ("created", "modified"):
                el = root.find(DCTERMS + tag)
                if el is not None and el.text:
                    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z", el.text):
                        rep.add("WARN", "docProps/core.xml", f"dcterms:{tag} '{el.text}' is not ISO-8601 UTC (YYYY-MM-DDThh:mm:ssZ)")
            rev = root.find("{http://schemas.openxmlformats.org/package/2006/metadata/core-properties}revision")
            if rev is not None and rev.text and not rev.text.isdigit():
                rep.add("WARN", "docProps/core.xml", f"cp:revision '{rev.text}' is not an integer")


# ---------------------------------------------------------------------------
# 5. Optional full XSD validation
# ---------------------------------------------------------------------------

def check_xsd(rep: DocxReport, ctx: dict, xsd_dir: str) -> None:
    if not HAVE_LXML:
        rep.add("WARN", "<xsd>", "lxml not installed — full XSD validation skipped (pip install lxml)")
        return
    mapping = {
        "word/document.xml": "wml.xsd",
        "word/styles.xml": "wml.xsd",
        "word/settings.xml": "wml.xsd",
        "docProps/app.xml": "shared-documentPropertiesExtended.xsd",
    }
    schemas = {}
    for part, xsd in mapping.items():
        if part not in ctx["parts"]:
            continue
        path = f"{xsd_dir}/{xsd}"
        try:
            schemas.setdefault(xsd, LxmlET.XMLSchema(LxmlET.parse(path)))
        except Exception as exc:
            rep.add("WARN", "<xsd>", f"cannot load {xsd}: {exc}")
            continue
        try:
            doc = LxmlET.fromstring(ctx["parts"][part])
        except Exception as exc:
            continue  # already reported by the well-formedness layer
        schema = schemas[xsd]
        if not schema.validate(doc):
            for err in schema.error_log[:10]:
                rep.add("ERROR", part, f"XSD: line {err.line}: {err.message}")


# ---------------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------------

def validate(path: str, xsd_dir: str | None) -> DocxReport:
    rep = DocxReport(path)
    try:
        raw = open(path, "rb").read()
    except OSError as exc:
        rep.add("ERROR", "<file>", f"cannot read: {exc}")
        return rep
    rep.stats["file_bytes"] = len(raw)
    check_zip_layer(rep, raw)
    if not rep.entries:
        return rep
    ctx = check_opc_layer(rep)
    check_document(rep, ctx)
    check_word_strictness(rep, ctx)
    if xsd_dir:
        check_xsd(rep, ctx, xsd_dir)
    return rep


def print_report(rep: DocxReport) -> None:
    line = "=" * 78
    print(line)
    print(f"FILE: {rep.path}")
    print(line)
    stats = ", ".join(f"{k}={v}" for k, v in rep.stats.items())
    print(f"stats: {stats}")
    if rep.issues:
        print()
        rep.issues.sort(key=Issue.key)
        for i in rep.issues:
            print(f"[{i.severity}] {i.part}: {i.message}")
        counts = {s: sum(1 for i in rep.issues if i.severity == s) for s in ("ERROR", "WARN", "INFO")}
        print(f"\nsummary: {counts['ERROR']} error(s), {counts['WARN']} warning(s), {counts['INFO']} info")
    print(f"\nVERDICT: {rep.verdict}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", help=".docx file(s) to diagnose")
    ap.add_argument("--xsd-dir", help="directory with ECMA-376 XSD schemas for full validation")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    args = ap.parse_args()

    if args.xsd_dir and not HAVE_LXML:
        print("note: --xsd-dir requires lxml (pip install lxml); continuing without XSD validation")

    reports = [validate(f, args.xsd_dir) for f in args.files]
    if args.json:
        print(json.dumps([{
            "file": r.path, "verdict": r.verdict, "stats": r.stats,
            "issues": [{"severity": i.severity, "part": i.part, "message": i.message} for i in r.issues],
        } for r in reports], indent=2))
    else:
        for r in reports:
            print_report(r)
    return 1 if any(r.verdict == "FAIL" for r in reports) else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(2)
