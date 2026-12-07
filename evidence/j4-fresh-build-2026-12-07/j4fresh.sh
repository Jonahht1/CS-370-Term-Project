#!/bin/bash
# J4 check: follow README.md sections 3-5 in a fresh copy of the repo
# (git archive of the commit, no build outputs), on the Pi, as root.
set -u
cd /root/j4-fresh/CS-370-Term-Project
echo "== tree: $(ls | tr '\n' ' ')"
echo "== no build outputs: $(find . -name hub -type f -o -name sensord -type f -o -name sensortest -type f | wc -l) binaries"
S=""; command -v sudo >/dev/null && S=sudo
echo "== section 3 (sudo: ${S:-not installed, running as root})"
$S apt-get update -qq && $S apt-get install -y -qq build-essential libgpiod-dev gpiod 2>&1 | tail -2
command -v pkg-config || echo "pkg-config: not installed (fallback in use)"
echo "== section 4: make"
make -s 2>&1 | tail -3; echo "make exit=${PIPESTATUS[0]}"
echo "== make test"
make test > /root/j4-test.txt 2>&1; echo "make test exit=$?"; grep -E "checks|FAIL|ok |all passed|rror" /root/j4-test.txt | tail -12
echo "== make asan"
make asan > /root/j4-asan.txt 2>&1; echo "make asan exit=$?"; grep -E "checks|FAIL|all passed|Sanitizer|runtime error" /root/j4-asan.txt | tail -8
echo "== make hwtest"
make hwtest > /root/j4-hwtest.txt 2>&1; echo "make hwtest exit=$?"; grep -E "FAIL|ok|pass" /root/j4-hwtest.txt | tail -6
echo "== section 5: make run (Ctrl+C after 6 s)"
setsid make run HUB_ARGS='-R 2' > /root/j4-run.txt 2>&1 & M=$!
sleep 6; kill -INT -- -$M; wait $M; echo "make run exit=$?"
grep -E "hub start|health hub|hub stop" src/hub/hub.log | sed -E 's/\[mono [0-9.]+\] //' | cut -c1-160
ls -l src/hub/hub.log
pgrep -a "hub|sensord" || echo "nothing left running"
