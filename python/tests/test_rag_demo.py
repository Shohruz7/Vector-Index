"""The demo's splitting and retrieval, with a fake embedder: no model is downloaded."""

import json
import sys
from pathlib import Path

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples"))

# Only in a repository checkout; cibuildwheel tests the installed wheel from one too.
import rag_demo  # noqa: E402


def test_split_cuts_at_headings_and_at_the_word_limit():
    text = "intro\n# One\na b c\nd e f\ng h i\n## Two\n\n### Three\nx"
    got = [(p.heading, p.text) for p in rag_demo.split("f.md", text, max_words=6)]
    assert got == [("", "intro"), ("One", "a b c\nd e f"), ("One", "g h i"), ("Three", "x")]


def test_split_keeps_an_overlong_line_whole():
    assert [p.text for p in rag_demo.split("f.md", "a b c d", max_words=2)] == ["a b c d"]


WORDS = ["alpha", "beta", "gamma"]


def fake_embed(text):
    return np.array([text.count(word) for word in WORDS], dtype=np.float64) + 0.01


def retriever():
    passages = [rag_demo.Passage(f"{w}.md", w, w) for w in WORDS]
    return rag_demo.Retriever(passages, lambda ts: np.stack([fake_embed(t) for t in ts]), fake_embed)


def test_search_returns_the_closest_passage_first():
    found = retriever().search("beta", k=5)
    assert [p.source for p, _ in found][0] == "beta.md"
    assert len(found) == len(WORDS)  # no padding rows


def test_no_passages_is_an_error():
    with pytest.raises(ValueError, match="no passages"):
        rag_demo.Retriever([], None, None)


def test_check_reports_a_miss(capsys):
    hit = {"question": "gamma", "expected": "gamma.md"}
    assert rag_demo.check(retriever(), [hit]) == 0
    assert rag_demo.check(retriever(), [hit, {"question": "gamma", "expected": "no.md"}]) == 1
    assert "MISS" in capsys.readouterr().out


def test_the_questions_point_at_indexed_files():
    sources = {p.source for p in rag_demo.corpus()}
    questions = json.loads((ROOT / "examples" / "rag_questions.json").read_text())
    assert {q["expected"] for q in questions} <= sources
