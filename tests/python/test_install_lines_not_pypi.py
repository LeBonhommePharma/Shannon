"""No install line may send anyone to `pip install shannon-entropy`.

The distribution this repo builds is named `shannon-entropy`, and that name on
PyPI belongs to a different project: `shannon_entropy` 0.2.1, "Calculate the
Shannon Entropy for an image", uploaded 2015-02-23 from
github.com/micahwalter/shannon_entropy. So the documented line does not fail —
it succeeds, installs that, and leaves `import shannon` raising
ModuleNotFoundError.

These tests read the user-facing files and pin that no instruction tells a
reader to install it from PyPI. They do not reach the network: the claim about
what is on PyPI is recorded in the installer's own constants and in the
pull request, not asserted here.

Deliberately out of scope: `python/pyproject.toml`'s own `name`, and
`pip uninstall shannon-entropy` in CI. Those name the distribution this repo
builds, locally, and renaming it or claiming a name on PyPI is a release
decision, not an install-line fix.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

# Files a reader follows to install.
DOC_FILES = [
    "README.md",
    "Formula/shannon.rb",
    "Casks/shannon-pill.rb",
    "scripts/install_shannon.sh",
    "scripts/Install-Shannon.ps1",
    "python/shannon/cli.py",
    *sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "examples").glob("*.py")),
]

# `pip install …  shannon-entropy` / `shannon_entropy`, in any spelling pip
# would normalize to the taken name, not preceded by a URL.
PIP_INSTALL_TAKEN_NAME = re.compile(
    r"pip\s+install\b(?![^\n]*git\+)[^\n]*?\bshannon[-_.]entropy\b",
    re.IGNORECASE,
)
PYPI_PROJECT_URL = re.compile(
    r"https?://(?:test\.)?pypi\.org/project/shannon[-_.]entropy", re.IGNORECASE
)


@pytest.mark.parametrize("rel", DOC_FILES)
def test_no_file_tells_a_reader_to_install_the_other_project(rel: str):
    text = (ROOT / rel).read_text(encoding="utf-8")
    offenders = [m.group(0) for m in PIP_INSTALL_TAKEN_NAME.finditer(text)]
    assert not offenders, (
        f"{rel} tells a reader to install the PyPI project of that name: "
        f"{offenders}"
    )


@pytest.mark.parametrize("rel", ["README.md"])
def test_readme_does_not_link_the_other_projects_pypi_page(rel: str):
    text = (ROOT / rel).read_text(encoding="utf-8")
    assert not PYPI_PROJECT_URL.search(text), (
        f"{rel} links pypi.org/project/shannon-entropy, which is not this project"
    )


def test_the_documented_git_install_is_the_one_the_installer_uses():
    """One URL, so the README and the installer cannot drift apart."""
    import shannon_installer as inst

    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    assert inst.DEFAULT_GIT_URL in readme


def test_both_wrappers_default_to_a_source_that_works():
    """With no arguments, neither wrapper may pick the refused mode."""
    sh = (ROOT / "scripts/install_shannon.sh").read_text(encoding="utf-8")
    ps1 = (ROOT / "scripts/Install-Shannon.ps1").read_text(encoding="utf-8")
    assert re.search(r'^SOURCE="path"$', sh, re.M), (
        "install_shannon.sh with no arguments must not default to the PyPI mode"
    )
    assert re.search(r'\[string\]\$Source = "path"', ps1), (
        "Install-Shannon.ps1 with no arguments must not default to the PyPI mode"
    )


def test_the_extras_install_line_uses_the_syntax_pip_accepts():
    """`git+URL#egg=name[extra]` is rejected by current pip:

        × The 'shannon-entropy[openai]' egg fragment is invalid
        hint: Try using the Direct URL requirement syntax: 'name[extra] @ URL'

    so the CLI's hint must use the PEP 508 direct reference form.
    """
    text = (ROOT / "python/shannon/cli.py").read_text(encoding="utf-8")
    assert "#egg=" not in text
    assert "[openai] @ " in text


def test_release_flags_are_not_aliases_for_the_local_checkout():
    """`--pypi` must reach the refusal, not install this working tree.

    The wrapper's own `--pypi` case once read `SOURCE="path"`, so the flag
    silently installed the checkout -- uncommitted changes and all -- in place
    of the release the caller asked for.
    """
    sh = (ROOT / "scripts/install_shannon.sh").read_text(encoding="utf-8")
    case = re.search(r"--pypi\|--release\)(.*?);;", sh, re.S)
    assert case, "the --pypi case is gone from install_shannon.sh"
    assert 'SOURCE="pypi"' in case.group(1), (
        "--pypi must keep its own source so the installer can refuse it"
    )
    assert 'SOURCE="path"' not in case.group(1)


def test_neither_wrapper_quietly_swaps_an_explicit_release_for_the_checkout():
    """Both wrappers once re-pointed an explicit pypi source at --path on
    --update, which is the same silent substitution by another route."""
    sh = (ROOT / "scripts/install_shannon.sh").read_text(encoding="utf-8")
    ps1 = (ROOT / "scripts/Install-Shannon.ps1").read_text(encoding="utf-8")
    assert '"${SOURCE}" == "pypi"' not in sh
    assert '$Source -eq "pypi"' not in ps1
