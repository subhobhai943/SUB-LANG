#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
javac --release 8 -encoding UTF-8 -d "$work" android/src/RunSession.java android/tests/SessionTest.java
java -cp "$work" dev.sublang.pocket.SessionTest
