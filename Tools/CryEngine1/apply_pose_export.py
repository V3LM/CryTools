import argparse
from pathlib import Path


def prepare(editor_source):
    source = editor_source.read_bytes()
    newline = b"\r\n" if b"\r\n" in source else b"\n"
    include = b'#include "CryToolsPoseExport.h"'
    start = source.index(b"void CCryEditApp::OnSelectionSave()")
    end = source.index(b"void CCryEditApp::OnSelectionLoad()", start)
    block = source[start:end]
    if include in source and b"CryToolsPoseExport::Save" in block:
        return source

    anchor = b"#include <IEntitySystem.h>"
    call = b"\t\troot->saveToFile( dlg.GetPathName() );"
    if source.count(anchor) != 1 or block.count(call) != 1:
        raise ValueError("Sandbox Save Selection code did not match the CryEngine 1.40 source layout.")

    updated_call = newline.join((
        b"\t\tif (root->saveToFile( dlg.GetPathName() ) &&",
        b"\t\t\t!CryToolsPoseExport::Save(*GetIEditor(), root, dlg.GetPathName()))",
        b"\t\t{",
        b'\t\t\tAfxMessageBox("The GRP was saved but its bone pose file could not be written.");',
        b"\t\t}",
    ))
    patched = source[:start] + block.replace(call, updated_call) + source[end:]
    return patched.replace(anchor, anchor + newline + include)


def main():
    parser = argparse.ArgumentParser(description="Add the CryTools bone snapshot exporter to a CryEngine 1.40 source checkout.")
    parser.add_argument("source_root", type=Path, help="SourceCode directory containing Editor/CryEdit.cpp")
    parser.add_argument("--check", action="store_true", help="Check the source layout without changing any files")
    args = parser.parse_args()
    editor_source = args.source_root / "Editor" / "CryEdit.cpp"
    patched = prepare(editor_source)
    exporter = Path(__file__).with_name("CryToolsPoseExport.h").read_bytes()
    destination = editor_source.with_name("CryToolsPoseExport.h")
    if destination.exists() and destination.read_bytes() != exporter:
        raise ValueError(f"Another exporter already exists at {destination}.")
    if args.check:
        print("CryEngine 1.40 Sandbox source layout verified.")
        return

    destination.write_bytes(exporter)
    editor_source.write_bytes(patched)
    print(f"CryTools exporter integrated in {editor_source}. Rebuild Sandbox with its matching toolchain.")


if __name__ == "__main__":
    main()
