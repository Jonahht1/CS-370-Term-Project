# 48-hour soak, Cole's mounted Pi (2026-12-06 21:02:44 to 2026-12-08 21:57:38)

Cole's soak run, copied unchanged from his tarball `soak-20261206-210244.tar.gz`
(received 2026-12-09). Live sensors, mounted in the doorway; not replayed or synthetic.

- `hub.log`: the hub's full log (never rotated; 494 KiB).
- `setup.txt`: start time, commit, kernel, OS, command, classifier thresholds.
- `fault-note.txt`: the planned `kill -9` of the beam_hi worker (2026-12-07 20:30:17).
- `console.log`: the hub's stderr; empty.
- `graphs/`: drawn by us from the `health` lines with
  `python3 tools/soakplot/soakplot.py evidence/soak-20261206-210244/hub.log evidence/soak-20261206-210244/graphs`
  (`soak-health.csv` is the parsed data). Results: `EVALUATION.md`.

SHA-256 of the files as received:

    db307dd47dbe20fad123eff7f651e64916d9a330bfd57c0ea3a41920764e084a  hub.log
    37aed01c4af389ba12313f51b4604fcd200948f5527bca5f526f4b0fa55bb61a  setup.txt
    1b8b68f3e5fe93bb179ef59042e364361b98298958f88970ce7381c7350a5970  fault-note.txt
    e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  console.log
