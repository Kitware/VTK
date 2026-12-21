"""
Usage:
    python3 ./Utilities/Marshalling/marshal_macro_annotate_headers.py

This script opts in vtk classes for automatic marshalling.

Headers that already use these marshal macros are untouched.

`ignore_reasons.json` optionally records why a header in `ignore.txt` is not
marshalled. Each entry maps a header to a reason code from the file's `reasons`
table and an optional free-form `note`. Headers without an entry have not been
reviewed yet.

Tip: Run clang-format on all modified files before commit.
"""

import argparse
import json
import os
import pathlib
import re
import sys

DATA_FILE = "marshal_modules.json"
MARSHAL_HINT_REGEX = r"VTK_MARSHAL(AUTO|MANUAL)"
MARSHAL_HINT_REGEXES = [r"VTK_MARSHALAUTO", r"VTK_MARSHALMANUAL"]
MODULE_HEADER_REGEX = r'^#include "vtk.*Module\.h"'
MODULE_EXPORT_REGEX = r"^(class\s+|)VTK.*_EXPORT"
WRAPHINT_HEADER_REGEX = r'^#include "vtkWrappingHints\.h"'

SCRIPT_DIR = pathlib.Path(os.path.dirname(__file__))
VTK_DIR = SCRIPT_DIR.parent.parent

MARSHALAUTO_TXT = SCRIPT_DIR.joinpath("VTK_MARSHALAUTO.txt")
MARSHALMANUAL_TXT = SCRIPT_DIR.joinpath("VTK_MARSHALMANUAL.txt")
IGNORE_TXT = SCRIPT_DIR.joinpath("ignore.txt")
IGNORE_REASONS_JSON = SCRIPT_DIR.joinpath("ignore_reasons.json")
IGNORE_REASON_ENTRY_KEYS = {"reason", "note"}

headers = {IGNORE_TXT: set(), MARSHALAUTO_TXT: set(), MARSHALMANUAL_TXT: set()}
module_dirs = set()


def find_matching_line(filename, regex_str):
    """
    Return the line number and re.Match of the text matching the regex.
    """
    with open(filename, 'r', encoding='utf8') as f:
        for line_num, line in enumerate(f, start=1):
            match = re.search(regex_str, line)
            if match is not None:
                return line_num, match

    return None


def is_valid_line(line, line_num, path):
    """
    Return true if line is made up of 3 or more words separated by forward slash '/'
    character. False otherwise.
    """
    if len(line.split("/")) != 3:
        print(
            f"ERROR: No. of components must be greater than 3 in {path}:{line_num}")
        print(f"ERROR: Got {line}. Expected 'Module/Name/vtkClassName.h'")
        return False
    elif not line.endswith(".h"):
        print(f"ERROR: File is not a recognized header in {path}:{line_num}")
        print(f"ERROR: Got {line}. Expected 'Module/Name/vtkClassName.h'")
        return False
    else:
        return True


