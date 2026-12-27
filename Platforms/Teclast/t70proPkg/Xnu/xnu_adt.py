# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read generated Apple device trees and check IOKit's interrupt references."""
import struct


def read_nodes(data):
    nodes = {}

    def read_node(offset, parent, depth):
        if depth >= 64 or len(data) - offset < 8:
            raise ValueError("Truncated or excessively nested ADT node")
        properties, children = struct.unpack_from("<II", data, offset)
        offset += 8
        attrs = {}
        for _ in range(properties):
            if len(data) - offset < 36:
                raise ValueError("Truncated ADT property")
            raw_name, size = struct.unpack_from("<32sI", data, offset)
            key = raw_name.split(b"\0", 1)[0].decode("ascii")
            offset += 36
            padded = (size + 3) & ~3
            if not key or key in attrs or len(data) - offset < padded:
                raise ValueError("Invalid ADT property extent or name")
            attrs[key] = data[offset:offset + size]
            offset += padded

        name = attrs.get("name", b"")
        if len(name) < 2 or not name.endswith(b"\0") or b"\0" in name[:-1] or b"/" in name:
            raise ValueError("Invalid ADT node name")
        path = parent + "/" + name[:-1].decode("ascii")
        if path in nodes:
            raise ValueError(f"Duplicate ADT node {path}")
        nodes[path] = attrs
        for _ in range(children):
            offset = read_node(offset, path, depth + 1)
        return offset

    if read_node(0, "", 0) != len(data):
        raise ValueError("Unparsed bytes at end of ADT")
    return nodes


def with_iokit_phandle(properties):
    """Expose the FDT handle under the key registered by IOKit."""
    values = dict(properties)
    if "#interrupt-cells" not in values or "phandle" not in values:
        return properties
    handle = values["phandle"]
    if len(handle) != 4 or handle in (bytes(4), b"\xff" * 4):
        raise ValueError("Invalid interrupt controller phandle")
    if "AAPL,phandle" in values:
        if values["AAPL,phandle"] != handle:
            raise ValueError("FDT and IOKit interrupt controller handles differ")
        return properties
    return [*properties, ("AAPL,phandle", handle)]


def interrupt_routes(data):
    nodes = read_nodes(data)
    providers = {}
    for path, attrs in nodes.items():
        if "#interrupt-cells" not in attrs or "AAPL,phandle" not in attrs:
            continue
        if len(attrs["AAPL,phandle"]) != 4 or len(attrs["#interrupt-cells"]) != 4:
            raise ValueError(f"{path}: invalid interrupt controller cells")
        handle, = struct.unpack("<I", attrs["AAPL,phandle"])
        cells, = struct.unpack("<I", attrs["#interrupt-cells"])
        if handle in (0, 0xffffffff) or not cells or handle in providers:
            raise ValueError(f"{path}: invalid or duplicate interrupt controller")
        providers[handle] = (path, cells)

    routes = {}
    for path, attrs in nodes.items():
        if "interrupts" not in attrs:
            continue
        raw = attrs["interrupts"]
        parents = attrs.get("interrupt-parent", b"")
        if not raw or len(raw) % 4 or not parents or len(parents) % 4:
            raise ValueError(f"{path}: malformed interrupt specifiers or parent references")
        handles = struct.unpack(f"<{len(parents) // 4}I", parents)
        if any(h not in providers for h in handles):
            raise ValueError(f"{path}: interrupt parent lacks a matching AAPL,phandle")
        index = offset = 0
        targets = []
        while offset < len(raw):
            controller, cells = providers[handles[index] if index < len(handles) else handles[0]]
            offset += cells * 4
            index += 1
            if controller not in targets:
                targets.append(controller)
        if offset != len(raw):
            raise ValueError(f"{path}: truncated interrupt specifier")
        routes[path] = {"controllers": targets, "specifier_count": index}
    return routes
