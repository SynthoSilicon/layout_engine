"""Spreading generated code across a fixed number of source files."""

from typing import List


def split_by_size(items: list, sizes: List[int], parts: int) -> List[list]:
    """`items` in `parts` groups of about equal total size (each item's
    from `sizes`), largest first into the smallest group; each group keeps
    `items`' order, so the output is deterministic."""
    groups: List[List[int]] = [[] for _ in range(parts)]
    totals = [0] * parts
    for i in sorted(range(len(items)), key=lambda i: (-sizes[i], i)):
        smallest = min(range(parts), key=lambda g: (totals[g], g))
        groups[smallest].append(i)
        totals[smallest] += sizes[i]
    return [[items[i] for i in sorted(group)] for group in groups]
