"""Read PE/PDB identities; matching symbols are a prerequisite, not proof of SDK ABI compatibility."""
import argparse
import json
from pathlib import Path
import struct
import uuid


def codeview_identity(path):
    data = path.read_bytes()
    if data[:2] != b"MZ":
        raise ValueError("not a PE image")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("invalid PE signature")
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directory = optional + (112 if magic == 0x20B else 96)
    debug_rva, debug_size = struct.unpack_from("<II", data, directory + 6 * 8)

    def file_offset(rva):
        for index in range(sections):
            section = optional + optional_size + index * 40
            virtual_size, virtual_address, raw_size, raw = struct.unpack_from("<4I", data, section + 8)
            if virtual_address <= rva < virtual_address + max(raw_size, virtual_size):
                return raw + rva - virtual_address
        raise ValueError("debug RVA is outside sections")

    start = file_offset(debug_rva)
    for offset in range(start, start + debug_size, 28):
        kind, size, _, raw = struct.unpack_from("<4I", data, offset + 12)
        if kind != 2 or size < 24 or data[raw:raw + 4] != b"RSDS":
            continue
        guid = str(uuid.UUID(bytes_le=data[raw + 4:raw + 20]))
        age = struct.unpack_from("<I", data, raw + 20)[0]
        name = data[raw + 24:raw + size].split(b"\0", 1)[0].decode("utf-8", errors="replace")
        return {"guid": guid, "age": age, "embedded_pdb_path": name}
    raise ValueError("no RSDS debug identity")


def pdb_identity(path):
    with path.open("rb") as stream:
        head = stream.read(56)
        if not head.startswith(b"Microsoft C/C++ MSF 7.00"):
            raise ValueError("unsupported PDB format")
        block_size, _, blocks, directory_size, _, block_map = struct.unpack_from("<6I", head, 32)
        if block_size not in (512, 1024, 2048, 4096, 8192) or directory_size > 64 * 1024 * 1024:
            raise ValueError("invalid PDB directory size")
        directory_count = (directory_size + block_size - 1) // block_size
        stream.seek(block_map * block_size)
        directory_blocks = struct.unpack("<" + "I" * directory_count, stream.read(directory_count * 4))
        directory = bytearray()
        for block in directory_blocks:
            if block >= blocks:
                raise ValueError("PDB directory block out of bounds")
            stream.seek(block * block_size)
            directory += stream.read(block_size)
        count = struct.unpack_from("<I", directory)[0]
        if count > 1000000:
            raise ValueError("invalid PDB stream count")
        sizes = struct.unpack_from("<" + "I" * count, directory, 4)
        cursor = 4 + 4 * count
        for index, size in enumerate(sizes):
            block_count = 0 if size == 0xFFFFFFFF else (size + block_size - 1) // block_size
            if index == 1:
                if size < 28 or not block_count:
                    raise ValueError("missing PDB information stream")
                block = struct.unpack_from("<I", directory, cursor)[0]
                if block >= blocks:
                    raise ValueError("PDB information block out of bounds")
                stream.seek(block * block_size)
                info = stream.read(28)
                _, _, age = struct.unpack_from("<3I", info)
                return {"guid": str(uuid.UUID(bytes_le=info[12:28])), "age": age}
            cursor += block_count * 4
    raise ValueError("missing PDB information")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--client", type=Path, default=Path("G:/HD/sword3-products/client"))
    parser.add_argument("--pdb", type=Path)
    args = parser.parse_args()
    dll = args.client / "bin64/KG3DEngineDX11EX64.dll"
    pdb = args.pdb or args.client / "DebugFiles/bin64/KG3DEngineDX11EX64.pdb"
    result = {"dll": str(dll), "pdb": str(pdb)}
    try:
        result["dll_identity"] = codeview_identity(dll)
        result["pdb_identity"] = pdb_identity(pdb)
        result["pdb_matches_dll"] = all(result["dll_identity"][key] == result["pdb_identity"][key]
                                           for key in ("guid", "age"))
        result["sdk_abi_verified"] = False
    except (OSError, ValueError, struct.error) as error:
        result["error"] = str(error)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result.get("pdb_matches_dll") else 1


if __name__ == "__main__":
    raise SystemExit(main())
