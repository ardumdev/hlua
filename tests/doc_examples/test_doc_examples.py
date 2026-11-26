import pathlib, shutil, subprocess, sys, tempfile, textwrap, unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import doc_examples  # noqa: E402

F = "\x60\x60\x60"
RUST = F + "rust\nfn main() { println!(\"hi\"); }\n" + F + "\n"
OUT = "Output:\n\n" + F + "text\nhi\n" + F + "\n"
SETUP = ("**Setup:** used by every C example on this page\n\n" + F + "c\n#include <stdio.h>\n"
         "static void docex_begin(void) {}\nstatic void docex_end(void) {}\n" + F + "\n\n")
TWICE = F + "c\nstatic int twice(int x) {\n  return 2 * x;\n}\n" + F + "\n\n"
SNIP_ONE = "**Test:** \x60doc_example_c_a_one\x60\n\n" + F + "c\nputs(\"one\");\n" + F + "\n\nOutput:\n\n" + F + "text\none\n" + F + "\n\n"
SNIP_TWO = ("**Test:** \x60doc_example_c_a_two\x60\n\n" + F + "c\nprintf(\"%d\\n\", twice(21));\nif (twice(1) == 2) return;\nputs(\"unreached\");\n" + F
            + "\n\nOutput:\n\n" + F + "text\n42\n" + F + "\n")



