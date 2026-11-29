#!/usr/bin/env python3
"""
Автоматический валидатор пакетов .docx для CI/CD пайплайна DocxLite:
1. Всегда проверяет целостность ZIP-контейнера, защиту от Zip Slip, наличие
   обязательных OPC-частей и синтаксическую корректность всех XML/.rels-файлов
   средствами стандартной библиотеки Python (даже если xmllint не установлен).
2. Прогоняет все XML-файлы внутри архива через `xmllint --noout` (и `--schema`,
   если передан каталог с официальными XSD-схемами ECMA-376 Transitional).
3. Выполняет Headless-конвертацию в PDF через `libreoffice --headless --convert-to pdf`
   и проверяет код возврата, заголовок `%PDF-` и ненулевой размер PDF.
"""

import argparse
import os
import posixpath
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path


MANDATORY_OPC_FILES = [
    "[Content_Types].xml",
    "_rels/.rels",
    "word/document.xml",
    "word/_rels/document.xml.rels",
]

# Сопоставление частей пакета .docx с корневыми XSD-схемами ECMA-376 4th/5th Edition
XSD_PART_MAPPING = {
    "[Content_Types].xml": "opc-contentTypes.xsd",
    "_rels/.rels": "opc-relationships.xsd",
    "word/_rels/document.xml.rels": "opc-relationships.xsd",
    "docProps/core.xml": "opc-coreProperties.xsd",
    "docProps/app.xml": "shared-documentPropertiesExtended.xsd",
    "word/document.xml": "wml.xsd",
    "word/styles.xml": "wml.xsd",
    "word/settings.xml": "wml.xsd",
    "word/numbering.xml": "wml.xsd",
    "word/footnotes.xml": "wml.xsd",
    "word/endnotes.xml": "wml.xsd",
    "word/comments.xml": "wml.xsd",
}


def _is_safe_zip_member(name: str) -> bool:
    """Проверяет имя записи ZIP на отсутствие Zip Slip / Path Traversal."""
    if not name or "\x00" in name or "\\" in name or ":" in name:
        return False
    if name.startswith("/"):
        return False
    norm = posixpath.normpath(name)
    if norm == ".." or norm.startswith("../") or norm.startswith("/"):
        return False
    return True


def _safe_extract_zip(zf: zipfile.ZipFile, dest_dir: Path) -> bool:
    """Безопасно извлекает архив, блокируя попытки записи за пределы dest_dir."""
    dest_root = dest_dir.resolve()
    for info in zf.infolist():
        if not _is_safe_zip_member(info.filename):
            print(f"[ERROR] Unsafe ZIP member path detected: {info.filename!r}", file=sys.stderr)
            return False
        target_path = (dest_root / info.filename).resolve()
        if dest_root != target_path and dest_root not in target_path.parents:
            print(f"[ERROR] Zip Slip path escape detected: {info.filename!r}", file=sys.stderr)
            return False
        if info.is_dir():
            target_path.mkdir(parents=True, exist_ok=True)
        else:
            target_path.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info, "r") as src, target_path.open("wb") as dst:
                shutil.copyfileobj(src, dst)
    return True


def validate_zip_and_xml(
        docx_path: Path,
        xsd_dir: Path | None,
        require_xmllint: bool = False,
) -> bool:
    if not docx_path.is_file():
        print(f"[ERROR] File not found: {docx_path}", file=sys.stderr)
        return False

    xmllint_bin = shutil.which("xmllint")
    if require_xmllint and not xmllint_bin:
        print("[ERROR] --require-xmllint specified, but xmllint is not installed.", file=sys.stderr)
        return False

    with tempfile.TemporaryDirectory(prefix="docxlite_xsd_") as tmp_dir:
        tmp_path = Path(tmp_dir)

        # 1. Обязательная проверка ZIP-контейнера и структуры OPC (выполняется всегда, независимо от xmllint)
        try:
            with zipfile.ZipFile(docx_path, "r") as zf:
                bad_file = zf.testzip()
                if bad_file is not None:
                    print(f"[ERROR] Corrupted ZIP entry in {docx_path}: {bad_file}", file=sys.stderr)
                    return False
                names = set(zf.namelist())
                for req in MANDATORY_OPC_FILES:
                    if req not in names:
                        print(f"[ERROR] Missing mandatory OPC part '{req}' in {docx_path}", file=sys.stderr)
                        return False
                if not _safe_extract_zip(zf, tmp_path):
                    return False
        except zipfile.BadZipFile as exc:
            print(f"[ERROR] Invalid ZIP archive {docx_path}: {exc}", file=sys.stderr)
            return False

        # 2. Базовая проверка well-formed XML для всех .xml и .rels через встроенный парсер Python
        xml_files: list[tuple[Path, str]] = []
        for root, _, files in os.walk(tmp_path):
            for fname in sorted(files):
                if not (fname.endswith(".xml") or fname.endswith(".rels")):
                    continue
                full_path = Path(root) / fname
                rel_path = full_path.relative_to(tmp_path).as_posix()
                try:
                    ET.parse(full_path)
                except ET.ParseError as exc:
                    print(
                        f"[ERROR] XML well-formedness check failed for {docx_path} ({rel_path}): {exc}",
                        file=sys.stderr,
                    )
                    return False
                xml_files.append((full_path, rel_path))

        # 3. Расширенная валидация через xmllint (+ XSD-схемы, если указан --xsd-dir)
        if not xmllint_bin:
            print(f"[WARN] xmllint not found in PATH; built-in ZIP & XML checks passed for {docx_path.name}.")
            return True

        for full_path, rel_path in xml_files:
            cmd = [xmllint_bin, "--noout"]

            if xsd_dir and xsd_dir.is_dir():
                schema_name = XSD_PART_MAPPING.get(rel_path)
                if not schema_name:
                    if rel_path.startswith("word/header") or rel_path.startswith("word/footer"):
                        schema_name = "wml.xsd"
                    elif rel_path.startswith("word/charts/"):
                        schema_name = "dml-chart.xsd"
                    elif rel_path.endswith(".rels"):
                        schema_name = "opc-relationships.xsd"

                if schema_name:
                    schema_file = xsd_dir / schema_name
                    if schema_file.is_file():
                        cmd.extend(["--schema", str(schema_file)])

            cmd.append(str(full_path))
            proc = subprocess.run(cmd, capture_output=True, text=True)
            if proc.returncode != 0:
                print(
                    f"[ERROR] xmllint validation failed for {docx_path} ({rel_path}):\n"
                    f"{proc.stderr.strip()}",
                    file=sys.stderr,
                )
                return False

    print(f"[OK] ZIP & XML/XSD validation passed: {docx_path.name}")
    return True


