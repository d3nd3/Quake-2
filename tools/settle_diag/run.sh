#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
g++ -std=gnu++17 -O2 -Wall -o settle_diag settle_diag.cpp
g++ -std=gnu++17 -O2 -Wall -o saved_audit saved_audit.cpp
./settle_diag
./saved_audit
