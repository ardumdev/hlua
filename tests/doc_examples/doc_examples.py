#!/usr/bin/env python3
"""Compile and run every complete example program in doc/hlua/ and compare its output with the
doc's "Output" block, so the docs can't rot.

A complete program is a c block with 'int main', a rust block with 'fn main', or a csharp block
that starts with 'using' and makes a LuaWorld (top-level statements). Its expected output is the next fenced block when
that is a text block introduced by prose containing "Output"; "exit code N" there sets the exit code.

A line "**Test:** `doc_example_<lang>_<what>`" directly above the block names the example (its ctest name).
A complete program without that label is an error (file:line). Names are unique across all languages.

  doc_examples.py extract c ROOT OUT        write OUT/<name>.c (+ .out/.code), for CMake to build
  doc_examples.py list rust|csharp ROOT     print the example names, one per line
  doc_examples.py check OUT NAME CMD...     run one built example and compare
  doc_examples.py rust ROOT WORK            build all Rust examples (expectations in WORK/expect)
  doc_examples.py csharp ROOT WORK NATIVE   build all C# examples into WORK/out/<name> (expectations in WORK/expect)
"""
import pathlib, re, shutil, subprocess, sys

FENCE = re.compile(r"^\x60\x60\x60(\w*)\s*$")
COMPLETE = {
    "c": lambda code: re.search(r"^int main\s*\(", code, re.M) is not None,
    "rust": lambda code: "fn main" in code,
    "csharp": lambda code: code.lstrip().startswith("using ") and "new LuaWorld(" in code,
}
# a function definition at the start of a line (not an if/for/while statement of a snippet)
DEFINITION = re.compile(r"^(?!(?:if|for|while|switch|else|do|return)\b)[A-Za-z_][^;{}#]*\)\s*\{|^static\b[^;{}#]*=", re.M)
# a C snippet (a labeled block without main) runs inside this, after the page's **Setup:** block
WRAP = "\nstatic void docex_example(void) {\n%s}\n\nint main(void) {\n  docex_begin();\n  docex_example();\n  docex_end();\n  return 0;\n}\n"
LABEL = re.compile(r"^\*\*Test:\*\* `(doc_example_(c|rust|csharp)_[a-z0-9_]+)`\s*$")


def last_line(prose):
    return ([l for l in prose.splitlines() if l.strip()] or [""])[-1]


def label(md, prose, lang):
    """The name from a **Test:** line ending the prose directly above a block, or None."""
    last = last_line(prose)
    if not last.startswith("**Test:**"):
        return None
    m = LABEL.match(last)
    if not m:
        raise ValueError(f"{md}: malformed label {last!r}")
    if m.group(2) != lang:
        raise ValueError(f"{md}: label {m.group(1)} is above a {lang} block")
    return m.group(1)


