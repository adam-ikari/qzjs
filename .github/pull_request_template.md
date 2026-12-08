<!-- Thanks for contributing! The full checklist lives in CONTRIBUTING.md. -->

## Summary

<!-- What changed and why. Link the issue if there is one. -->

## Checklist

- [ ] Code compiles without warnings (`-Wall -Wextra`)
- [ ] Relevant tests pass (`ctest -L offline --output-on-failure`)
- [ ] Branch name uses an allowed prefix and the PR targets `master`
- [ ] **Docs impact** (pick one):
  - [ ] No doc update needed (no interface, option, performance or path change)
  - [ ] Updated the current docs (en + zh under `docs/`)
  - [ ] Recorded the decision/rationale in `brain/` via the `brain` CLI
- [ ] `python3 test/docs_freshness_check.py` passes and adds no allowlist entries

## Related

Closes #
