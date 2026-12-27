#!/usr/bin/env python3
"""
Downloads the official ECMA-376 (5th edition, Transitional) XSD schemas and the
OPC schemas, and prepares a directory suitable for `validate_docx.py --xsd-dir`.

Usage:
    python3 scripts/fetch_xsd.py --out /tmp/ooxpress-xsd
    python3 scripts/validate_docx.py --xsd-dir /tmp/ooxpress-xsd --require-xmllint *.docx
"""

import argparse
import io
import shutil
import sys
import urllib.request
import zipfile
from pathlib import Path

PART4_URL = "https://ecma-international.org/wp-content/uploads/ECMA-376-4_5th_edition_december_2016.zip"
PART2_URL = "https://ecma-international.org/wp-content/uploads/ECMA-376-2_5th_edition_december_2021.zip"

# Minimal W3C XML namespace schema (defines xml:space / xml:lang used by wml.xsd)
XML_XSD = """<?xml version="1.0" encoding="UTF-8"?>
<xs:schema targetNamespace="http://www.w3.org/XML/1998/namespace"
           xmlns:xs="http://www.w3.org/2001/XMLSchema"
           xmlns:xml="http://www.w3.org/XML/1998/namespace"
           xml:lang="en">
  <xs:attribute name="lang" type="xs:language"/>
  <xs:attribute name="space">
    <xs:simpleType>
      <xs:restriction base="xs:NCName">
        <xs:enumeration value="default"/>
        <xs:enumeration value="preserve"/>
      </xs:restriction>
    </xs:simpleType>
  </xs:attribute>
  <xs:attribute name="base" type="xs:anyURI"/>
  <xs:attribute name="id" type="xs:ID"/>
</xs:schema>
"""


def download(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "ooxpress-ci/1.0"})
    with urllib.request.urlopen(req, timeout=120) as response:
        return response.read()


def extract_nested_zip(outer: bytes, inner_name: str, dest: Path) -> None:
    with zipfile.ZipFile(io.BytesIO(outer)) as outer_zip:
        inner = outer_zip.read(inner_name)
    with zipfile.ZipFile(io.BytesIO(inner)) as inner_zip:
        inner_zip.extractall(dest)


def main() -> int:
    parser = argparse.ArgumentParser(description="Download ECMA-376 XSD schemas for validate_docx.py")
    parser.add_argument("--out", type=Path, required=True, help="Output directory for the XSD files")
    args = parser.parse_args()

    out = args.out
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    print("Downloading ECMA-376 Part 4 (Transitional XML schemas)...")
    extract_nested_zip(download(PART4_URL), "OfficeOpenXML-XMLSchema-Transitional.zip", out)
    print("Downloading ECMA-376 Part 2 (OPC XML schemas)...")
    extract_nested_zip(download(PART2_URL), "OpenPackagingConventions-XMLSchema.zip", out)

    (out / "xml.xsd").write_text(XML_XSD, encoding="utf-8")
    for name in ("wml.xsd", "shared-math.xsd"):
        path = out / name
        text = path.read_text(encoding="utf-8")
        text = text.replace(
            '<xsd:import namespace="http://www.w3.org/XML/1998/namespace"/>',
            '<xsd:import namespace="http://www.w3.org/XML/1998/namespace" schemaLocation="xml.xsd"/>',
        )
        path.write_text(text, encoding="utf-8")

    # docProps/core.xml uses Dublin Core schemas that are not part of ECMA-376; validate_docx.py
    # only checks it for well-formedness.
    print(f"XSD schemas ready: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
