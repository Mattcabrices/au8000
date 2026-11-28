"""Collect local quoted-include dependencies using unambiguous project paths."""
import hashlib
import re
from pathlib import Path

_INCLUDE = re.compile(rb'^\s*#include\s+"([^"]+)"', re.MULTILINE)


def source_hashes(entry, project_root):
    root = Path(project_root).resolve()
    pending, found = [Path(entry).resolve()], {}
    while pending:
        path = pending.pop()
        try:
            name = path.relative_to(root).as_posix()
        except ValueError as exc:
            raise ValueError("source dependency escapes project: " + str(path)) from exc
        if name in found:
            continue
        content = path.read_bytes()
        found[name] = hashlib.sha256(content).hexdigest()
        for include in _INCLUDE.findall(content):
            dependency = (path.parent / include.decode("utf-8")).resolve()
            # System/include-path dependencies are not resolved here. All quoted
            # project headers in this application must resolve beside their source.
            if not dependency.is_file():
                raise FileNotFoundError("unresolved quoted include in " + name + ": " +
                                        include.decode("utf-8"))
            pending.append(dependency)
    return dict(sorted(found.items()))
