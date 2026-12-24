# /// script
# requires-python = ">=3.12"
# # This repo's bindings come from `--with ./python`. Never list "vindex" here: on PyPI that is an
# # unrelated project.
# dependencies = ["fastembed>=0.10", "numpy>=2.1"]
# ///
"""Ask questions about this project's documents (retrieval only: it quotes, it doesn't write).

    uv run --with ./python examples/rag_demo.py "How are neighbour lists locked?"
    uv run --with ./python examples/rag_demo.py --check

The documents (SPEC.md, docs/adr/, docs/progress/) are split at headings into passages, embedded
with BAAI/bge-small-en-v1.5 on this machine (downloaded once, into .cache/) and indexed with
vindex. No API key; after the download nothing leaves the machine.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

import numpy as np

import vindex

ROOT = Path(__file__).resolve().parent.parent
MODEL = "BAAI/bge-small-en-v1.5"
# Almost always inside the model's 512 tokens; the end of a longer passage is not embedded.
MAX_WORDS = 200


@dataclass(frozen=True)
class Passage:
    source: str  # path relative to the repository
    heading: str
    text: str


def split(source: str, markdown: str, max_words: int = MAX_WORDS) -> list[Passage]:
    """Passages of one document: cut at headings, then between paragraphs or lines."""
    passages: list[Passage] = []
    heading = ""
    lines: list[str] = []
    words = 0

    def flush() -> None:
        nonlocal words
        text = "\n".join(lines).strip()
        if text:
            passages.append(Passage(source, heading, text))
        lines.clear()
        words = 0

    for line in markdown.splitlines():
        if re.match(r"#{1,6} ", line):
            flush()
            heading = line.lstrip("# ").strip()
            continue
        count = len(line.split())
        # A single line longer than the limit stays whole.
        if words and words + count > max_words:
            flush()
        lines.append(line)
        words += count
    flush()
    return passages


def corpus() -> list[Passage]:
    files = [ROOT / "SPEC.md", *sorted((ROOT / "docs" / "adr").glob("0[0-9]*.md"))]
    files += sorted((ROOT / "docs" / "progress").rglob("*.md"))
    return [
        passage
        for path in files
        if path.name != "0000-template.md"
        for passage in split(path.relative_to(ROOT).as_posix(), path.read_text(encoding="utf-8"))
    ]


class Retriever:
    """`embed_passages(texts)` and `embed_query(text)` return float vectors."""

    def __init__(self, passages: list[Passage], embed_passages, embed_query) -> None:
        if not passages:
            raise ValueError("no passages to index")
        # The heading goes in with the text: it often names what the passage is about.
        texts = [f"{p.source} {p.heading}\n{p.text}" for p in passages]
        vectors = np.ascontiguousarray(embed_passages(texts), dtype=np.float32)
        self.passages = passages
        self._embed_query = embed_query
        self._index = vindex.Index(vectors.shape[1], "cosine", capacity=len(passages))
        self._index.add(vectors)

    def search(self, question: str, k: int = 5) -> list[tuple[Passage, float]]:
        query = np.ascontiguousarray(self._embed_query(question), dtype=np.float32)
        ids, distances = self._index.search(query[np.newaxis, :], k=k, ef=max(100, k))
        return [
            (self.passages[int(i)], float(d))
            for i, d in zip(ids[0], distances[0], strict=True)
            if i != vindex.NO_LABEL
        ]


def model_retriever(passages: list[Passage]) -> Retriever:
    from fastembed import TextEmbedding

    model = TextEmbedding(MODEL, cache_dir=str(ROOT / ".cache" / "fastembed"))
    return Retriever(
        passages,
        lambda texts: np.stack(list(model.passage_embed(texts))),
        lambda text: next(iter(model.query_embed(text))),
    )


def check(retriever: Retriever, questions: list[dict]) -> int:
    """1 if any question's expected file is missing from the top 5."""
    failures = 0
    for item in questions:
        sources = [p.source for p, _ in retriever.search(item["question"], k=5)]
        rank = sources.index(item["expected"]) + 1 if item["expected"] in sources else None
        failures += rank is None
        print(f"{'ok  ' if rank else 'MISS'} rank {rank or '-'}  {item['question']}")
        if rank is None:
            print(f"      expected {item['expected']}, got {sources}")
    print(f"{len(questions) - failures}/{len(questions)} found in the top 5")
    return 1 if failures else 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("question", nargs="?")
    parser.add_argument("-k", type=int, default=3, help="passages to show (default 3)")
    parser.add_argument("--check", action="store_true", help="run examples/rag_questions.json")
    args = parser.parse_args(argv)
    if args.check == bool(args.question) or args.k < 1:
        parser.error("give a question or --check, and k >= 1")

    retriever = model_retriever(corpus())
    if args.check:
        questions = (ROOT / "examples" / "rag_questions.json").read_text(encoding="utf-8")
        return check(retriever, json.loads(questions))
    for passage, distance in retriever.search(args.question, k=args.k):
        print(f"\n== {passage.source} :: {passage.heading}  (distance {distance:.3f})")
        print(passage.text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
