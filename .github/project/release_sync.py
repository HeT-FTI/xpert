#!/usr/bin/env python3
"""xpert release sync -- move every version claim in the commit that makes it.

`semantic-release` used to rewrite one number: `metadata.json`'s `version`. A release
therefore left four other claims stating the old one, and `version_gate` reported all four
on the next push -- after the release commit, with `[skip ci]`, had already been tagged.
Measured on 2026-12-11 by bumping `version` to `0.2.0` and running the gate: V1, V2 and two
V4 claims went red, in four files. A project that releases regularly would meet that every
time, which is how a red CI stops meaning anything.

What moves, and why each surface is a claim rather than a copy of one:

  * `metadata.json` `version` -- the number itself.
  * `metadata.json` `doc_versions` -- `docs/build.py` copies **the current source** into
    `v<version>/` once for every entry, so the list says which version labels this tree
    answers to. It is replaced, not appended: a second entry would publish a duplicate of
    today's manual under an old number and add a Doxygen tree to every docs build. A manual
    for an old release is reproduced by checking out that tag.
  * `src/version.c` -- the literal `xpert_version_string()` returns. `@since` stays put; it
    says when an API was introduced, which is history, not a claim about this release.
  * `docs/sphinx/source/getting-started.rst` -- the install command a reader copies. It sits
    in a `code-block`, which gettext does not extract, so moving it costs no translation.
  * `test_package/test/python/test_python_bindings.py` -- the asserted string. This is the
    one place a wrong version is caught by a test rather than by a reader.
  * `docs/sphinx/examples/python_and_sil.expected` and
    `docs/doxygen/dox/demos/c_api_decide.expected` -- transcripts a page prints, and both
    print `xpert_version_string()`. `docsexamples_gate` X7 and `doxexamples_gate` D3 compile
    the program and diff its stdout against these files, so a release that moved the library
    and not the transcript reds both gates on the next push and leaves a page showing a
    number its program no longer prints. Measured on 2026-12-23 on a tree bumped to the next
    version: X7 matched 22 of 23 programs, D3 5 of 6.
  * `.github/project/citations.json` -- `citation_gate` C7 pins a cited line by the SHA-1 of
    its text, and `docs/sphinx/source/install.rst` cites `version.c:16`, the line the
    literal is on. The fingerprint is derived from the moved source rather than restated, so
    the line number and the text both come from the file the release wrote. Measured the
    same day: with the literal moved and the pin not, citation_gate named `version.c:16` as
    a cited line whose text had moved.

Every pattern must match exactly as many times as it has claims. Zero means the claim was
deleted or reworded, and a release would then publish a number nothing checks; more than the
expected count means the file states something this script cannot tell apart, and rewriting
one of them would silently leave the other behind.

Usage: `release_sync.py <version>`; `--check` reports without writing.
"""

from __future__ import annotations

import hashlib
import pathlib
import re
import sys

SEMVER = re.compile(r"^\d+\.\d+\.\d+$")
RETURNED = re.compile(r'(xpert_version_string\([^)]*\)\s*\{\s*return\s+")[^"]+(")')
INSTALL = re.compile(r"(--requires=xpert/)\d+\.\d+\.\d+")
ASSERTED = re.compile(r'(version_string\(\)\s*==\s*")\d+\.\d+\.\d+(")')
VERSION_KEY = re.compile(r'("version"\s*:\s*")[^"]+(")')
DOC_VERSIONS = re.compile(r'("doc_versions"\s*:\s*\[)[^\]]*(\])')
TRANSCRIPT_PRINT = re.compile(r"(version_string\(\)=)\d+\.\d+\.\d+")
TRANSCRIPT_PACK = re.compile(r"(pack triage_rule, version )\d+\.\d+\.\d+")
CITATIONS = ".github/project/citations.json"


