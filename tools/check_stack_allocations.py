#!/usr/bin/env python3
"""Find stack arrays in project code larger than a limit, from the ELF's DWARF.

Requires pyelftools. The ELF must contain DWARF debug information.
"""
import argparse
import sys
from pathlib import Path

from elftools.dwarf.descriptions import describe_form_class
from elftools.dwarf.locationlists import LocationEntry, LocationExpr, LocationParser
from elftools.elf.elffile import ELFFile

DW_OP_fbreg = 0x91
DW_OP_breg0, DW_OP_breg31 = 0x70, 0x8F
QUALIFIERS = {"DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type",
              "DW_TAG_restrict_type", "DW_TAG_atomic_type"}


def ref(die, name):
    """The DIE an attribute refers to, or None."""
    return die.get_DIE_from_attribute(name) if name in die.attributes else None


def origin(die):
    """An inlined or concrete DIE's abstract origin, followed to the end."""
    while "DW_AT_abstract_origin" in die.attributes:
        die = die.get_DIE_from_attribute("DW_AT_abstract_origin")
    return die


def type_size(die):
    """Byte size of a type DIE; None if it varies at run time (a VLA)."""
    while die is not None and die.tag in QUALIFIERS:
        die = ref(die, "DW_AT_type")
    if die is None:
        return 0
    if die.tag == "DW_TAG_array_type":
        element = type_size(ref(die, "DW_AT_type"))
        if element is None:
            return None
        count = 1
        for sub in die.iter_children():
            if sub.tag != "DW_TAG_subrange_type":
                continue
            if "DW_AT_count" in sub.attributes:
                bound = sub.attributes["DW_AT_count"]
                extra = 0
            elif "DW_AT_upper_bound" in sub.attributes:
                bound = sub.attributes["DW_AT_upper_bound"]
                extra = 1
            else:
                return None  # flexible or unknown bound
            if describe_form_class(bound.form) != "constant":
                return None  # bound computed at run time: a VLA
            count *= bound.value + extra
        return element * count
    size = die.attributes.get("DW_AT_byte_size")
    if size is None:
        return 0
    return size.value if describe_form_class(size.form) == "constant" else None


def on_stack(die, parser, version):
    """True if the variable lives in its function's frame.

    LocationParser decides by the unit's DWARF version whether the attribute is
    an inline expression or a location list (DW_FORM_sec_offset, or data4/8 in
    DWARF 2-3), so both reach the frame check below."""
    attr = die.attributes.get("DW_AT_location")
    if attr is None or not LocationParser.attribute_has_location(attr, version):
        return False
    location = parser.parse_from_attribute(attr, version, die=die)
    if isinstance(location, LocationExpr):
        exprs = [location.loc_expr]
    else:
        exprs = [entry.loc_expr for entry in location if isinstance(entry, LocationEntry)]
    return any(expr and (expr[0] == DW_OP_fbreg or DW_OP_breg0 <= expr[0] <= DW_OP_breg31)
               for expr in exprs)


def function_of(die):
    """Name of the outermost function a variable sits in (the one whose stack it uses)."""
    name = None
    parent = die.get_parent()
    while parent is not None:
        if parent.tag == "DW_TAG_subprogram":
            declaration = parent
            seen = set()
            attr = None
            while declaration is not None and declaration.offset not in seen:
                seen.add(declaration.offset)
                attr = declaration.attributes.get("DW_AT_name")
                if attr:
                    break
                declaration = (ref(declaration, "DW_AT_abstract_origin") or
                               ref(declaration, "DW_AT_specification"))
            name = attr.value.decode() if attr else name
        parent = parent.get_parent()
    return name or "?"


def arrays_in_type(die, name, seen=frozenset()):
    """Yield inline arrays, without following pointers or recursive types."""
    while die is not None and die.tag in QUALIFIERS:
        die = ref(die, "DW_AT_type")
    if die is None or die.offset in seen:
        return
    if die.tag == "DW_TAG_array_type":
        size = type_size(die)
        if size is not None:
            yield name, size
    elif die.tag in {"DW_TAG_structure_type", "DW_TAG_class_type", "DW_TAG_union_type"}:
        for member in die.iter_children():
            if member.tag != "DW_TAG_member" or (die.tag != "DW_TAG_union_type" and
                                                "DW_AT_data_member_location" not in member.attributes):
                continue
            attr = member.attributes.get("DW_AT_name")
            member_name = attr.value.decode() if attr else "<anonymous>"
            yield from arrays_in_type(ref(member, "DW_AT_type"), f"{name}.{member_name}",
                                      seen | {die.offset})


def scan(elf_path):
    with open(elf_path, "rb") as stream:
        elf = ELFFile(stream)
        if not elf.has_dwarf_info() or not elf.get_section_by_name(".debug_info"):
            raise ValueError("ELF has no DWARF debug information")
        dwarf = elf.get_dwarf_info()
        parser = LocationParser(dwarf.location_lists())
        scanned = False
        for cu in dwarf.iter_CUs():
            top = cu.get_top_DIE()
            source = top.attributes.get("DW_AT_name")
            source = source.value.decode() if source else ""
            # ESP-IDF can emit absolute paths or paths relative to the project root.
            parts = Path(source).parts
            if not ("main" in parts or ("components" in parts and
                    any(part in {"utils", "filtering"} for part in parts))):
                continue
            scanned = True
            for die in cu.iter_DIEs():
                if die.tag not in ("DW_TAG_variable", "DW_TAG_formal_parameter"):
                    continue
                if not on_stack(die, parser, cu["version"]):
                    continue
                decl = origin(die)
                name = decl.attributes.get("DW_AT_name")
                name = name.value.decode() if name else "?"
                for array_name, size in arrays_in_type(ref(decl, "DW_AT_type"), name):
                    yield Path(source).name, function_of(die), array_name, size
        if not scanned:
            raise ValueError("ELF has no debug information for project code")


def main():
    parser = argparse.ArgumentParser(description="Find large stack buffers in project code")
    parser.add_argument("elf")
    parser.add_argument("--limit", type=int, default=512)
    args = parser.parse_args()
    found = sorted(set(scan(args.elf)), key=lambda item: (-item[3], item[:3]))
    print("Largest stack buffers in project code (up to five):")
    if not found:
        print("  None found")
    for source, function, variable, size in found[:5]:
        print(f"{source}: {function}:{variable}: {size} bytes on stack")
    offenders = [item for item in found if item[3] > args.limit]
    if offenders:
        print(f"Stack buffers over {args.limit} bytes:")
        for source, function, variable, size in offenders:
            print(f"{source}: {function}:{variable}: {size} bytes on stack")
        return 1
    print(f"No stack buffers over {args.limit} bytes found in project code")
    return 0


if __name__ == "__main__":
    sys.exit(main())