def get_status():
    """
    Return true if a header in a module is present in atleast one of
    VTK_MARSHALAUTO.txt (or) VTK_MARSHALMANUAL.txt (or) ignore.txt
    with the correct annotation, or lack of the macro when the header is in ignore.txt
    """
    success = True

    # fail if any of the headers in `VTK_MARSHAL(AUTO|MANUAL).txt` don't have marshal macro
    for marshal_file, macro_regex in zip([MARSHALAUTO_TXT, MARSHALMANUAL_TXT], MARSHAL_HINT_REGEXES):
        with open(marshal_file, 'r', encoding='utf8') as f:
            lines = f.read().splitlines()
            for line_num, line in enumerate(lines, start=1):
                if not is_valid_line(line, line_num, marshal_file):
                    return False
                else:
                    parts = line.split('/')
                    module_dir = VTK_DIR.joinpath(*parts[0:-1])
                    module_dirs.add(module_dir)
                    header = module_dir.joinpath(parts[-1])
                    headers[marshal_file].add(header)
                    existing_macro_line_match = find_matching_line(
                        header, macro_regex)
                    if existing_macro_line_match is None:
                        print(
                            f"ERROR: {header} is missing {marshal_file.stem} macro")
                        success &= False

    # fail if the header is in `ignore.txt` and uses a marshal macro (excluding `vtkWrappingHints.h`)
    # fail if the header is not in any of `VTK_MARSHAL(AUTO|MANUAL).txt` and `ignore.txt`
    for module_dir in module_dirs:
        files = os.listdir(module_dir)
        for filename in files:
            if filename.endswith(".h"):
                header = module_dir.joinpath(filename)
                if header in headers[IGNORE_TXT]:
                    if header in headers[MARSHALAUTO_TXT]:
                        print(
                            f"ERROR: {header} cannot be in {MARSHALAUTO_TXT} and {IGNORE_TXT}")
                        success &= False
                    if header in headers[MARSHALMANUAL_TXT]:
                        print(
                            f"ERROR: {header} cannot be in {MARSHALMANUAL_TXT} and {IGNORE_TXT}")
                        success &= False
                    existing_macro_line_match = find_matching_line(
                        header, MARSHAL_HINT_REGEX)
                    class_name = pathlib.Path(filename).stem
                    export_regex = rf"^(class\s+|)VTK.*_EXPORT(\s+VTK_MARSHAL(AUTO|MANUAL))?\s+{re.escape(class_name)}\b"
                    module_export_line_match = find_matching_line(
                        header, export_regex)
                    if existing_macro_line_match is not None and module_export_line_match is not None:
                        print(
                            f"ERROR: {header} (from ignore.txt) cannot have {existing_macro_line_match[1].group(0)} macro.")
                        success &= False
                elif header not in headers[MARSHALAUTO_TXT]:
                    if header not in headers[MARSHALMANUAL_TXT]:
                        print(
                            f"ERROR: {header} is missing from {IGNORE_TXT}")
                        success &= False

    return success


def format_ignore_reasons(ignore_reasons):
    """
    Return the canonical text of `ignore_reasons.json`.

    Parameters
    ----------
    ignore_reasons : dict
        The parsed contents of `ignore_reasons.json`.

    Returns
    -------
    str
        The JSON text with two-space indentation, sorted keys and a trailing newline.
    """
    return json.dumps(ignore_reasons, indent=2, sort_keys=True) + "\n"


def check_ignore_reasons():
    """
    Validate `ignore_reasons.json` against `ignore.txt`.

    Returns
    -------
    bool
        True if every entry names a header from `ignore.txt`, uses a known reason code
        and only has known keys, and the file is in canonical form. False otherwise.
    """
    if not IGNORE_REASONS_JSON.exists():
        return True

    text = IGNORE_REASONS_JSON.read_text(encoding='utf8')
    try:
        ignore_reasons = json.loads(text)
    except json.JSONDecodeError as e:
        print(f"ERROR: {IGNORE_REASONS_JSON} is not valid JSON: {e}")
        return False

    success = True
    reasons = ignore_reasons.get("reasons", {})
    for line, entry in ignore_reasons.get("headers", {}).items():
        header = VTK_DIR.joinpath(*line.split('/'))
        if header not in headers[IGNORE_TXT]:
            print(f"ERROR: {line} has an entry in {IGNORE_REASONS_JSON} but is not in {IGNORE_TXT}")
            success &= False
        if entry.get("reason") not in reasons:
            print(f"ERROR: {line} in {IGNORE_REASONS_JSON} has unknown reason {entry.get('reason')!r}")
            success &= False
        unknown_keys = set(entry) - IGNORE_REASON_ENTRY_KEYS
        if unknown_keys:
            print(f"ERROR: {line} in {IGNORE_REASONS_JSON} has unknown keys {sorted(unknown_keys)}")
            success &= False

    if text != format_ignore_reasons(ignore_reasons):
        print(f"ERROR: {IGNORE_REASONS_JSON} is not formatted. Run this script with --update.")
        success &= False

    return success


