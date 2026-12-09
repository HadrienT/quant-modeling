# Literature reference corpus

Values published in papers and books, pinned as tests with their provenance
([WP 34](../../blueprint/wp/34-literature-corpus.md)). `testLiteratureCorpus.cpp`
turns every case into one GoogleTest, so CI runs them; qmharness reads the same files.

A case is a qmharness `CaseSpec` plus a `provenance` block:

| Field | Meaning |
|---|---|
| `doc_key` | the document's kbase key, listed in [`sources.yaml`](sources.yaml) |
| `locator` | where the value is: table and row, equation, section, example |
| `status` | `IND` independent value or exact closed form; `HAUG` Haug as transcribed with page; `ERRATUM` corrected misprint; `RECOMP` recomputed from the paper's setup; `QL-HP` QuantLib high-precision closed form. `QL-REG` and `UNV` are refused: they are no golden reference |
| `checked` | how the value was checked after it was read: `pdf` (the page image read again, digit by digit, with its row and column inputs), `text` (the text layer of a born-digital PDF, re-read), `recomputed` (a route independent of the engine under test gave the same digits), `both`. The steps are in [WP 34 §2.1](../../blueprint/wp/34-literature-corpus.md#21-how-a-table-value-is-checked-d5): a value the kbase manifest flags as unconfirmed needs `recomputed` or `both` |

Tolerance: `abs + std_errors × (the engine's Monte-Carlo standard error)`. A case
that misses its reference gets `known_issue: <issue URL>`, never a looser tolerance;
the test then skips it with the issue, and fails once it passes again so that the
flag is dropped.

Each case prints a `[margin]` line (observed, error, tolerance, the share of the
tolerance used, MC standard error) and records the same as JUnit properties: a case
that passes only through a wide band shows it. When the band is the reference's own
error, the case file says so and the engine is held to an oracle elsewhere (WP 34
§2.1, step 6).

Run only the corpus: `ctest --test-dir build-cuda -R Literature` (or `cpp_test` with
`filter: Literature`).
