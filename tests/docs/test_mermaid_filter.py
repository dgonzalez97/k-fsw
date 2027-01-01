"""Mermaid fences in the manual's Doxygen input filter."""

import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("mermaid_filter", ROOT / "tools/docs/mermaid-filter.py")
FILTER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(FILTER)


class MermaidFilter(unittest.TestCase):
    def test_fence_becomes_an_escaped_block_with_the_same_line_count(self):
        source = ["Text\n", "```mermaid\n", 'A["a"] --> B\n', "```\n", "More\n"]
        output = list(FILTER.convert(source))
        self.assertEqual(len(output), len(source))
        self.assertEqual(output[1], '\\htmlonly<pre class="mermaid">\n')
        self.assertEqual(output[2], 'A["a"] --&gt; B\n')
        self.assertEqual(output[3], "</pre>\\endhtmlonly\n")
        self.assertEqual(output[4], "More\n")

    def test_other_fences_are_left_alone(self):
        source = ["```text\n", "a --> b\n", "```\n"]
        self.assertEqual(list(FILTER.convert(source)), source)

    def test_hidden_page_and_section_markers_keep_line_numbers(self):
        source = [
            "# Fleet<!-- {#flight_manual} -->\n",
            "<!-- [TOC] -->\n",
            "## Links<!-- {#radio-links} -->\n",
            "<!-- keep this note -->\n",
        ]
        self.assertEqual(list(FILTER.convert(source)), [
            "# Fleet {#flight_manual}\n", source[1],
            "## Links {#radio-links}\n", source[-1],
        ])

    def test_nested_manual_images_use_doxygen_image_path(self):
        image = "![Transfer](../media/rdp.svg)"
        link = "[Download](../media/rdp.svg)"
        self.assertEqual(list(FILTER.convert([image, link])), ["![Transfer](media/rdp.svg)", link])

    def test_local_section_links_use_explicit_heading_ids(self):
        external = "[File](https://example.com/targets/index.md#watchdog)"
        local = "[Watchdog](../targets/index.md#watchdog)"
        self.assertEqual(list(FILTER.convert([external, local])), [external, '@ref watchdog "Watchdog"'])

    def test_unterminated_fence_is_refused(self):
        with self.assertRaises(SystemExit):
            list(FILTER.convert(["```mermaid\n", "A --> B\n"]))


if __name__ == "__main__":
    unittest.main()
