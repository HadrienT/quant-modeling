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
| `checked` | how the value was checked after it was read: `pdf` (the page read again), `text` (the document's text layer, no table recognition), `recomputed` (an independent route gave the same digits), `both` |

Tolerance: `abs + std_errors × (the engine's Monte-Carlo standard error)`. A case
that misses its reference gets `known_issue: <issue URL>`, never a looser tolerance;
the test then skips it with the issue, and fails once it passes again so that the
flag is dropped.

Run only the corpus: `ctest --test-dir build-cuda -R Literature` (or `cpp_test` with
`filter: Literature`).