def examples(root, lang):
    """[(name, code, expected_output_or_None, exit_code)] for doc/hlua (Unity code needs Unity)."""
    docs = pathlib.Path(root, "doc", "hlua")
    found, where = [], {}
    for md in sorted(docs.rglob("*.md")):
        if "unity" in md.relative_to(docs).parts:
            continue
        lines = md.read_text(encoding="utf-8").splitlines()
        blocks, starts, i = [], [], 0  # (lang, body, prose before it); the line each block starts on
        prose = []
        while i < len(lines):
            m = FENCE.match(lines[i])
            if not m:
                prose.append(lines[i]); i += 1; continue
            j = i + 1
            while j < len(lines) and not lines[j].startswith("\x60\x60\x60"):
                j += 1
            blocks.append((m.group(1), "\n".join(lines[i + 1:j]) + "\n", "\n".join(prose)))
            starts.append(i + 1)
            prose, i = [], j + 1
        stem = re.sub(r"\W", "_", str(md.relative_to(docs).with_suffix("")))

        def add(name, body, k, mine, line):  # k: the last block of the example; its Output block follows
            want, code = None, 0
            if k + 1 < len(blocks) and blocks[k + 1][0] == "text" and "output" in blocks[k + 1][2].lower():
                want = blocks[k + 1][1]
                m = re.search(r"exit code (\d+)", blocks[k + 1][2])
                code = int(m.group(1)) if m else 0
            if not name:
                raise ValueError(f"{md}:{line}: this {blocks[k][0]} example has no **Test:** `doc_example_...` label directly above it")
            if name in where:
                raise ValueError(f"duplicate doc example name {name} in {where[name]} and {md}")
            where[name] = md
            if blocks[k][0] == lang:
                found.append((name, body, want, code, mine))

        spans, snippets = set(), []  # blocks inside complete C programs; other c blocks
        files = {}  # a lua block of "-- path.lua" sections holds the files the next program reads
        for k, (bl, body, _) in enumerate(blocks):
            if bl == "lua" and re.match(r"-- \S+\.lua\n", body):
                files = dict(re.findall(r"^-- (\S+\.lua)\n(.*?)(?=^-- \S+\.lua\n|\Z)", body, re.M | re.S))
                continue
            if bl == "c" and not COMPLETE["c"](body):
                snippets.append(k)  # a snippet only if no program stitches it in, known after this loop
                continue
            if bl not in COMPLETE or not COMPLETE[bl](body):
                continue
            mine, files = files, {}
            last = k
            if bl == "c":  # a program taught step by step: earlier blocks up to its #include, later ones until } closes main
                first = k
                name = label(md, blocks[k][2], bl)
                while "#include" not in body and first > 0 and blocks[first - 1][0] == "c":
                    first -= 1
                    body = blocks[first][1] + body
                    name = name or label(md, blocks[first][2], bl)
                while body.count("{") > body.count("}") and last + 1 < len(blocks) and blocks[last + 1][0] == "c":
                    last += 1
                    body += blocks[last][1]
                    name = name or label(md, blocks[last][2], bl)
                spans.update(range(first, last + 1))
            else:
                name = label(md, blocks[k][2], bl)
                first = k
            add(name, body, last, mine, starts[first])
        # labeled snippet = page setup + the function definitions since the previous labeled block + WRAP
        setups = [k for k, (bl, _, p) in enumerate(blocks) if bl == "c" and last_line(p).startswith("**Setup:**")]
        if len(setups) > 1:
            raise ValueError(f"{md}: {len(setups)} **Setup:** c blocks; a page may have only one")
        setup = setups[0] if setups else None
        defs = ""
        for k in snippets:
            if k in spans or k == setup:
                continue
            name = label(md, blocks[k][2], "c")
            if not name:
                defs = defs + blocks[k][1] if DEFINITION.search(blocks[k][1]) else ""  # only for the next snippet
                continue
            if setup is None:
                raise ValueError(f"{md}: {name} is a snippet (no int main) but the page has no **Setup:** c block")
            add(name, blocks[setup][1] + defs + WRAP % blocks[k][1], k, {}, starts[k])
            defs = ""
    return found


def norm(s):
    return "\n".join(l.rstrip() for l in s.replace("\r\n", "\n").split("\n")).strip("\n")


