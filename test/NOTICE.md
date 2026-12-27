# Test material

## CommonMark

The native and browser tests include examples and adaptations from the
[CommonMark 0.31.2 specification](https://spec.commonmark.org/0.31.2/),
copyright © 2014–16 John MacFarlane. These examples and their adaptations
are licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/).
Changes include shortened inputs, whitespace variations and expected
output for Mausmark’s dialects. The numbers in `rt_former_failures`
refer to the published specification.

The full suite is downloaded separately. `golden-default.json` stores
hashes of Mausmark’s output.

## Other fixtures

- The [Markdown syntax tests](markdown-syntax.md) use independently
  written examples of the rules described by John Gruber.
- Both Moby-Dick fixtures carry [Jesse Grosjean’s MIT notice](cases/MOBYDICK-LICENSE.txt).
  See [benchmark licenses](../benchmark/README.md#licenses) for their
  provenance and the terms of separately downloaded workloads.

## Historical curl excerpt

Earlier revisions of `test.c` included a shortened command synopsis from
[wcurl.md](https://github.com/curl/curl/blob/01346829096c61b372692f6dc43ffa778c6caccd/docs/wcurl.md).
The following [curl notice](https://github.com/curl/curl/blob/01346829096c61b372692f6dc43ffa778c6caccd/COPYING)
applies to that excerpt.

```text
Copyright (C) Samuel Henrique <samueloph@debian.org>, Sergio Durigan Junior <sergiodj@debian.org> and many contributors, see the AUTHORS file.
SPDX-License-Identifier: curl

COPYRIGHT AND PERMISSION NOTICE

Copyright (c) 1996 - 2026, Daniel Stenberg, <daniel@haxx.se>, and many
contributors, see the THANKS file.

All rights reserved.

Permission to use, copy, modify, and distribute this software for any purpose
with or without fee is hereby granted, provided that the above copyright
notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY RIGHTS. IN
NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of a copyright holder shall not
be used in advertising or otherwise to promote the sale, use or other dealings
in this Software without prior written authorization of the copyright holder.
```
