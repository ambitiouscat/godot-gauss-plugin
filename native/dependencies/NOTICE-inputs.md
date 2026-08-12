# NOTICE inputs

Attribution that must appear in the shipped NOTICE for any Edition containing
the components below. This file is the *input list*, not the shipped NOTICE
itself: the shipped file is generated from the actual linked and packaged
closure after an approved build, per
`third-party-license-review.candidate.json`'s
`ship_exact_notice_and_license_texts` policy.

---

## vulkan_radix_sort

Reused as **derived shader source**, not as a linked library. Six compute
shaders under `addons/gdgs/runtime/render/shaders/compute/` carry an inline
provenance header naming this project:

| Shader | Introduced by |
| --- | --- |
| `radix_sort_downsweep.glsl` | earlier change |
| `radix_sort_spine.glsl` | earlier change |
| `radix_sort_upsweep.glsl` | earlier change |
| `radix_sort_paged_downsweep.glsl` | `add-budgeted-multitile-gaussian-renderer` |
| `radix_sort_paged_spine.glsl` | `add-budgeted-multitile-gaussian-renderer` |
| `radix_sort_paged_upsweep.glsl` | `add-budgeted-multitile-gaussian-renderer` |

Upstream: <https://github.com/jaesung-cs/vulkan_radix_sort>

MIT requires the copyright notice and permission notice to be included in all
copies or substantial portions. The exact text follows and must be shipped
verbatim.

```
MIT License

Copyright (c) 2024 jaesung-cs

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Retrieved 2026-07-27 from
`https://raw.githubusercontent.com/jaesung-cs/vulkan_radix_sort/master/LICENSE`
— 1,067 bytes, SHA-256
`32f91cf10528c086854c5b7235ae1915304bb7fdc1379c6b61f4f243a4ca89c8`.

**Pinning caveat.** The shader headers cite `tree/master` with no commit, so the
commit the shaders were actually derived from is not recorded anywhere in this
repository. `b0db22b0c65e17a9b803bc4daf20354898b820eb` (2026-07-17) is the
commit at which the licence above was *verified*, not the commit the shaders
were derived *from*. Deriving further shader work should pin an explicit commit
in the file header so this gap does not recur.

---

## ktx, libmorton

Linked dependencies, already covered by
`third-party-license-review.candidate.json` with their evidence-file digests.
Their NOTICE text is generated from that review's `evidence_files` after the
approved build and is not duplicated here.