def validate_headless_pdf(docx_path: Path, require_pdf: bool = False) -> bool:
    soffice_bin = shutil.which("libreoffice") or shutil.which("soffice")
    if not soffice_bin:
        if require_pdf:
            print("[ERROR] --require-pdf specified, but LibreOffice is not installed.", file=sys.stderr)
            return False
        print("[WARN] LibreOffice not found in PATH, skipping headless PDF conversion.")
        return True

    with tempfile.TemporaryDirectory(prefix="docxlite_lo_") as tmp_dir:
        tmp_path = Path(tmp_dir)
        profile_dir = tmp_path / "lo_profile"
        out_dir = tmp_path / "pdf_out"
        out_dir.mkdir(parents=True, exist_ok=True)

        cmd = [
            soffice_bin,
            f"-env:UserInstallation={profile_dir.as_uri()}",
            "--headless",
            "--nologo",
            "--nofirststartwizard",
            "--convert-to",
            "pdf",
            "--outdir",
            str(out_dir),
            str(docx_path.resolve()),
        ]

        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        except subprocess.TimeoutExpired:
            print(f"[ERROR] LibreOffice headless conversion timed out for {docx_path}", file=sys.stderr)
            return False

        if proc.returncode != 0:
            print(
                f"[ERROR] LibreOffice headless conversion failed for {docx_path} "
                f"(exit code {proc.returncode}):\n{proc.stderr}\n{proc.stdout}",
                file=sys.stderr,
            )
            try:
                with zipfile.ZipFile(docx_path, "r") as zf:
                    for info in zf.infolist():
                        print(
                            f"[DIAG] ZIP entry: {info.filename} "
                            f"method={info.compress_type} flags=0x{info.flag_bits:x} "
                            f"size={info.file_size} comp={info.compress_size} crc=0x{info.CRC:08x}",
                            file=sys.stderr,
                        )
                    for info in zf.infolist():
                        name = info.filename
                        if name.endswith(".xml") or name.endswith(".rels"):
                            if name == "word/styles.xml":
                                continue
                            content = zf.read(name).decode("utf-8", errors="replace")
                            print(f"[DIAG] --- {name} ---\n{content[:3000]}", file=sys.stderr)
            except Exception as diag_exc:
                print(f"[DIAG] Failed to dump archive diagnostics: {diag_exc}", file=sys.stderr)
            return False

        expected_pdf = out_dir / f"{docx_path.stem}.pdf"
        if not expected_pdf.is_file():
            print(f"[ERROR] Expected PDF output not found: {expected_pdf}", file=sys.stderr)
            return False

        pdf_size = expected_pdf.stat().st_size
        if pdf_size < 512:
            print(f"[ERROR] Generated PDF is abnormally small ({pdf_size} bytes): {expected_pdf}", file=sys.stderr)
            return False

        with expected_pdf.open("rb") as f:
            header = f.read(5)
            if header != b"%PDF-":
                print(f"[ERROR] Invalid PDF magic header in {expected_pdf}: {header!r}", file=sys.stderr)
                return False

        print(f"[OK] Headless LibreOffice PDF rendered: {expected_pdf.name} ({pdf_size} bytes)")
        return True


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate .docx files for ZIP/OPC integrity, XML/XSD compliance, and LibreOffice headless PDF rendering."
    )
    parser.add_argument("files", nargs="+", type=Path, help="Path(s) to .docx files or directories containing .docx files")
    parser.add_argument("--xsd-dir", type=Path, default=None, help="Directory containing ECMA-376 XSD schema files")
    parser.add_argument("--require-xmllint", action="store_true", help="Fail if xmllint is not installed")
    parser.add_argument("--require-pdf", action="store_true", help="Fail if LibreOffice is not installed")
    args = parser.parse_args()

    docx_files: list[Path] = []
    for item in args.files:
        if item.is_dir():
            docx_files.extend(sorted(item.rglob("*.docx")))
        elif item.is_file():
            docx_files.append(item)
        else:
            print(f"[ERROR] Path does not exist: {item}", file=sys.stderr)
            return 1

    if not docx_files:
        print("[ERROR] No .docx files found to validate.", file=sys.stderr)
        return 1

    all_ok = True
    for docx in docx_files:
        if not validate_zip_and_xml(docx, args.xsd_dir, require_xmllint=args.require_xmllint):
            all_ok = False
        if not validate_headless_pdf(docx, require_pdf=args.require_pdf):
            all_ok = False

    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())