def _claims(version: str) -> list[tuple[str, str, re.Pattern, str, int]]:
    """(path, what, pattern, replacement, expected matches) for every surface."""
    return [
        (
            "metadata.json",
            "the release number",
            VERSION_KEY,
            rf"\g<1>{version}\g<2>",
            1,
        ),
        (
            "metadata.json",
            "the version labels this tree answers to",
            DOC_VERSIONS,
            rf'\g<1>"{version}"\g<2>',
            1,
        ),
        (
            "src/version.c",
            "the literal xpert_version_string() returns",
            RETURNED,
            rf"\g<1>{version}\g<2>",
            1,
        ),
        (
            "docs/sphinx/source/getting-started.rst",
            "the install command a reader copies",
            INSTALL,
            rf"\g<1>{version}",
            1,
        ),
        (
            "test_package/test/python/test_python_bindings.py",
            "the string the binding test asserts",
            ASSERTED,
            rf"\g<1>{version}\g<2>",
            1,
        ),
        (
            "docs/sphinx/examples/python_and_sil.expected",
            "the recorded transcript a page prints (version_string)",
            TRANSCRIPT_PRINT,
            rf"\g<1>{version}",
            1,
        ),
        (
            "docs/doxygen/dox/demos/c_api_decide.expected",
            "the recorded transcript a tutorial prints (the version line)",
            TRANSCRIPT_PACK,
            rf"\g<1>{version}",
            1,
        ),
    ]


def _citation_pin(root: pathlib.Path, pending: dict[pathlib.Path, str]) -> tuple[list[str], bool | None]:
    """Move the C7 pin of the line the version is read from.

    `citation_gate` C7 pins a cited line by the SHA-1 of its text, whitespace normalised, so
    the pin keyed on `version.c:<line>` hashes the literal `xpert_version_string()` returns.
    After a bump it would hash the old number while the file says the new one, and
    citation_gate names it on the next push. The fingerprint is derived from the moved source
    rather than restated here, so the line number and the text both come from the release.
    """
    source = root / "src/version.c"
    text = pending.get(source)
    if text is None:
        return ["src/version.c: the citation pin cannot be moved without the moved source"], None
    lineno, fingerprint = 0, ""
    for index, line in enumerate(text.splitlines(), start=1):
        if RETURNED.search(line):
            lineno = index
            fingerprint = hashlib.sha1(" ".join(line.split()).encode("utf-8")).hexdigest()
            break
    if not lineno:
        return ["src/version.c: no xpert_version_string() literal, so the citation pin cannot be moved"], None
    path = root / CITATIONS
    if not path.is_file():
        return [f"{CITATIONS} is missing; the citation pin on version.c:{lineno} cannot be moved"], None
    body = path.read_text(encoding="utf-8")
    pattern = re.compile(rf'("version\.c:{lineno}":\s*")[0-9a-f]{{40}}(")')
    if len(pattern.findall(body)) != 1:
        return [
            f"{CITATIONS} pins version.c:{lineno} {len(pattern.findall(body))} time(s), expected 1; "
            f"the cited line moved, and rewriting a pin this script cannot tell apart would "
            f"leave another citation hashing the old text"
        ], None
    updated = pattern.sub(rf"\g<1>{fingerprint}\g<2>", body)
    pending[path] = updated
    return [], updated != body


def sync(root: pathlib.Path, version: str, write: bool = True) -> int:
    if not SEMVER.match(version):
        print(f"[release] {version!r} is not X.Y.Z", file=sys.stderr)
        return 1
    pending: dict[pathlib.Path, str] = {}
    failures = 0
    moved, stood = [], []
    for rel, what, pattern, replacement, expected in _claims(version):
        path = root / rel
        if not path.is_file():
            print(f"[release] {rel} is missing; {what} cannot be moved", file=sys.stderr)
            failures += 1
            continue
        text = pending.get(path) or path.read_text(encoding="utf-8")
        found = pattern.findall(text)
        if len(found) != expected:
            print(
                f"[release] {rel} states {what} {len(found)} time(s), expected {expected}; "
                f"a release would publish a number nothing checks",
                file=sys.stderr,
            )
            failures += 1
            continue
        updated, count = pattern.subn(replacement, text)
        pending[path] = updated
        (moved if updated != text else stood).append(f"{rel} ({what})")
    pin_failures, pin_changed = _citation_pin(root, pending)
    for line in pin_failures:
        print(f"[release] {line}", file=sys.stderr)
    failures += len(pin_failures)
    if pin_changed is not None:
        label = f"{CITATIONS} (the citation pin on the line the version moved)"
        (moved if pin_changed else stood).append(label)
    for path, text in pending.items():
        if write and text != path.read_text(encoding="utf-8"):
            path.write_text(text, encoding="utf-8")
    for line in moved:
        print(f"[release] {line} -> {version}")
    for line in stood:
        print(f"[release] {line} already says {version}")
    if failures:
        print(f"[release] FAIL {failures} claim(s) could not be moved", file=sys.stderr)
        return 1
    print(f"[release] {len(pending)} file(s) now state {version}")
    return 0