def compare(name, cmd, want, code, files, scratch):
    """'' when the run matches, else a description of the mismatch. Runs in 'scratch' with 'files'."""
    scratch = pathlib.Path(scratch, name)
    shutil.rmtree(scratch, ignore_errors=True)
    for path, text in files.items():
        pathlib.Path(scratch, path).parent.mkdir(parents=True, exist_ok=True)
        pathlib.Path(scratch, path).write_text(text, encoding="utf-8")
    scratch.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(cmd, cwd=scratch, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
    got = r.stdout
    if want is not None and norm(got) != norm(want) and norm(r.stdout + r.stderr) == norm(want):
        got = r.stdout + r.stderr  # the example prints part of its output to stderr
    if r.returncode != code:
        return f"{name}: exit code {r.returncode}, doc says {code}\n{r.stdout}{r.stderr}"
    if want is not None and norm(got) != norm(want):
        return f"{name}: output differs\n--- doc\n{norm(want)}\n--- got\n{norm(got)}\n{r.stderr}"
    return ""


def finish(fails, total):
    for f in fails:
        print("FAIL " + f + "\n")
    print(f"{total - len(fails)} of {total} doc examples passed")
    return 1 if fails else 0


def write_expected(out, exs):
    """Fresh OUT/<name>.out, .code and <name>_files/ for 'check' to read."""
    out = pathlib.Path(out); out.mkdir(parents=True, exist_ok=True)
    for old in out.glob("*.*"):
        old.unlink()
    for old in out.glob("*/"):
        shutil.rmtree(old)
    for name, body, want, code, files in exs:
        for path, text in files.items():
            pathlib.Path(out, f"{name}_files", path).parent.mkdir(parents=True, exist_ok=True)
            pathlib.Path(out, f"{name}_files", path).write_text(text, encoding="utf-8")
        if want is not None:
            (out / f"{name}.out").write_text(want, encoding="utf-8")
        (out / f"{name}.code").write_text(str(code))


def run_c_extract(root, out):
    exs = examples(root, "c")
    write_expected(out, exs)
    for name, body, *_ in exs:
        pathlib.Path(out, f"{name}.c").write_text(body, encoding="utf-8")
    return 0


def run_check(out, name, cmd):
    out = pathlib.Path(out)
    want, fdir = out / f"{name}.out", out / f"{name}_files"
    files = {p.relative_to(fdir).as_posix(): p.read_text(encoding="utf-8") for p in fdir.rglob("*") if p.is_file()}
    err = compare(name, cmd, want.read_text(encoding="utf-8") if want.exists() else None,
                  int((out / f"{name}.code").read_text()), files, out / "run")
    return finish([err] if err else [], 1)


def run_rust(root, work):
    work = pathlib.Path(work).resolve(); bins = work / "src" / "bin"
    bins.mkdir(parents=True, exist_ok=True)
    for old in bins.glob("*.rs"):
        old.unlink()
    crate = pathlib.Path(root, "bindings", "rust", "hlua").resolve().as_posix()
    (work / "Cargo.toml").write_text(
        '[package]\nname = "hlua_doc_examples"\nversion = "0.0.0"\nedition = "2021"\npublish = false\n\n'
        f'[dependencies]\nhlua = {{ path = "{crate}" }}\n\n[workspace]\n', encoding="utf-8")
    exs = examples(root, "rust")
    write_expected(work / "expect", exs)
    for name, body, *_ in exs:
        (bins / f"{name}.rs").write_text("#![allow(unused)]\n" + body, encoding="utf-8")
    if subprocess.run(["cargo", "build", "--quiet", "--bins"], cwd=work).returncode:
        print("cargo build of the doc examples failed (see above)")
        return 1
    return 0


def csharp_csproj(proj, native):
    # no ImplicitUsings / global Hlua using: each example must carry its own usings
    return f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net8.0</TargetFramework>
    <Nullable>enable</Nullable>
  </PropertyGroup>
  <ItemGroup>
    <ProjectReference Include="{proj}" />
    <None Include="{native}" CopyToOutputDirectory="PreserveNewest" Link="%(Filename)%(Extension)" />
  </ItemGroup>
</Project>
"""


def run_csharp(root, work, native):
    work = pathlib.Path(work).resolve(); work.mkdir(parents=True, exist_ok=True)
    proj = pathlib.Path(root, "bindings", "dotnet", "Hlua", "Hlua.csproj").resolve()
    native = pathlib.Path(native).resolve()
    (work / "docex.csproj").write_text(csharp_csproj(proj, native), encoding="utf-8")
    exs, fails = examples(root, "csharp"), []
    write_expected(work / "expect", exs)
    first = True
    for name, body, *_ in exs:  # top-level statements: one program per build, each into out/<name>
        (work / "Program.cs").write_text(body, encoding="utf-8")
        extra = [] if first else ["--no-restore", "-p:BuildProjectReferences=false"]  # Hlua is built once
        b = subprocess.run(["dotnet", "build", "-c", "Release", "-nologo", "-v", "q", "-o", "bin"] + extra,
                           cwd=work, capture_output=True, text=True)
        first = False
        if b.returncode:
            fails.append(f"{name}: does not compile\n{b.stdout[-3000:]}")
        else:  # -o for each example would also move Hlua's output, so copy the build out instead
            shutil.copytree(work / "bin", work / "out" / name, dirs_exist_ok=True)
    return finish(fails, len(exs))


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:2] == ["extract", "c"]:
        sys.exit(run_c_extract(a[2], a[3]))
    if a[:1] == ["list"]:
        print("\n".join(e[0] for e in examples(a[2], a[1])))
        sys.exit(0)
    if a[:1] == ["check"]:
        sys.exit(run_check(a[1], a[2], a[3:]))
    if a[:1] == ["rust"]:
        sys.exit(run_rust(a[1], a[2]))
    if a[:1] == ["csharp"]:
        sys.exit(run_csharp(a[1], a[2], a[3]))
    sys.exit(__doc__)
