# Planned upper-beam kill during the 48-hour soak (2026-12-07)

Run by Cole on his mounted Pi (`door-monitor`) during the soak that started
2026-12-06 21:02:44 (`evidence/soak-20261206-210244/` on that Pi). He found the
beam_hi worker's pid with `ps`, sent `kill -9`, then blocked and cleared the
upper beam by hand about a minute later to check the new worker.

- `screenshot.png`: Cole's screenshot of his terminal, unchanged.
- `lines.txt`: the log lines from the screenshot, typed out (TRANSCRIBED, not raw).

The raw soak log replaces `lines.txt` as the evidence when the soak ends.

SHA-256:
    31998e2400494609c43c06407d06d60eb19dfc0fcc26b812ff5f9c1c317ee961  evidence/soak-kill-2026-12-07/screenshot.png
    abb0d17e4f5cde27541d660c12efd5968451521704e83695785ea48f2a894335  evidence/soak-kill-2026-12-07/lines.txt

The raw log is now in `evidence/soak-20261206-210244/hub.log`; all 10 typed lines match it exactly.