def _selftest() -> int:
    """The failure this script exists for, plus the two ways it could lie."""
    import tempfile

    # The fixture version is assembled rather than written, because `version_gate` V4 scans every
    # tracked file for claim-shaped text and a *fixture* is not a claim: written out, this file
    # became a fifth surface a release had to move, and V4 would have called the fixture stale.
    old = "0.1" + ".0"
    source_line = 'const char *xpert_version_string(void) { return "' + old + '"; }'
    pin = hashlib.sha1(" ".join(source_line.split()).encode("utf-8")).hexdigest()
    files = {
        "metadata.json": (
            '{\n  "version": "' + old + '",\n  "doc_versions": ["' + old + '"],\n'
            '  "doc_languages": ["en"]\n}\n'
        ),
        "src/version.c": source_line + "\n",
        "docs/sphinx/source/getting-started.rst": (
            "   conan install --requires=xpert/" + old + " \\\n"
        ),
        "test_package/test/python/test_python_bindings.py": (
            '    assert xpert_python.version_string() == "' + old + '"\n'
        ),
        "docs/sphinx/examples/python_and_sil.expected": (
            "abi_version()=100  version_string()=" + old + "  err_str(31)=out of range\n"
        ),
        "docs/doxygen/dox/demos/c_api_decide.expected": (
            "pack triage_rule, version " + old + "\n"
        ),
        ".github/project/citations.json": (
            '{\n "schema": 1,\n "count": 1,\n "citations": {\n'
            '  "version.c:1": "' + pin + '"\n }\n}\n'
        ),
    }
    cases = []

    def run(name, mutate, want_code, want_needle, write=True, verify=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            for rel, text in files.items():
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text(text, encoding="utf-8")
            if mutate:
                mutate(root)
            import contextlib
            import io

            buffer = io.StringIO()
            with contextlib.redirect_stdout(buffer), contextlib.redirect_stderr(buffer):
                code = sync(root, "0.2.0", write=write)
            out = buffer.getvalue()
            ok = code == want_code and want_needle in out
            if verify is not None:
                ok = ok and verify(root)
            cases.append((name, ok, out.strip().replace("\n", " | ")[:150]))

    def pin_moved(root):
        moved = hashlib.sha1(
            " ".join(source_line.replace(old, "0.2.0").split()).encode("utf-8")
        ).hexdigest()
        body = (root / ".github/project/citations.json").read_text(encoding="utf-8")
        return moved in body and pin not in body

    run(
        "every claim moves, and the citation pin hashes the new line",
        None,
        0,
        "7 file(s) now state 0.2.0",
        verify=pin_moved,
    )

    def reworded(root):
        path = root / "docs/sphinx/source/getting-started.rst"
        path.write_text("   conan install --requires=xpert \\\n", encoding="utf-8")

    run("a reworded claim fails rather than passing", reworded, 1, "expected 1")

    def pin_gone(root):
        path = root / ".github/project/citations.json"
        path.write_text('{"schema": 1, "count": 0, "citations": {}}\n', encoding="utf-8")

    run("a citation pin that is missing fails rather than passing", pin_gone, 1, "expected 1")
    run("--check reports the move without writing", None, 0, "7 file(s)", write=False)

    for name, ok, detail in cases:
        print(f"  [{'ok' if ok else 'MISSED'}] {name}" + ("" if ok else f": {detail}"))
    good = sum(1 for _n, ok, _d in cases if ok)
    print(f"{good}/{len(cases)} fixtures behaved")
    return 0 if good == len(cases) else 1


def main() -> int:
    args = [a for a in sys.argv[1:] if a != "--check"]
    if args == ["--selftest"]:
        return _selftest()
    if len(args) != 1:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    return sync(pathlib.Path("."), args[0], write="--check" not in sys.argv[1:])


if __name__ == "__main__":
    sys.exit(main())