class Examples(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def page(self, rel, text):
        p = self.root / "doc" / "hlua" / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")

    def names(self, lang):
        return [e[0] for e in doc_examples.examples(self.root, lang)]

    def test_label_becomes_name(self):
        self.page("rust/a.md", "Intro.\n\n**Test:** \x60doc_example_rust_a_hello\x60\n\n" + RUST + OUT)
        self.assertEqual(self.names("rust"), ["doc_example_rust_a_hello"])

    def test_unlabeled_program_raises_with_file_and_line(self):
        self.page("rust/a.md", "Intro.\n\n" + RUST + OUT)
        with self.assertRaisesRegex(ValueError, r"a\.md:3: .*\*\*Test:\*\*"):
            self.names("rust")

    def test_unlabeled_csharp_program_raises(self):
        prog = F + "csharp\nusing Hlua;\nusing var w = new LuaWorld();\n" + F + "\n"
        self.page("dotnet/a.md", "Intro.\n\n" + prog)
        with self.assertRaisesRegex(ValueError, r"a\.md:3: .*\*\*Test:\*\*"):
            self.names("csharp")

    def test_csharp_project_has_no_implicit_usings(self):
        csproj = doc_examples.csharp_csproj("Hlua.csproj", "hlua.dll")
        self.assertNotIn("ImplicitUsings", csproj)
        self.assertNotIn("<Using ", csproj)

    def test_label_language_must_match_block(self):
        self.page("rust/a.md", "**Test:** \x60doc_example_c_a_hello\x60\n\n" + RUST)
        with self.assertRaisesRegex(ValueError, "doc_example_c_a_hello.*rust"):
            self.names("rust")

    def test_malformed_label_raises(self):
        self.page("rust/a.md", "**Test:** doc_example_rust_Bad-Name\n\n" + RUST)
        with self.assertRaisesRegex(ValueError, "malformed"):
            self.names("rust")

    def test_duplicate_name_raises_naming_both_files(self):
        lab = "**Test:** \x60doc_example_rust_same\x60\n\n" + RUST
        self.page("rust/a.md", lab)
        self.page("rust/b.md", lab)
        with self.assertRaisesRegex(ValueError, r"(?s)duplicate.*a\.md.*b\.md"):
            self.names("c")  # duplicates are an error whichever language is asked for

    def test_label_not_directly_above_does_not_count(self):
        self.page("rust/a.md", "**Test:** \x60doc_example_rust_a_far\x60\n\nAnother paragraph.\n\n" + RUST)
        with self.assertRaisesRegex(ValueError, r"a\.md:5: .*\*\*Test:\*\*"):
            self.names("rust")

    def test_label_on_any_stitched_c_block(self):
        inc = F + "c\n#include <stdio.h>\n" + F + "\n\n"
        start = F + "c\nint main(void) {\n    puts(\"hi\");\n" + F + "\n\n"
        end = F + "c\n    return 0;\n}\n" + F + "\n\n"
        self.page("c/a.md", "**Test:** \x60doc_example_c_a_first\x60\n\n" + inc + start + end + OUT)
        self.page("c/b.md", inc + start + "**Test:** \x60doc_example_c_b_last\x60\n\n" + end + OUT)
        self.assertEqual(self.names("c"), ["doc_example_c_a_first", "doc_example_c_b_last"])

    def test_list_mode_prints_names(self):
        self.page("rust/a.md", "**Test:** \x60doc_example_rust_a_one\x60\n\n" + RUST + "\n**Test:** \x60doc_example_rust_a_two\x60\n\n" + RUST)
        r = subprocess.run([sys.executable, str(HERE / "doc_examples.py"), "list", "rust", str(self.root)],
                           capture_output=True, text=True, check=True)
        self.assertEqual(r.stdout.split(), ["doc_example_rust_a_one", "doc_example_rust_a_two"])

    def test_snippet_wrapped_with_setup_and_its_own_definitions(self):
        untested = F + "c\nstatic int thrice(int x) {\n  return 3 * x;\n}\n" + F + "\n\n" + F + "c\nthrice(1);\n" + F + "\n\n"
        self.page("c/a.md", "Intro.\n\n" + SETUP + untested + SNIP_ONE + "A helper.\n\n" + TWICE + SNIP_TWO)
        exs = {e[0]: e for e in doc_examples.examples(self.root, "c")}
        self.assertEqual(sorted(exs), ["doc_example_c_a_one", "doc_example_c_a_two"])
        one, two = exs["doc_example_c_a_one"][1], exs["doc_example_c_a_two"][1]
        self.assertIn("#include <stdio.h>", one)
        self.assertNotIn("twice", one)
        self.assertNotIn("thrice", one)  # belongs to the unlabeled snippet before it
        self.assertLess(two.index("#include"), two.index("static int twice"))
        self.assertLess(two.index("static int twice"), two.index("printf"))
        self.assertIn("int main(void)", two)
        self.assertEqual(exs["doc_example_c_a_two"][2], "42\n")
        cc = next((shutil.which(c) for c in ("cc", "gcc", "clang") if shutil.which(c)), None)
        if cc is None:
            self.skipTest("no C compiler on PATH; the doc_example_c_* ctests compile real snippets")
        for name, code, want, ret, files in exs.values():
            src, exe = self.root / (name + ".c"), self.root / name
            src.write_text(code, encoding="utf-8")
            subprocess.run([cc, "-o", str(exe), str(src)], check=True)
            self.assertEqual(doc_examples.compare(name, [str(exe)], want, ret, files, self.root / "run"), "")

    def test_snippet_without_setup_block_raises(self):
        self.page("c/a.md", "Intro.\n\n" + SNIP_ONE)
        with self.assertRaisesRegex(ValueError, r"(?s)a\.md.*doc_example_c_a_one.*Setup"):
            self.names("c")

    def test_two_setup_blocks_raise(self):
        self.page("c/a.md", SETUP + SETUP + SNIP_ONE)
        with self.assertRaisesRegex(ValueError, r"(?s)a\.md.*Setup"):
            self.names("c")

    def test_complete_program_on_setup_page_unchanged(self):
        prog = "#include <stdio.h>\nint main(void) {\n    puts(\"hi\");\n    return 0;\n}\n"
        self.page("c/a.md", SETUP + "**Test:** \x60doc_example_c_a_prog\x60\n\n" + F + "c\n" + prog + F + "\n\n" + OUT)
        self.assertEqual([e[:2] for e in doc_examples.examples(self.root, "c")], [("doc_example_c_a_prog", prog)])



if __name__ == "__main__":
    unittest.main()