def update():
    """
    Add VTK_MARSHAL(AUTO|MANUAL) macro to header files listed in `VTK_MARSHAL(AUTO|MANUAL).txt`
    Also adds a line that includes `vtkWrappingHints.h` if not already included.
    """
    for marshal_file, macro_regex in zip([MARSHALAUTO_TXT, MARSHALMANUAL_TXT], MARSHAL_HINT_REGEXES):
        with open(marshal_file, 'r', encoding='utf8') as f:
            lines = f.read().splitlines()
            for line_num, line in enumerate(lines, start=1):
                if not is_valid_line(line, line_num, marshal_file):
                    return False
                parts = line.split('/')
                module_dir = VTK_DIR.joinpath(*parts[0:-1])
                header = module_dir.joinpath(parts[-1])
                module_dirs.add(module_dir)
                headers[marshal_file].add(header)

                # Skip files that already have the marshal hint macro
                existing_macro_line_match = find_matching_line(
                    header, macro_regex)
                class_name = pathlib.Path(parts[-1]).stem
                export_regex = rf"^(class\s+|)(VTK.*_EXPORT)(\s+VTK_MARSHAL(AUTO|MANUAL))?\s+{re.escape(class_name)}\b"
                module_export_line_match = find_matching_line(
                    header, export_regex)
                if module_export_line_match is None:
                    print(
                        f"WARNING: {header} does not have an exported class. Skipping...")
                    continue
                has_exported_class = module_export_line_match is not None
                if has_exported_class and existing_macro_line_match is not None:
                    continue
                else:
                    module_header_line_match = find_matching_line(
                        header, MODULE_HEADER_REGEX)
                    if has_exported_class and module_header_line_match is not None:
                        # Replaces the target strings in memory
                        new_lines = []
                        with open(header, 'r', encoding='utf8') as f:
                            new_lines.extend(f.readlines())
                            # Replaces "class VTK*_EXPORT ..." with "class VTK*_EXPORT VTK_MARSHAL(AUTO|MANUAL) ..."
                            export_line_num, export_text_match = module_export_line_match
                            export_line_text = new_lines[export_line_num - 1]
                            # Remove existing macro
                            export_line_text = export_line_text.replace(
                                MARSHAL_HINT_REGEXES[0] + " ", "").replace(MARSHAL_HINT_REGEXES[1] + " ", "")
                            target = export_text_match.group(2)
                            replacement = f"{target} {marshal_file.stem}"
                            new_lines[export_line_num - 1] = export_line_text.replace(
                                target, replacement)
                            # Includes vtkWrappingHints.h below the include of the vtk*Module.h
                            wrap_hint_header_line_match = find_matching_line(
                                header, WRAPHINT_HEADER_REGEX)
                            # Remove existing line
                            if wrap_hint_header_line_match is not None:
                                dst_line = wrap_hint_header_line_match[0] - 1
                                new_lines[dst_line] = f'#include "vtkWrappingHints.h" // For {marshal_file.stem}\n'
                            else:
                                new_lines.insert(
                                    module_header_line_match[0], f'#include "vtkWrappingHints.h" // For {marshal_file.stem}\n')
                        # Writes the final result to the file
                        if len(new_lines):
                            with open(header, 'w', encoding='utf8') as f:
                                print(
                                    f'Write {marshal_file.stem} in {header}')
                                f.writelines(new_lines)

    # remove marshal macro for headers in `ignore.txt`
    for ignored_header in headers[IGNORE_TXT]:
        # Replaces the target strings in memory
        new_lines = []
        with open(ignored_header, 'r', encoding='utf8') as f:
            existing_macro_line_match = find_matching_line(
                ignored_header, MARSHAL_HINT_REGEX)
            wrap_hint_header_line_match = find_matching_line(
                ignored_header, WRAPHINT_HEADER_REGEX)
            class_name = ignored_header.stem
            export_regex = rf"^(class\s+|)VTK.*_EXPORT(\s+VTK_MARSHAL(AUTO|MANUAL))?\s+{re.escape(class_name)}\b"
            module_export_line_match = find_matching_line(
                ignored_header, export_regex)
            if module_export_line_match is None:
                print(
                    f"INFO: {ignored_header} does not have an exported class. Skipping...")
                continue
            has_exported_class = module_export_line_match is not None
            # Replaces "class VTK*_EXPORT VTK_MARSHAL(AUTO|MANUAL) ..." with "class VTK*_EXPORT ..."
            if has_exported_class and existing_macro_line_match is not None:
                new_lines.extend(f.readlines())
                export_line_num, export_text_match = module_export_line_match
                export_line_text = new_lines[export_line_num - 1]
                target = existing_macro_line_match[1].group()
                new_lines[export_line_num - 1] = export_line_text.replace(
                    target, '')
            # Removes vtkWrappingHints.h below the include of the vtk*Module.h
            if has_exported_class and existing_macro_line_match is not None and wrap_hint_header_line_match is not None:
                if not len(new_lines):
                    new_lines.extend(f.readlines())
                wrappings_hints_line = new_lines[wrap_hint_header_line_match[0] - 1]
                new_lines.remove(wrappings_hints_line)
        # Writes the final result to the file
        if len(new_lines):
            with open(ignored_header, 'w', encoding='utf8') as f:
                print(
                    f'Remove marshal macro in {ignored_header}')
                f.writelines(new_lines)

    # Adds all headers not found in `VTK_MARSHAL(AUTO|MANUAL).txt`
    # into `ignore.txt`
    ignore_files = []
    for module_dir in module_dirs:
        filenames = os.listdir(module_dir)
        for filename in filenames:
            filepath = module_dir.joinpath(filename)
            if not filename.endswith(".h"):
                continue
            if filepath not in headers[MARSHALAUTO_TXT] and filepath not in headers[MARSHALMANUAL_TXT]:
                line = '/'.join(filepath.relative_to(VTK_DIR).parts)
                ignore_files.append(line)

    with open(IGNORE_TXT, 'w', encoding='utf8') as f:
        ignore_files.sort()
        ignore_files.append('')
        f.write('\n'.join(ignore_files))

    # Drop reasons for headers that are no longer ignored, and rewrite the file in canonical form.
    if IGNORE_REASONS_JSON.exists():
        ignore_reasons = json.loads(IGNORE_REASONS_JSON.read_text(encoding='utf8'))
        ignore_reasons["headers"] = {
            line: entry for line, entry in ignore_reasons.get("headers", {}).items()
            if line in ignore_files}
        IGNORE_REASONS_JSON.write_text(format_ignore_reasons(ignore_reasons), encoding='utf8')

    return True


if __name__ == "__main__":

    parser = argparse.ArgumentParser(
        prog='marshal_macro_annotate_headers',
        description='Analyze and annotate headers for marshalling')
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("-t", "--test", action='store_true')
    group.add_argument("-u", "--update", action='store_true')
    args = parser.parse_args()

    # read ignored files
    with open(IGNORE_TXT, 'r', encoding='utf8') as f:
        lines = f.read().splitlines()
        for line_num, line in enumerate(lines, start=1):
            if not is_valid_line(line, line_num, IGNORE_TXT):
                exit(1)
            else:
                parts = line.split('/')
                module_dir = VTK_DIR.joinpath(*parts[0:-1])
                header = module_dir.joinpath(parts[-1])
                headers[IGNORE_TXT].add(header)

    if args.test:
        status_ok = get_status()
        if not check_ignore_reasons() or not status_ok:
            sys.exit(1)
    elif args.update and not update():
        sys.exit(1)

    print('OK')
