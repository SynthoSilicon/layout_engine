"""Spreading generated code across as many source files as its size needs."""

import math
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


def split_to_size(items: list, sizes: List[int], target: int) -> List[list]:
    """`items` in as few groups as keep each at about `target` in total size.
    At least one group, and none empty unless there are no items. An item
    larger than `target` isn't split, so its group is larger too."""
    parts = min(math.ceil(sum(sizes) / target), len(items))
    return split_by_size(items, sizes, max(1, parts))
